#include "server.h"
#include "groups.h"
#include <servprov.h>
#include <thumbcache.h>
#include <propkey.h>
#include <shlwapi.h>
#include <miniz.h>
#include <algorithm>
#include <bit>
#include <filesystem>
#include <functional>
#include <format>
#include <fstream>
#include <iostream>
#include <vector>

namespace {
using namespace eve;
using GetClass = HRESULT (WINAPI*)(REFCLSID, REFIID, void**);
using Status = HRESULT (WINAPI*)();
template<class T> T entry(HMODULE dll, const char* name) {
    auto p = GetProcAddress(dll, name);
    THROW_LAST_ERROR_IF(!p);
    return std::bit_cast<T>(p);
}
wil::com_ptr<IInitializeWithStream> create(GetClass getClass, REFCLSID id, IStream* stream) {
    wil::com_ptr<IClassFactory> factory;
    THROW_IF_FAILED(getClass(id, IID_PPV_ARGS(factory.put())));
    wil::com_ptr<IInitializeWithStream> provider;
    THROW_IF_FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(provider.put())));
    THROW_IF_FAILED(provider->Initialize(stream, STGM_READ));
    THROW_HR_IF(E_FAIL, provider->Initialize(stream, STGM_READ) != HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED));
    return provider;
}
void providers(HMODULE dll, const wchar_t* file) {
    const auto getClass = entry<GetClass>(dll, "DllGetClassObject");
    const auto canUnload = entry<Status>(dll, "DllCanUnloadNow");
    THROW_HR_IF(E_FAIL, canUnload() != S_OK);
    auto input = IByteStream::fromFile(file);
    if (!input) THROW_HR(input.error().hr);
    auto stream = (*input)->rewind();
    {
        auto p = create(getClass, __uuidof(shell::Thumbnail), stream.get()).query<IThumbnailProvider>();
        THROW_HR_IF(E_FAIL, canUnload() != S_FALSE);
        wil::unique_hbitmap bitmap;
        WTS_ALPHATYPE alpha{};
        THROW_IF_FAILED(p->GetThumbnail(128, bitmap.put(), &alpha));
        THROW_HR_IF(E_FAIL, !bitmap || alpha != WTSAT_ARGB);
    }
    {
        auto store = create(getClass, __uuidof(shell::PropertyStore), stream.get()).query<IPropertyStore>();
        DWORD count{};
        THROW_IF_FAILED(store->GetCount(&count));
        THROW_HR_IF(E_FAIL, count != 1 || SUCCEEDED(store->Commit()));
        PROPVARIANT value{};
        THROW_IF_FAILED(store->GetValue(PKEY_Comment, &value));
        auto cleanup = wil::scope_exit([&] { PropVariantClear(&value); });
        THROW_HR_IF(E_FAIL, value.vt != VT_LPWSTR || !wcsstr(value.pwszVal, L" lignes | UTF-8"));
    }
    {
        auto preview = create(getClass, __uuidof(shell::Preview), stream.get()).query<IPreviewHandler>();
        auto window = preview.query<IOleWindow>();
        auto site = preview.query<IObjectWithSite>();
        wil::unique_hwnd parent(CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
            0, 0, 256, 256, nullptr, nullptr, nullptr, nullptr));
        THROW_LAST_ERROR_IF(!parent);
        RECT r{0, 0, 256, 256};
        THROW_IF_FAILED(preview->SetWindow(parent.get(), &r));
        THROW_IF_FAILED(preview->DoPreview());
        HWND child{};
        THROW_IF_FAILED(window->GetWindow(&child));
        THROW_HR_IF(E_FAIL, !IsChild(parent.get(), child));
        SendMessageW(child, WM_PAINT, 0, 0);
        THROW_IF_FAILED(preview->Unload());
        THROW_HR_IF(E_FAIL, IsWindow(child) != FALSE);
    }
    THROW_HR_IF(E_FAIL, canUnload() != S_OK);
}
// Pixels of a window's client area as the window draws them for WM_PRINTCLIENT (B, G, R, unused).
std::vector<BYTE> capture(HWND window) {
    RECT r{};
    THROW_IF_WIN32_BOOL_FALSE(GetClientRect(window, &r));
    BITMAPINFO info{};
    info.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = r.right, .biHeight = -r.bottom,
                      .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB};
    void* bits{};
    wil::unique_hbitmap dib(CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0));
    THROW_LAST_ERROR_IF(!dib);
    wil::unique_hdc dc(CreateCompatibleDC(nullptr));
    THROW_LAST_ERROR_IF(!dc);
    auto old = SelectObject(dc.get(), dib.get());
    SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc.get()), PRF_CLIENT);
    SelectObject(dc.get(), old);
    const auto* first = static_cast<const BYTE*>(bits);
    return {first, first + size_t(r.right) * size_t(r.bottom) * 4};
}
// A ZIP listing `count` empty files spread over folders: long enough to need scrolling once the count is large.
std::filesystem::path makeListing(size_t count) {
    mz_zip_archive zip{};
    THROW_HR_IF(E_FAIL, !mz_zip_writer_init_heap(&zip, 0, 0));
    auto close = wil::scope_exit([&] { mz_zip_writer_end(&zip); });
    for (size_t i = 0; i < count; ++i) {
        const auto name = std::format("folder{:02}/file{:03}.txt", i / 20, i);
        THROW_HR_IF(E_FAIL, !mz_zip_writer_add_mem(&zip, name.c_str(), "", 0, 0));
    }
    void* data{};
    size_t size{};
    THROW_HR_IF(E_FAIL, !mz_zip_writer_finalize_heap_archive(&zip, &data, &size));
    auto release = wil::scope_exit([&] { mz_free(data); });
    const auto path = std::filesystem::temp_directory_path() / std::format("eve-scroll-{}-{}.zip", GetCurrentProcessId(), count);
    std::ofstream out(path, std::ios::binary);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    out.close();
    THROW_HR_IF(E_FAIL, !out);
    return path;
}
// Keyboard, wheel, scroll-bar drag and resize on a Preview pane. A listing that fits must not react to any of them.
void scrolling(HMODULE dll, const std::filesystem::path& file, bool scrolls) {
    const auto getClass = entry<GetClass>(dll, "DllGetClassObject");
    auto input = IByteStream::fromFile(file.c_str());
    if (!input) THROW_HR(input.error().hr);
    auto stream = (*input)->rewind();
    auto preview = create(getClass, __uuidof(shell::Preview), stream.get()).query<IPreviewHandler>();
    auto window = preview.query<IOleWindow>();
    wil::unique_hwnd parent(CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 400, 400, nullptr, nullptr, nullptr, nullptr));
    THROW_LAST_ERROR_IF(!parent);
    RECT rect{0, 0, 400, 400};
    THROW_IF_FAILED(preview->SetWindow(parent.get(), &rect));
    THROW_IF_FAILED(preview->DoPreview());
    HWND child{};
    THROW_IF_FAILED(window->GetWindow(&child));

    // A STATIC control is transparent to the mouse by default: real clicks and wheel turns would go to the host instead.
    THROW_HR_IF(E_FAIL, SendMessageW(child, WM_NCHITTEST, 0, MAKELPARAM(10, 10)) != HTCLIENT);

    const auto top = capture(child);
    const auto key = [&](WPARAM code) { SendMessageW(child, WM_KEYDOWN, code, 0); return capture(child); };
    const auto wheel = [&](int delta) {
        SendMessageW(child, WM_MOUSEWHEEL, MAKEWPARAM(0, delta), MAKELPARAM(20, 20));
        return capture(child);
    };
    const auto mouse = [&](UINT message, int x, int y) {
        SendMessageW(child, message, message == WM_LBUTTONUP ? 0 : MK_LBUTTON, MAKELPARAM(x, y));
        return capture(child);
    };
    if (!scrolls) {
        THROW_HR_IF(E_FAIL, key(VK_NEXT) != top || key(VK_END) != top || key(VK_DOWN) != top);
        THROW_HR_IF(E_FAIL, wheel(-WHEEL_DELTA) != top);
        THROW_HR_IF(E_FAIL, mouse(WM_LBUTTONDOWN, 395, 395) != top || GetCapture() == child);
        mouse(WM_LBUTTONUP, 395, 395);
        return;
    }
    THROW_HR_IF(E_FAIL, key(VK_UP) != top || key(VK_PRIOR) != top);   // already at the top
    const auto page = key(VK_NEXT);
    THROW_HR_IF(E_FAIL, page == top);
    const auto line = key(VK_UP);
    THROW_HR_IF(E_FAIL, line == page || line == top);
    THROW_HR_IF(E_FAIL, key(VK_DOWN) != page);
    THROW_HR_IF(E_FAIL, key(VK_HOME) != top);
    const auto bottom = key(VK_END);
    THROW_HR_IF(E_FAIL, bottom == top || bottom == page);
    THROW_HR_IF(E_FAIL, key(VK_NEXT) != bottom || key(VK_DOWN) != bottom);   // already at the end
    THROW_HR_IF(E_FAIL, key('A') != bottom);                                 // other keys belong to the host
    THROW_HR_IF(E_FAIL, key(VK_HOME) != top);

    // One notch moves a few rows, a fraction of a notch accumulates, and the way back is exact.
    const auto notch = wheel(-WHEEL_DELTA);
    THROW_HR_IF(E_FAIL, notch == top || wheel(WHEEL_DELTA) != top);
    THROW_HR_IF(E_FAIL, wheel(-WHEEL_DELTA / 2) != top);
    THROW_HR_IF(E_FAIL, wheel(-WHEEL_DELTA / 2) != notch);
    THROW_HR_IF(E_FAIL, wheel(WHEEL_DELTA) != top);

    // The scroll bar at the right edge: pressing near the bottom jumps to the end, dragging back up returns to the top.
    THROW_HR_IF(E_FAIL, mouse(WM_LBUTTONDOWN, 200, 395) != top);             // not on the bar
    mouse(WM_LBUTTONUP, 200, 395);
    THROW_HR_IF(E_FAIL, mouse(WM_LBUTTONDOWN, 395, 395) != bottom || GetCapture() != child);
    THROW_HR_IF(E_FAIL, mouse(WM_MOUSEMOVE, 395, 2) != top);
    mouse(WM_LBUTTONUP, 395, 2);
    THROW_HR_IF(E_FAIL, GetCapture() == child || mouse(WM_MOUSEMOVE, 395, 395) != top);

    // Keys reach the preview through the host's accelerator hook only while it owns the focus.
    MSG message{child, WM_KEYDOWN, VK_NEXT, 0};
    ::SetFocus(nullptr);
    THROW_HR_IF(E_FAIL, preview->TranslateAccelerator(&message) != S_FALSE || capture(child) != top);
    if (SUCCEEDED(preview->SetFocus()) && GetFocus() == child) {
        THROW_HR_IF(E_FAIL, preview->TranslateAccelerator(&message) != S_OK || capture(child) != page);
        message.wParam = VK_TAB;
        THROW_HR_IF(E_FAIL, preview->TranslateAccelerator(&message) != S_FALSE);
    }
    key(VK_HOME);

    // A resize is scaled at once and redrawn at the new resolution when the debounce timer fires.
    rect = {0, 0, 800, 800};
    THROW_IF_FAILED(preview->SetRect(&rect));
    const auto scaled = capture(child);
    THROW_HR_IF(E_FAIL, scaled.size() != size_t(800) * 800 * 4);
    SendMessageW(child, WM_TIMER, 2, 0);
    THROW_HR_IF(E_FAIL, capture(child) == scaled);
    THROW_HR_IF(E_FAIL, key(VK_END) == scaled);
    THROW_IF_FAILED(preview->Unload());
    THROW_HR_IF(E_FAIL, IsWindow(child) != FALSE);
}
// A handler that keeps the stream it was given keeps the file open. Unload must drop every reference, also when the host
// destroyed its window first, and a handler that is never unloaded must release the stream when it is destroyed.
void lifetime(HMODULE dll) {
    const auto getClass = entry<GetClass>(dll, "DllGetClassObject");
    const auto file = makeListing(7);
    auto removeFile = wil::scope_exit([&] {
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
    });
    wil::com_ptr<IStream> stream;
    THROW_IF_FAILED(SHCreateStreamOnFileEx(file.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, FILE_ATTRIBUTE_NORMAL,
                                           FALSE, nullptr, stream.put()));
    const auto references = [&] { stream->AddRef(); return stream->Release(); };
    THROW_HR_IF(E_FAIL, references() != 1);
    enum class End { unload, hostClosed, released };
    for (const auto end : {End::unload, End::hostClosed, End::released}) {
        wil::unique_hwnd parent(CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 400, 400, nullptr, nullptr, nullptr, nullptr));
        THROW_LAST_ERROR_IF(!parent);
        auto preview = create(getClass, __uuidof(shell::Preview), stream.get()).query<IPreviewHandler>();
        RECT rect{0, 0, 400, 400};
        THROW_IF_FAILED(preview->SetWindow(parent.get(), &rect));
        THROW_IF_FAILED(preview->DoPreview());
        THROW_HR_IF(E_FAIL, references() == 1);
        if (end == End::hostClosed) parent.reset();
        if (end != End::released) {
            THROW_IF_FAILED(preview->Unload());
            THROW_HR_IF(E_FAIL, references() != 1);   // dropped while the handler object is still alive
        }
        preview.reset();
        THROW_HR_IF(E_FAIL, references() != 1);
    }
    stream.reset();
    THROW_HR_IF(E_FAIL, !DeleteFileW(file.c_str()));   // the stream denied deletion while it was open
}
// What a Preview pane does for the reader is observed through a site that answers for it: the links it opens and the text
// it copies. Nothing starts a browser or touches the clipboard.
struct Spy final : IServiceProvider, shell::IPreviewActions {
    std::vector<std::wstring> opened, copied;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) noexcept override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == IID_IUnknown || iid == __uuidof(IServiceProvider)) *out = static_cast<IServiceProvider*>(this);
        else if (iid == __uuidof(shell::IPreviewActions)) *out = static_cast<shell::IPreviewActions*>(this);
        if (!*out) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        const ULONG left = --refs_;
        if (!left) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE QueryService(REFGUID service, REFIID iid, void** out) noexcept override {
        return service == __uuidof(shell::IPreviewActions) ? QueryInterface(iid, out) : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OpenLink(PCWSTR url) noexcept override {
        opened.emplace_back(url);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CopyText(PCWSTR text) noexcept override {
        copied.emplace_back(text);
        return S_OK;
    }
private:
    ULONG refs_{1};
};
// The pane's keyboard state as the window procedure sees it: Ctrl held down for the lifetime of the object.
class HeldControl {
public:
    HeldControl() {
        THROW_IF_WIN32_BOOL_FALSE(GetKeyboardState(saved_));
        BYTE keys[256];
        std::memcpy(keys, saved_, sizeof keys);
        keys[VK_CONTROL] |= 0x80;
        THROW_IF_WIN32_BOOL_FALSE(SetKeyboardState(keys));
    }
    ~HeldControl() { SetKeyboardState(saved_); }
    HeldControl(const HeldControl&) = delete;
    HeldControl& operator=(const HeldControl&) = delete;
private:
    BYTE saved_[256]{};
};
std::filesystem::path writeTemp(std::string_view name, std::string_view extension, std::string_view content) {
    const auto path = std::filesystem::temp_directory_path() / std::format("eve-{}-{}-{}{}", name, GetCurrentProcessId(), GetTickCount64(), extension);
    std::ofstream out(path, std::ios::binary);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
    THROW_HR_IF(E_FAIL, !out);
    return path;
}
// Links and Ctrl+C on a Preview pane, driven by real mouse and key messages. A link opens when the button goes down and up
// on the same safe address; the text of a document is copied, and a preview without text leaves the key to the host.
void links(HMODULE dll) {
    const auto getClass = entry<GetClass>(dll, "DllGetClassObject");
    const auto markdown = writeTemp("links", ".md",
        "# Links\n\n[Example](https://example.com/page) and [Mail](mailto:team@example.com)\n\n"
        "[Script](javascript:alert(1)) [Local](file:///C:/Windows/System32/calc.exe)\n\nPlain words without any link.\n");
    const auto listing = makeListing(4);
    auto cleanup = wil::scope_exit([&] {
        std::error_code ignored;
        std::filesystem::remove(markdown, ignored);
        std::filesystem::remove(listing, ignored);
    });
    wil::unique_hwnd parent(CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 400, 400, nullptr, nullptr, nullptr, nullptr));
    THROW_LAST_ERROR_IF(!parent);
    const RECT rect{0, 0, 400, 400};
    wil::com_ptr<Spy> spy;
    spy.attach(new Spy);

    // Where the pane puts the links: the handler draws the same page from the same file at the pane's size and DPI.
    const auto geometry = [&](const std::filesystem::path& file) {
        auto input = IByteStream::fromFile(file.c_str());
        if (!input) THROW_HR(input.error().hr);
        auto doc = HandlerRegistry{}.open(file.extension().string(), std::move(*input));
        if (!doc) THROW_HR(doc.error().hr);
        doc->view = {400, 400, GetDpiForWindow(parent.get())};
        auto page = doc->handler->render_preview_page(*doc, 400, 0);
        if (!page) THROW_HR(page.error().hr);
        return std::move(page->links);
    };
    const auto pane = [&](const std::filesystem::path& file, HWND& child) {
        auto input = IByteStream::fromFile(file.c_str());
        if (!input) THROW_HR(input.error().hr);
        auto stream = (*input)->rewind();
        auto preview = create(getClass, __uuidof(shell::Preview), stream.get()).query<IPreviewHandler>();
        THROW_IF_FAILED(preview.query<IObjectWithSite>()->SetSite(static_cast<IServiceProvider*>(spy.get())));
        THROW_IF_FAILED(preview->SetWindow(parent.get(), &rect));
        THROW_IF_FAILED(preview->DoPreview());
        THROW_IF_FAILED(preview.query<IOleWindow>()->GetWindow(&child));
        return preview;
    };

    const auto areas = geometry(markdown);
    const auto find = [&](std::wstring_view target) {
        const auto at = std::ranges::find(areas, target, &PreviewLink::target);
        THROW_HR_IF(E_FAIL, at == areas.end());
        return POINT{(at->area.left + at->area.right) / 2, (at->area.top + at->area.bottom) / 2};
    };
    // Only the two safe addresses are links at all: the script and file addresses leave no area to click.
    THROW_HR_IF(E_FAIL, areas.size() != 2);
    const POINT example = find(L"https://example.com/page"), mail = find(L"mailto:team@example.com");
    const POINT blank{380, 380};

    HWND child{};
    auto preview = pane(markdown, child);
    const auto click = [&](POINT down, POINT up) {
        SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(down.x, down.y));
        const bool captured = GetCapture() == child;
        SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(up.x, up.y));
        THROW_HR_IF(E_FAIL, GetCapture() == child);
        return captured;
    };
    THROW_HR_IF(E_FAIL, !click(example, example));   // a link press holds the mouse until the button is released
    THROW_HR_IF(E_FAIL, spy->opened != std::vector<std::wstring>{L"https://example.com/page"});
    THROW_HR_IF(E_FAIL, !click(mail, mail) || spy->opened.size() != 2 || spy->opened[1] != L"mailto:team@example.com");
    spy->opened.clear();
    click(example, mail);     // released over another link
    click(example, blank);    // released over nothing
    click(blank, example);    // pressed over nothing
    THROW_HR_IF(E_FAIL, click(blank, blank));
    THROW_HR_IF(E_FAIL, !spy->opened.empty());

    // Ctrl+C copies the whole text with Windows line ends; without Ctrl the key is not ours.
    constexpr auto text = L"Links\r\n\r\nExample and Mail\r\n\r\nScript Local\r\n\r\nPlain words without any link.";
    SendMessageW(child, WM_KEYDOWN, 'C', 0);
    THROW_HR_IF(E_FAIL, !spy->copied.empty());
    {
        const HeldControl control;
        SendMessageW(child, WM_KEYDOWN, 'C', 0);
        THROW_HR_IF(E_FAIL, spy->copied != std::vector<std::wstring>{text});
        MSG message{child, WM_KEYDOWN, 'C', 0};
        ::SetFocus(nullptr);
        THROW_HR_IF(E_FAIL, preview->TranslateAccelerator(&message) != S_FALSE || spy->copied.size() != 1);   // focus is elsewhere
        if (SUCCEEDED(preview->SetFocus()) && GetFocus() == child)
            THROW_HR_IF(E_FAIL, preview->TranslateAccelerator(&message) != S_OK || spy->copied.size() != 2);
    }
    THROW_IF_FAILED(preview->Unload());
    THROW_HR_IF(E_FAIL, IsWindow(child) != FALSE);

    // A listing has no text: the key stays with the host, which would copy the file.
    spy->copied.clear();
    preview = pane(listing, child);
    {
        const HeldControl control;
        SendMessageW(child, WM_KEYDOWN, 'C', 0);
        MSG message{child, WM_KEYDOWN, 'C', 0};
        if (SUCCEEDED(preview->SetFocus()) && GetFocus() == child) THROW_HR_IF(E_FAIL, preview->TranslateAccelerator(&message) != S_FALSE);
    }
    THROW_HR_IF(E_FAIL, !spy->copied.empty());
    THROW_IF_FAILED(preview->Unload());
}
// A folder is previewed from its shell item: the listing is drawn and scrolls like any other page, while a location
// without a file system path and a configuration that switches folder previews off are both refused.
void folders(HMODULE dll) {
    const auto getClass = entry<GetClass>(dll, "DllGetClassObject");
    const auto root = std::filesystem::temp_directory_path() / std::format("eve-folders-{}", GetCurrentProcessId());
    const auto removeRoot = [&] {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    };
    removeRoot();
    auto cleanup = wil::scope_exit([&] { removeRoot(); });
    const auto make = [&](const char* name, size_t count) {
        const auto folder = root / name;
        std::filesystem::create_directories(folder);
        for (size_t i = 0; i < count; ++i) {
            if (i % 6 == 0) std::filesystem::create_directory(folder / std::format("folder {:03}", i));
            else std::ofstream(folder / std::format("file {:03}.txt", i)) << "x";
        }
        return folder;
    };
    const auto large = make("large", 150), tiny = make("tiny", 3), vacant = make("vacant", 0);

    wil::com_ptr<IClassFactory> factory;
    THROW_IF_FAILED(getClass(__uuidof(shell::FolderPreview), IID_PPV_ARGS(factory.put())));
    const auto open = [&](const wchar_t* location) {
        wil::com_ptr<IInitializeWithItem> provider;
        THROW_IF_FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(provider.put())));
        wil::com_ptr<IShellItem> item;
        THROW_IF_FAILED(SHCreateItemFromParsingName(location, nullptr, IID_PPV_ARGS(item.put())));
        const auto hr = provider->Initialize(item.get(), STGM_READ);
        if (FAILED(hr)) return std::pair{hr, wil::com_ptr<IPreviewHandler>{}};
        THROW_HR_IF(E_FAIL, provider->Initialize(item.get(), STGM_READ) != HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED));
        return std::pair{hr, provider.query<IPreviewHandler>()};
    };
    wil::com_ptr<IInitializeWithStream> notAFile;   // a folder handler reads no stream: Explorer must pick IInitializeWithItem
    THROW_HR_IF(E_FAIL, factory->CreateInstance(nullptr, IID_PPV_ARGS(notAFile.put())) != E_NOINTERFACE);

    wil::unique_hwnd parent(CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 400, 400, nullptr, nullptr, nullptr, nullptr));
    THROW_LAST_ERROR_IF(!parent);
    const RECT rect{0, 0, 400, 400};
    HWND child{};
    const auto show = [&](const std::filesystem::path& folder) {
        auto [hr, preview] = open(folder.c_str());
        THROW_IF_FAILED(hr);
        THROW_IF_FAILED(preview->SetWindow(parent.get(), &rect));
        THROW_IF_FAILED(preview->DoPreview());
        THROW_IF_FAILED(preview.query<IOleWindow>()->GetWindow(&child));
        THROW_HR_IF(E_FAIL, !IsChild(parent.get(), child));
        return preview;
    };
    const auto key = [&](WPARAM code) { SendMessageW(child, WM_KEYDOWN, code, 0); return capture(child); };
    const auto blank = [](const std::vector<BYTE>& pixels) {
        return std::ranges::adjacent_find(pixels, std::not_equal_to<>{}) == pixels.end();
    };

    auto preview = show(large);
    const auto top = capture(child);
    THROW_HR_IF(E_FAIL, blank(top));
    const auto bottom = key(VK_END);
    THROW_HR_IF(E_FAIL, blank(bottom) || bottom == top || key(VK_HOME) != top);   // 150 entries do not fit in 400 px
    THROW_IF_FAILED(preview->Unload());
    THROW_HR_IF(E_FAIL, IsWindow(child) != FALSE);

    preview = show(tiny);
    const auto few = capture(child);
    THROW_HR_IF(E_FAIL, blank(few) || few == top || key(VK_END) != few || key(VK_NEXT) != few);
    THROW_IF_FAILED(preview->Unload());

    preview = show(vacant);   // an empty folder is a page saying so, not a failure
    THROW_HR_IF(E_FAIL, blank(capture(child)) || key(VK_END) != capture(child));
    THROW_IF_FAILED(preview->Unload());

    // This PC has no file system path.
    THROW_HR_IF(E_FAIL, SUCCEEDED(open(L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}").first));

    // "folders": false in config.json turns the preview off; the host then shows its own "cannot be previewed" text.
    const auto profile = root / "profile";
    std::filesystem::create_directories(profile / "ExplorerVisualExt");
    {
        std::ofstream config(profile / "ExplorerVisualExt" / "config.json", std::ios::binary);
        config << R"({"folders": false})";
    }
    wchar_t previous[MAX_PATH * 4]{};
    const bool had = GetEnvironmentVariableW(L"LOCALAPPDATA", previous, ARRAYSIZE(previous)) != 0;
    SetEnvironmentVariableW(L"LOCALAPPDATA", profile.c_str());
    auto restore = wil::scope_exit([&] { SetEnvironmentVariableW(L"LOCALAPPDATA", had ? previous : nullptr); });
    auto [hr, off] = open(large.c_str());
    THROW_IF_FAILED(hr);
    THROW_IF_FAILED(off->SetWindow(parent.get(), &rect));
    THROW_HR_IF(E_FAIL, off->DoPreview() != E_ACCESSDENIED);
    THROW_IF_FAILED(off->Unload());
}
// A takeover replaces another product's preview handler, and uninstalling puts back exactly what it replaced.
void takeover(HKEY classes, Status add, Status remove) {
    constexpr auto slot = L"\\ShellEx\\{8895b1c6-b41f-4c1c-a562-0d564250836f}";
    const wchar_t rival[] = L"{00000000-0000-0000-0000-000000000002}", later[] = L"{00000000-0000-0000-0000-000000000003}";
    const wchar_t genericText[] = L"{1531d583-8375-4d3f-b5fb-d23bbd169f22}";
    const auto seed = [&](const std::wstring& path, const wchar_t* data) {
        THROW_IF_WIN32_ERROR(RegSetKeyValueW(classes, path.c_str(), nullptr, REG_SZ, data,
            static_cast<DWORD>((wcslen(data) + 1) * sizeof(wchar_t))));
    };
    const auto read = [&](const std::wstring& path, const wchar_t* name) {
        wchar_t buf[128]{};
        DWORD n = sizeof(buf);
        const auto rc = RegGetValueW(classes, path.c_str(), name, RRF_RT_REG_SZ, nullptr, buf, &n);
        if (rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) THROW_IF_WIN32_ERROR(rc);
        return std::wstring(buf);
    };
    const auto value = [&](const std::wstring& path) { return read(path, nullptr); };
    const auto exists = [&](const std::wstring& path) {
        wil::unique_hkey key;
        return RegOpenKeyExW(classes, path.c_str(), 0, KEY_READ, key.put()) == ERROR_SUCCESS;
    };
    wchar_t previewId[39]{}, folderId[39]{};
    THROW_HR_IF(E_FAIL, !StringFromGUID2(__uuidof(shell::Preview), previewId, ARRAYSIZE(previewId)) ||
                        !StringFromGUID2(__uuidof(shell::FolderPreview), folderId, ARRAYSIZE(folderId)));
    const auto journal = std::wstring(L"CLSID\\") + previewId + L"\\Takeover";
    const std::wstring md = std::wstring(L".md") + slot, html = std::wstring(L".html") + slot,
                       htmlfile = std::wstring(L"htmlfile") + slot, bat = std::wstring(L".bat") + slot,
                       batfile = std::wstring(L"batfile") + slot, chm = std::wstring(L".chm") + slot,
                       chmThumbnail = L".chm\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}";
    const auto clean = [&] {
        for (const auto key : {L".md", L".html", L"htmlfile", L".bat", L"batfile", L".markdown", L".chm", L"Directory"})
            (void)RegDeleteTreeW(classes, key);
    };
    clean();
    auto cleanup = wil::scope_exit([&] { clean(); });
    // .md belongs to a rival; .html is shadowed by a rival at its ProgID; .bat only by Windows' generic text previewer.
    // .chm has a rival preview AND a rival thumbnail: only the preview is taken over.
    seed(md, rival);
    seed(L".html", L"htmlfile");
    seed(htmlfile, rival);
    seed(L".bat", L"batfile");
    seed(batfile, genericText);
    seed(chm, rival);
    seed(chmThumbnail, later);
    THROW_IF_FAILED(add());
    THROW_IF_FAILED(add());   // installing again must not journal the handler that now is ours
    THROW_HR_IF(E_FAIL, value(md) != previewId || value(html) != previewId || value(htmlfile) != previewId);
    THROW_HR_IF(E_FAIL, value(bat) != previewId || value(batfile) != previewId);
    THROW_HR_IF(E_FAIL, value(chm) != previewId || value(chmThumbnail) != later);
    THROW_HR_IF(E_FAIL, value(std::wstring(L".markdown") + slot) != previewId);
    THROW_HR_IF(E_FAIL, value(std::wstring(L"Directory") + slot) != folderId);
    THROW_HR_IF(E_FAIL, read(journal, L".md") != rival || read(journal, L"htmlfile") != rival ||
                        read(journal, L"batfile") != genericText || read(journal, L".chm") != rival || !exists(journal));
    THROW_IF_FAILED(remove());
    THROW_HR_IF(E_FAIL, value(md) != rival || value(htmlfile) != rival || value(batfile) != genericText);
    THROW_HR_IF(E_FAIL, value(chm) != rival || value(chmThumbnail) != later);
    THROW_HR_IF(E_FAIL, exists(std::wstring(L".html\\ShellEx")));
    THROW_HR_IF(E_FAIL, !exists(L".html"));
    THROW_HR_IF(E_FAIL, exists(std::wstring(L".bat\\ShellEx")));
    THROW_HR_IF(E_FAIL, exists(L".markdown") || exists(L"Directory") || exists(journal) ||
                        exists(std::wstring(L"CLSID\\") + previewId) || exists(std::wstring(L"CLSID\\") + folderId));

    // A handler somebody else installed after us is theirs: uninstalling neither restores nor removes it.
    THROW_IF_FAILED(add());
    seed(md, later);
    THROW_IF_FAILED(remove());
    THROW_HR_IF(E_FAIL, value(md) != later || value(batfile) != genericText || exists(journal));
}
void registration(HMODULE dll, const wchar_t* filename) {
    auto config = HandlerRegistry::configured();
    THROW_HR_IF(E_FAIL, !config || config->lookup(".RS") || !config->lookup(".md") || !config->lookup(".cpp") ||
                        !config->lookup(".lua"));
    wil::unique_hkey hive, classes;
    THROW_IF_WIN32_ERROR(RegLoadAppKeyW(filename, hive.put(), KEY_ALL_ACCESS, REG_PROCESS_APPKEY, 0));
    THROW_IF_WIN32_ERROR(RegCreateKeyExW(hive.get(), L"Software\\Classes", 0, nullptr, 0,
        KEY_ALL_ACCESS, nullptr, classes.put(), nullptr));
    THROW_IF_WIN32_ERROR(RegOverridePredefKey(HKEY_CURRENT_USER, hive.get()));
    auto restoreUser = wil::scope_exit([] { LOG_IF_WIN32_ERROR(RegOverridePredefKey(HKEY_CURRENT_USER, nullptr)); });
    THROW_IF_WIN32_ERROR(RegOverridePredefKey(HKEY_CLASSES_ROOT, classes.get()));
    auto restoreClasses = wil::scope_exit([] { LOG_IF_WIN32_ERROR(RegOverridePredefKey(HKEY_CLASSES_ROOT, nullptr)); });
    constexpr auto foreign = L".md\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}";
    constexpr auto expected = L".qoi\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}";
    constexpr auto preview = L"\\ShellEx\\{8895b1c6-b41f-4c1c-a562-0d564250836f}";
    const wchar_t other[] = L"{00000000-0000-0000-0000-000000000001}";
    const wchar_t genericText[] = L"{1531d583-8375-4d3f-b5fb-d23bbd169f22}";
    const auto seed = [&](const std::wstring& path, const wchar_t* data) {
        THROW_IF_WIN32_ERROR(RegSetKeyValueW(classes.get(), path.c_str(), nullptr, REG_SZ, data,
            static_cast<DWORD>((wcslen(data) + 1) * sizeof(wchar_t))));
    };
    THROW_IF_WIN32_ERROR(RegSetKeyValueW(classes.get(), foreign, nullptr, REG_SZ, other, sizeof(other)));
    // Owners of the preview slot: a generic text previewer and perceived types are replaceable; real owners are not.
    seed(std::wstring(L"SystemFileAssociations\\.css") + preview, genericText);
    seed(std::wstring(L"SystemFileAssociations\\.json") + preview, other);
    seed(L".yaml", L"Vendor.Yaml");
    seed(std::wstring(L"Vendor.Yaml") + preview, other);
    seed(std::wstring(L"SystemFileAssociations\\text") + preview, other);
    // A generic text previewer is only a fallback, also when it sits at the extension itself: it is replaced and comes back.
    seed(std::wstring(L".lua") + preview, genericText);
    // Another product's thumbnails for .zip stay in place: archives only ever get the preview slot.
    constexpr auto zipThumbnail = L".zip\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}";
    seed(zipThumbnail, other);
    auto value = [&](const std::wstring& path) {
        wchar_t buf[128]{};
        DWORD n = sizeof(buf);
        auto rc = RegGetValueW(classes.get(), path.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, buf, &n);
        if (rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) THROW_IF_WIN32_ERROR(rc);
        return std::wstring(buf);
    };
    const auto add = entry<Status>(dll, "DllRegisterServer");
    const auto remove = entry<Status>(dll, "DllUnregisterServer");
    THROW_IF_FAILED(add());
    THROW_IF_FAILED(add());
    THROW_HR_IF(E_FAIL, value(expected).empty() || value(foreign) != other);
    // Native archives and Windows' own media formats are previewed but never get a thumbnail provider or an icon of ours.
    std::vector<std::string_view> previewOnly(std::begin(HandlerRegistry::kPreviewOnly), std::end(HandlerRegistry::kPreviewOnly));
    previewOnly.insert(previewOnly.end(), std::begin(groups::mediaNative), std::end(groups::mediaNative));
    size_t archives = 0;
    for (const auto ext : previewOnly) {
        if (!config->lookup(ext)) continue;
        ++archives;
        const std::wstring suffix(ext.begin(), ext.end());
        THROW_HR_IF(E_FAIL, value(suffix + preview).empty());
        THROW_HR_IF(E_FAIL, !value(suffix + L"\\DefaultIcon").empty());
        if (suffix != L".zip") THROW_HR_IF(E_FAIL, !value(suffix + L"\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}").empty());
    }
    THROW_HR_IF(E_FAIL, archives == 0 || value(zipThumbnail) != other);
    // A media format Windows does not thumbnail gets the player and a poster; one it does keeps its own thumbnail.
    THROW_HR_IF(E_FAIL, value(L".flv\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}").empty() || value(std::wstring(L".flv") + preview).empty());
    THROW_HR_IF(E_FAIL, !value(L".mp4\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}").empty() || value(std::wstring(L".mp4") + preview).empty());
    THROW_HR_IF(E_FAIL, !value(L".rs\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}").empty());
    THROW_HR_IF(E_FAIL, value(std::wstring(L".css") + preview).empty());
    THROW_HR_IF(E_FAIL, value(std::wstring(L".toml") + preview).empty());
    THROW_HR_IF(E_FAIL, !value(std::wstring(L".json") + preview).empty());
    THROW_HR_IF(E_FAIL, !value(std::wstring(L".yaml") + preview).empty());
    wchar_t previewId[39]{};
    THROW_HR_IF(E_FAIL, !StringFromGUID2(__uuidof(shell::Preview), previewId, ARRAYSIZE(previewId)));
    THROW_HR_IF(E_FAIL, value(std::wstring(L".lua") + preview) != previewId);
    // Extensions with a competing thumbnail provider are replaced in HKCU only.
    THROW_HR_IF(E_FAIL, value(L".svg\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}").empty());
    for (const auto ext : HandlerRegistry::kWindowsNativeBlocklist) {
        const std::wstring suffix(ext.begin(), ext.end());
        wil::unique_hkey key;
        THROW_HR_IF(E_FAIL, RegOpenKeyExW(classes.get(), suffix.c_str(), 0, KEY_READ, key.put()) == ERROR_SUCCESS);
    }
    THROW_IF_FAILED(remove());
    THROW_IF_FAILED(remove());
    THROW_HR_IF(E_FAIL, !value(expected).empty() || value(foreign) != other);
    THROW_HR_IF(E_FAIL, !value(std::wstring(L".css") + preview).empty());
    THROW_HR_IF(E_FAIL, value(std::wstring(L"SystemFileAssociations\\.json") + preview) != other);
    THROW_HR_IF(E_FAIL, value(L".yaml") != L"Vendor.Yaml");
    THROW_HR_IF(E_FAIL, value(std::wstring(L".lua") + preview) != genericText);
    THROW_HR_IF(E_FAIL, value(zipThumbnail) != other || !value(std::wstring(L".zip") + preview).empty());
    for (const auto ext : previewOnly) {
        const std::wstring suffix(ext.begin(), ext.end());
        wil::unique_hkey archive;
        THROW_HR_IF(E_FAIL, suffix != L".zip" && RegOpenKeyExW(classes.get(), suffix.c_str(), 0, KEY_READ, archive.put()) == ERROR_SUCCESS);
    }
    wil::unique_hkey leftover;
    THROW_HR_IF(E_FAIL, RegOpenKeyExW(classes.get(), L".qoi", 0, KEY_READ, leftover.put()) == ERROR_SUCCESS);
    THROW_HR_IF(E_FAIL, RegOpenKeyExW(classes.get(), L".svg", 0, KEY_READ, leftover.put()) == ERROR_SUCCESS);
    takeover(classes.get(), add, remove);

    // A checkout that was moved leaves entries of ours pointing at the old folder: they follow the DLL on install and go
    // away on uninstall. A server with another file name is someone else's: it is refused and never removed.
    wchar_t self[MAX_PATH]{};
    THROW_LAST_ERROR_IF(!GetModuleFileNameW(dll, self, ARRAYSIZE(self)));
    const auto iconFolder = std::filesystem::path(self).parent_path() / L"icons";
    const auto iconFile = iconFolder / L"lua.ico";
    std::error_code ignored;
    const bool madeFolder = std::filesystem::create_directories(iconFolder, ignored);
    auto removeIcon = wil::scope_exit([&] {
        std::filesystem::remove(iconFile, ignored);
        if (madeFolder) std::filesystem::remove(iconFolder, ignored);
    });
    {
        std::ofstream icon(iconFile, std::ios::binary);
        icon << "icon";
        THROW_HR_IF(E_FAIL, !icon);
    }
    wchar_t thumbId[39]{};
    THROW_HR_IF(E_FAIL, !StringFromGUID2(__uuidof(shell::Thumbnail), thumbId, ARRAYSIZE(thumbId)));
    const auto thumbClass = std::wstring(L"CLSID\\") + thumbId;
    const auto thumbServer = thumbClass + L"\\InprocServer32";
    const std::wstring iconKey = L".lua\\DefaultIcon";
    const auto exists = [&](const std::wstring& path) {
        wil::unique_hkey key;
        return RegOpenKeyExW(classes.get(), path.c_str(), 0, KEY_READ, key.put()) == ERROR_SUCCESS;
    };
    const auto moved = [&] {
        seed(thumbServer, L"C:\\old\\explorer_visual_ext.dll");
        seed(iconKey, L"C:\\old\\icons\\lua.ico");
        const DWORD one = 1;
        THROW_IF_WIN32_ERROR(RegSetKeyValueW(classes.get(), iconKey.c_str(), L"ExplorerVisualExt.Created", REG_DWORD,
                                             &one, sizeof(one)));
    };
    moved();
    THROW_IF_FAILED(add());
    THROW_HR_IF(E_FAIL, _wcsicmp(value(thumbServer).c_str(), self) != 0);
    THROW_HR_IF(E_FAIL, _wcsicmp(value(iconKey).c_str(), iconFile.c_str()) != 0);
    moved();
    THROW_IF_FAILED(remove());
    THROW_HR_IF(E_FAIL, exists(thumbClass) || exists(iconKey));
    seed(thumbServer, L"C:\\vendor\\other.dll");
    THROW_HR_IF(E_FAIL, add() != HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS));
    THROW_IF_FAILED(remove());
    THROW_HR_IF(E_FAIL, value(thumbServer) != L"C:\\vendor\\other.dll");
}
}
int wmain(int argc, wchar_t** argv) try {
    if (argc != 4) return 2;
    auto com = wil::CoInitializeEx(COINIT_APARTMENTTHREADED);
    wil::unique_hmodule dll(LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
    THROW_LAST_ERROR_IF(!dll);
    providers(dll.get(), argv[2]);
    std::cout << "COM: thumbnail, read-only properties, preview and unload OK\n";
    const auto longListing = makeListing(300), shortListing = makeListing(4);
    auto removeListings = wil::scope_exit([&] {
        std::error_code ignored;
        std::filesystem::remove(longListing, ignored);
        std::filesystem::remove(shortListing, ignored);
    });
    scrolling(dll.get(), longListing, true);
    scrolling(dll.get(), shortListing, false);
    lifetime(dll.get());
    std::cout << "Preview pane: keys, wheel, scroll bar, resize and stream release OK\n";
    links(dll.get());
    std::cout << "Preview pane: links open on a full click of a safe address, Ctrl+C copies the text OK\n";
    folders(dll.get());
    std::cout << "Folder preview: shell item, listing, scrolling, empty folder and switch-off OK\n";
    registration(dll.get(), argv[3]);
    std::cout << "Private hive: registration, exclusions and removal OK\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
