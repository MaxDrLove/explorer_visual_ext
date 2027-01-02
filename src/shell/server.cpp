#include "server.h"
#include "folder_page.h"
#include "graphics.h"
#include "media.h"
#include "tools.h"
#include <shobjidl.h>
#include <servprov.h>
#include <thumbcache.h>
#include <propkey.h>
#include <propvarutil.h>
#include <commctrl.h>
#include <windowsx.h>
#include <atomic>
#include <optional>

namespace eve::shell {
std::atomic<long> locks{};

template<class... Args>
void logf(std::format_string<Args...> text, Args&&... args) noexcept try {
    log(std::format(text, std::forward<Args>(args)...).c_str());
} catch (...) {}

// Puts `text` on the clipboard as Unicode text, replacing what was there. Another program may hold the clipboard for a
// moment, so opening it is retried for about a fifth of a second.
HRESULT putOnClipboard(HWND owner, const std::wstring& text) noexcept try {
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    wil::unique_hglobal block(GlobalAlloc(GMEM_MOVEABLE, bytes));
    RETURN_LAST_ERROR_IF(!block);
    {
        const wil::unique_hglobal_locked locked(block.get());
        RETURN_LAST_ERROR_IF(!locked);
        std::memcpy(locked.get(), text.c_str(), bytes);
    }
    for (int attempt = 0; !OpenClipboard(owner); ++attempt) {
        if (attempt >= 10) RETURN_LAST_ERROR();
        Sleep(20);
    }
    const auto close = wil::scope_exit([] { CloseClipboard(); });
    RETURN_IF_WIN32_BOOL_FALSE(EmptyClipboard());
    RETURN_LAST_ERROR_IF(!SetClipboardData(CF_UNICODETEXT, block.get()));
    block.release();   // the clipboard owns the block now
    return S_OK;
} CATCH_RETURN()

template<class First, class... Others>
class Object : public First, public Others... {
    std::atomic<ULONG> refs_{1};
protected:
    Object() noexcept { ++locks; }
    virtual ~Object() noexcept { --locks; }
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) noexcept final {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == IID_IUnknown || iid == __uuidof(First)) *out = static_cast<First*>(this);
        else ((iid == __uuidof(Others) ? *out = static_cast<Others*>(this) : nullptr), ...);
        if (!*out) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept final { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() noexcept final {
        const auto n = --refs_;
        if (!n) delete this;
        return n;
    }
};
template<class... Interfaces>
class Provider : public Object<IInitializeWithStream, Interfaces...> {
    wil::com_ptr<IStream> stream_;
    std::string extension_;
protected:
    std::optional<Document> doc;
    HRESULT ensureDocument() {
        if (doc) return S_OK;
        if (!stream_) return E_UNEXPECTED;
        auto registry = HandlerRegistry::configured();
        if (!registry) { log(registry.error().message.c_str()); return registry.error().hr; }
        auto input = IByteStream::fromCom(stream_.get());
        if (!input) { log(input.error().message.c_str()); return input.error().hr; }
        auto result = registry->open(extension_, std::move(*input));
        if (!result) { log(result.error().message.c_str()); return result.error().hr; }
        doc.emplace(std::move(*result));
        return S_OK;
    }
    void reset() noexcept { doc.reset(); stream_.reset(); extension_.clear(); }
public:
    HRESULT STDMETHODCALLTYPE Initialize(IStream* stream, DWORD) noexcept final try {
        if (!stream) return E_POINTER;
        if (stream_) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        STATSTG stat{};
        RETURN_IF_FAILED(stream->Stat(&stat, STATFLAG_DEFAULT));
        wil::unique_cotaskmem_string name(stat.pwcsName);
        // Without the suffix even a valid magic number cannot establish eligibility.
        if (!name) { log("Unnamed Shell stream rejected"); return WINCODEC_ERR_UNKNOWNIMAGEFORMAT; }
        extension_ = HandlerRegistry::extensionOf(name.get());
        if (!HandlerRegistry{}.lookup(extension_)) return WINCODEC_ERR_UNKNOWNIMAGEFORMAT;
        stream_ = stream;
        logf("Initialize: {}", extension_);
        return S_OK;
    } CATCH_RETURN()
};

struct Thumbnail final : Provider<IThumbnailProvider> {
    HRESULT STDMETHODCALLTYPE GetThumbnail(UINT side, HBITMAP* out, WTS_ALPHATYPE* alpha) noexcept override try {
        if (!out || !alpha) return E_POINTER;
        *out = nullptr;
        *alpha = WTSAT_UNKNOWN;
        if (!side) return E_INVALIDARG;
        RETURN_IF_FAILED(ensureDocument());
        auto bitmap = doc->handler->render_thumbnail(*doc, std::min(side, maxSide));
        if (!bitmap) { log(bitmap.error().message.c_str()); return bitmap.error().hr; }
        *out = bitmap->handle.release();
        *alpha = WTSAT_ARGB;
        return S_OK;
    } CATCH_RETURN()
};
struct PropertyStore final : Provider<IPropertyStore> {
    std::optional<Properties> props;
    HRESULT load() {
        if (props) return S_OK;
        RETURN_IF_FAILED(ensureDocument());
        auto result = doc->handler->read_properties(*doc);
        if (!result) { log(result.error().message.c_str()); return result.error().hr; }
        props.emplace(std::move(*result));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCount(DWORD* count) noexcept override try {
        if (!count) return E_POINTER;
        *count = 0;
        RETURN_IF_FAILED(load());
        *count = props->width && props->height ? 3 : 1;
        return S_OK;
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE GetAt(DWORD index, PROPERTYKEY* key) noexcept override try {
        if (!key) return E_POINTER;
        DWORD count{};
        RETURN_IF_FAILED(GetCount(&count));
        if (index >= count) return E_INVALIDARG;
        *key = !index ? PKEY_Comment : index == 1 ? PKEY_Image_HorizontalSize : PKEY_Image_VerticalSize;
        return S_OK;
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE GetValue(REFPROPERTYKEY key, PROPVARIANT* value) noexcept override try {
        if (!value) return E_POINTER;
        PropVariantInit(value);
        RETURN_IF_FAILED(load());
        if (IsEqualPropertyKey(key, PKEY_Comment)) return InitPropVariantFromString(props->comment.c_str(), value);
        if (props->width && props->height) {
            if (IsEqualPropertyKey(key, PKEY_Image_HorizontalSize)) return InitPropVariantFromUInt32(props->width, value);
            if (IsEqualPropertyKey(key, PKEY_Image_VerticalSize)) return InitPropVariantFromUInt32(props->height, value);
        }
        return S_OK;
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE SetValue(REFPROPERTYKEY, REFPROPVARIANT) noexcept override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Commit() noexcept override { return STG_E_ACCESSDENIED; }
};

// Where a preview window gets its pages from: the stream of a file (Preview) or the path of a folder (FolderPreview).
// Both sources offer loaded(), page() and release() to PreviewWindow and carry the COM interfaces of a preview handler.
struct StreamSource : Provider<IPreviewHandler, IOleWindow, IObjectWithSite> {
protected:
    [[nodiscard]] bool loaded() const noexcept { return doc.has_value(); }
    // The document being previewed; the window reads and writes its player state (audio and video).
    [[nodiscard]] Document* document() noexcept { return doc ? &*doc : nullptr; }
    Result<PreviewPage> page(UINT side, const Viewport& view, size_t at) {
        if (const auto hr = ensureDocument(); FAILED(hr)) return fail("The document cannot be opened", hr);
        doc->view = view;
        return doc->handler->render_preview_page(*doc, side, at);
    }
    Result<std::wstring> text() {
        if (const auto hr = ensureDocument(); FAILED(hr)) return fail("The document cannot be opened", hr);
        return doc->handler->extract_text(*doc);
    }
    void release() noexcept { reset(); }
};
struct FolderSource : Object<IInitializeWithItem, IPreviewHandler, IOleWindow, IObjectWithSite> {
    HRESULT STDMETHODCALLTYPE Initialize(IShellItem* item, DWORD) noexcept final try {
        if (!item) return E_POINTER;
        if (!path_.empty()) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        wil::unique_cotaskmem_string name;
        // Virtual folders (This PC, libraries) have no file system path and are not previewed.
        RETURN_IF_FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, name.put()));
        path_ = name.get();
        logf("Initialize: folder");
        return S_OK;
    } CATCH_RETURN()
protected:
    [[nodiscard]] bool loaded() const noexcept { return !path_.empty(); }
    [[nodiscard]] Document* document() noexcept { return nullptr; }
    Result<PreviewPage> page(UINT side, const Viewport& view, size_t at) {
        auto registry = HandlerRegistry::configured();
        if (!registry) return std::unexpected(registry.error());
        if (!registry->folders) return fail("Folder previews are disabled in config.json", E_ACCESSDENIED);
        return folderPage(path_, registry->language, side, view, at);
    }
    Result<std::wstring> text() { return fail("A folder listing has no text to copy", E_NOTIMPL); }
    void release() noexcept { path_.clear(); }
private:
    std::wstring path_;
};

template<class Source>
struct PreviewWindow : Source {
    static constexpr UINT_PTR resizeTimer = 2;
    static constexpr int gutter = 18;   // width of the scroll-bar hit area, in displayed pixels
    HWND parent{}, child{};
    RECT rect{};
    wil::com_ptr<IUnknown> site;
    std::optional<Bitmap> image;
    size_t first{}, visible{}, total{};   // scroll state reported by the handler (`total == 0`: not scrollable)
    UINT side{};                          // side the current bitmap was rendered for
    Viewport shown;                       // pane size and DPI the current bitmap was rendered for
    int wheel{};                          // wheel delta not yet converted into rows
    bool dragging{};
    std::vector<PreviewLink> links;       // hyperlinks of the current page, in the pixels of its bitmap
    std::wstring pressed;                 // the link under the mouse button while it is held down
    // Audio and video pages (MediaHandler): transport controls, live frames and the engine that plays the file.
    static constexpr UINT_PTR playTimer = 3;
    static constexpr UINT mediaMessage = WM_APP + 7;   // posted by the media engine's threads when its state changes
    enum class Grab : uint8_t { none, seek, volume };
    std::vector<PreviewControl> controls;   // the page's transport controls, in the pixels of its bitmap
    RECT videoArea{};                       // where live frames go, in the same pixels; empty for audio and still pages
    std::unique_ptr<media::Player> player;  // created by the first press of Play
    std::optional<Bitmap> live;             // the newest video frame, as large as videoArea
    bool liveValid{};                       // `live` holds a decoded frame
    Grab grab{};                            // the slider being dragged
    ULONGLONG grabbedAt{};                  // when the page was last redrawn for a drag
    PlayerMode shownMode{PlayerMode::idle};
    long long shownSecond{-1};              // the second and the mode the page was last drawn for
    std::optional<double> pendingSeek;      // where to jump once the engine knows the length of the file
    ~PreviewWindow() noexcept override { Unload(); }

    // Pages of the handlers that do not use the pane's rectangle are squares, so the shorter side decides the resolution.
    [[nodiscard]] UINT wanted() const noexcept {
        const LONG width = std::max<LONG>(rect.right - rect.left, 0), height = std::max<LONG>(rect.bottom - rect.top, 0);
        return static_cast<UINT>(std::clamp<LONG>(std::min(width, height), 320, 2048));
    }
    // The other handlers draw one page that fills the pane, at the pane's DPI so the type keeps its physical size.
    [[nodiscard]] Viewport view() const noexcept {
        const auto dpi = parent ? GetDpiForWindow(parent) : 0;
        return {static_cast<UINT>(std::max<LONG>(rect.right - rect.left, 0)),
                static_cast<UINT>(std::max<LONG>(rect.bottom - rect.top, 0)), dpi ? dpi : 96};
    }
    [[nodiscard]] bool scrollable() const noexcept { return total > visible && visible > 0; }
    [[nodiscard]] RECT destination(const RECT& client) const noexcept {
        if (!image || !image->width || !image->height) return {};
        const double factor = std::min(double(client.right) / image->width, double(client.bottom) / image->height);
        const int cx = std::max(1, static_cast<int>(image->width * factor));
        const int cy = std::max(1, static_cast<int>(image->height * factor));
        const int x = (client.right - cx) / 2, y = (client.bottom - cy) / 2;
        return {x, y, x + cx, y + cy};
    }
    [[nodiscard]] int thumbLength(int length) const noexcept {
        return std::clamp(static_cast<int>(double(length) * double(visible) / double(total)), std::min(24, length), length);
    }
    // A point of the window as a point of the page's bitmap; nothing when it is outside the page. The bitmap is stretched
    // over the window while a resize settles, so the point is mapped back into bitmap pixels.
    [[nodiscard]] std::optional<POINT> inBitmap(POINT point) const noexcept {
        if (!image || !image->width || !image->height || !child) return std::nullopt;
        RECT client{};
        GetClientRect(child, &client);
        const RECT area = destination(client);
        const int width = area.right - area.left, height = area.bottom - area.top;
        if (width <= 0 || height <= 0 || point.x < area.left || point.x >= area.right || point.y < area.top || point.y >= area.bottom)
            return std::nullopt;
        return POINT{static_cast<LONG>(int64_t(point.x - area.left) * image->width / width),
                     static_cast<LONG>(int64_t(point.y - area.top) * image->height / height)};
    }
    // The link under a point of the window, if any.
    [[nodiscard]] const PreviewLink* linkAt(POINT point) const noexcept {
        if (links.empty()) return nullptr;
        const auto at = inBitmap(point);
        if (!at) return nullptr;
        const auto hit = std::ranges::find_if(links, [&](const PreviewLink& link) { return PtInRect(&link.area, *at) != FALSE; });
        return hit == links.end() ? nullptr : &*hit;
    }
    // The transport control under a point of the window; the first in the page's list wins (the video area comes last).
    [[nodiscard]] const PreviewControl* controlAt(POINT point) const noexcept {
        if (controls.empty()) return nullptr;
        const auto at = inBitmap(point);
        if (!at) return nullptr;
        const auto hit = std::ranges::find_if(controls, [&](const PreviewControl& control) { return PtInRect(&control.area, *at) != FALSE; });
        return hit == controls.end() ? nullptr : &*hit;
    }
    // A rectangle of the page's bitmap in the pixels of the window.
    [[nodiscard]] RECT toClient(const RECT& r) const noexcept {
        RECT client{};
        GetClientRect(child, &client);
        const RECT area = destination(client);
        const double sx = double(area.right - area.left) / image->width, sy = double(area.bottom - area.top) / image->height;
        return {area.left + std::lround(r.left * sx), area.top + std::lround(r.top * sy), area.left + std::lround(r.right * sx),
                area.top + std::lround(r.bottom * sy)};
    }
    // The pane's hooks for opening links and copying text: the site's own when it offers them (tests), else the system's.
    [[nodiscard]] wil::com_ptr<IPreviewActions> actions() const noexcept try {
        wil::com_ptr<IPreviewActions> found;
        if (const auto services = site ? site.try_query<IServiceProvider>() : nullptr)
            if (FAILED(services->QueryService(__uuidof(IPreviewActions), IID_PPV_ARGS(found.put())))) found.reset();
        return found;
    } catch (...) {
        return nullptr;
    }
    void open(const std::wstring& target) const noexcept {
        // The handlers only hand out safe addresses; this is the second check, at the point of use.
        if (!isOpenableLink(target)) return;
        const auto hook = actions();
        const HRESULT hr = hook ? hook->OpenLink(target.c_str()) : launchUri(target.c_str());
        if (FAILED(hr)) logf("Opening a link failed ({:#010x})", static_cast<unsigned>(hr));
    }
    // Ctrl+C: the document's text goes to the clipboard. False when there is nothing to copy (an image, a folder, a
    // document only partly shown), so the host can still treat the key as its own.
    bool copy() noexcept try {
        if (!this->loaded()) return false;
        auto text = this->text();
        if (!text) {
            log(text.error().message.c_str());
            return false;
        }
        std::erase(*text, L'\0');   // a NUL would end the text for most programs that paste it
        if (text->empty()) return false;
        const auto hook = actions();
        const HRESULT hr = hook ? hook->CopyText(text->c_str()) : putOnClipboard(child, *text);
        if (FAILED(hr)) {
            logf("Copying failed ({:#010x})", static_cast<unsigned>(hr));
            return false;
        }
        return true;
    } catch (...) {
        log("Copying failed");
        return false;
    }
    // ---- audio and video ----------------------------------------------------------------------------------------------
    // The media handler draws the transport bar from Document::media; these functions change that state and redraw.
    void refresh() noexcept try {
        if (!this->loaded() || !image) return;
        if (SUCCEEDED(render(first)) && child) InvalidateRect(child, nullptr, FALSE);
    } catch (...) {
        log("Redrawing the player failed");
    }
    void startTimer() const noexcept {
        if (child) SetTimer(child, playTimer, live ? 33 : 200, nullptr);
    }
    // Opens the player on the first use. A file it cannot open leaves the page in its "cannot be played" state.
    [[nodiscard]] bool ensurePlayer() noexcept try {
        if (player) return true;
        Document* d = this->document();
        if (!d || !child) return false;
        const auto giveUp = [&](const ExtError& error) {
            log(error.message.c_str());
            d->media.mode = PlayerMode::failed;
            refresh();
            return false;
        };
        auto share = media::shareOf(*d);
        if (!share) return giveUp(share.error());
        const HWND window = child;
        auto opened = media::Player::open(*share, L"media" + widen(d->extension),
                                          {.video = media::hasVideo(*d), .notify = [window] { PostMessageW(window, mediaMessage, 0, 0); }});
        if (!opened) return giveUp(opened.error());
        player = std::move(*opened);
        d->media.mode = PlayerMode::loading;
        player->setVolume(d->media.volume);
        player->setMuted(d->media.muted);
        return true;
    } catch (...) {
        log("Starting the player failed");
        return false;
    }
    // Remembers the current video picture as the one the page shows while nothing plays.
    void keepLive() noexcept try {
        Document* d = this->document();
        if (!d || !live || !liveValid) return;
        auto copy = dib(live->width, live->height);
        std::memcpy(copy.bits, live->bits, size_t{live->width} * live->height * 4);
        media::keepStill(*d, std::move(copy));
    } catch (...) {
        log("Keeping the video picture failed");
    }
    void paintLive(HDC dc, const RECT& to) const noexcept {
        if (!live || !liveValid || to.right <= to.left || to.bottom <= to.top) return;
        wil::unique_hdc source(CreateCompatibleDC(dc));
        if (!source) return;
        const auto old = SelectObject(source.get(), live->handle.get());
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchBlt(dc, to.left, to.top, to.right - to.left, to.bottom - to.top, source.get(), 0, 0, static_cast<int>(live->width),
                   static_cast<int>(live->height), SRCCOPY);
        SelectObject(source.get(), old);
    }
    // A new video frame goes straight to the window: the page around it has not changed.
    void blitLive() const noexcept {
        if (!child || !image || !live || !liveValid) return;
        if (const HDC dc = GetDC(child)) {
            paintLive(dc, toClient(videoArea));
            ReleaseDC(child, dc);
        }
    }
    // Follows the engine: position, length and mode into the page state, new frames onto the screen, and a redraw when
    // the second or the mode changed. Runs from the timer and whenever the engine reports something.
    void tick() noexcept try {
        Document* d = this->document();
        if (!player || !d || !child) return;
        auto& state = d->media;
        const PlayerMode mode = player->mode();
        const double length = player->duration();
        if (length > 0) state.duration = length;
        if (pendingSeek && length > 0 && mode != PlayerMode::failed) {
            player->seek(*pendingSeek);
            state.position = *pendingSeek;
            pendingSeek.reset();
        }
        if (grab != Grab::seek && !pendingSeek) state.position = player->position();
        bool redraw = false;
        if (live && (mode == PlayerMode::playing || mode == PlayerMode::paused) && player->frame(*live)) {
            liveValid = true;
            if (mode == PlayerMode::playing) {
                blitLive();
            } else {
                keepLive();   // a new picture while paused: a jump has finished
                redraw = true;
            }
        }
        if (shownMode == PlayerMode::playing && mode != PlayerMode::playing && mode != PlayerMode::loading) {
            keepLive();   // playing has stopped: the last frame stays on the page
            redraw = true;
        }
        state.mode = mode;
        const auto second = static_cast<long long>(state.position);
        if (mode != shownMode || second != shownSecond) redraw = true;
        shownMode = mode;
        shownSecond = second;
        if (mode == PlayerMode::playing || mode == PlayerMode::loading) startTimer();
        else KillTimer(child, playTimer);
        if (redraw) refresh();
    } catch (...) {
        log("Following the player failed");
    }
    void togglePlay() noexcept {
        Document* d = this->document();
        if (!d || !d->media.playable || d->media.mode == PlayerMode::failed) return;
        const bool fresh = !player;
        if (!ensurePlayer()) return;
        if (!fresh) {
            // A finished file starts again; a file that is still loading stops loading into playback.
            if (player->mode() == PlayerMode::playing || player->mode() == PlayerMode::loading) player->pause();
            else player->play();
        }
        startTimer();
        tick();
    }
    void seekTo(double seconds) noexcept {
        Document* d = this->document();
        if (!d || !d->media.playable || !ensurePlayer()) return;
        pendingSeek = std::max(0.0, seconds);
        startTimer();
        tick();
    }
    void toggleMute() noexcept {
        Document* d = this->document();
        if (!d) return;
        d->media.muted = !d->media.muted;
        if (player) player->setMuted(d->media.muted);
        refresh();
    }
    void setVolume(double volume, bool redraw = true) noexcept {
        Document* d = this->document();
        if (!d) return;
        d->media.volume = std::clamp(volume, 0.0, 1.0);
        d->media.muted = false;
        if (player) {
            player->setVolume(d->media.volume);
            player->setMuted(false);
        }
        if (redraw) refresh();
    }
    void skip(double seconds) noexcept {
        Document* d = this->document();
        if (!d || !d->media.playable) return;
        double target = d->media.position + seconds;
        if (d->media.duration > 0) target = std::min(target, d->media.duration);
        d->media.position = std::max(0.0, target);
        seekTo(d->media.position);
        refresh();
    }
    // A point of the window along a slider, as a fraction of its length; the pointer may leave the slider while dragging.
    [[nodiscard]] double fractionAt(const PreviewControl& control, int x) const noexcept {
        RECT client{};
        GetClientRect(child, &client);
        const RECT area = destination(client);
        const int width = area.right - area.left;
        if (width <= 0 || !image) return 0;
        const double atBitmap = double(x - area.left) * image->width / width;
        const double length = std::max<double>(1, control.area.right - control.area.left);
        return std::clamp((atBitmap - control.area.left) / length, 0.0, 1.0);
    }
    // Moves the grabbed slider to the pointer; letting go (`finish`) makes a jump happen.
    void dragTo(int x, bool finish = false) noexcept {
        Document* d = this->document();
        if (!d || grab == Grab::none) return;
        const auto kind = grab == Grab::seek ? ControlKind::seek : ControlKind::volume;
        const auto slider = std::ranges::find(controls, kind, &PreviewControl::kind);
        if (slider == controls.end()) return;
        const double fraction = fractionAt(*slider, x);
        const auto now = GetTickCount64();
        const bool redraw = finish || now - grabbedAt >= 33;   // about 30 redraws a second while dragging
        if (grab == Grab::seek) {
            if (d->media.duration <= 0) return;
            d->media.position = fraction * d->media.duration;
            if (finish) seekTo(d->media.position);
        } else {
            setVolume(fraction, false);
        }
        if (redraw) {
            grabbedAt = now;
            refresh();
        }
    }
    void press(const PreviewControl& control, POINT at) noexcept {
        const ControlKind kind = control.kind;   // the page is redrawn below, which replaces the control list
        switch (kind) {
        case ControlKind::play: togglePlay(); break;
        case ControlKind::mute: toggleMute(); break;
        case ControlKind::seek:
        case ControlKind::volume:
            grab = kind == ControlKind::seek ? Grab::seek : Grab::volume;
            SetCapture(child);
            dragTo(at.x);
            break;
        }
    }
    bool mediaKey(WPARAM code) noexcept {
        if (controls.empty() || (GetKeyState(VK_CONTROL) & 0x8000) || (GetKeyState(VK_MENU) & 0x8000)) return false;
        switch (code) {
        case VK_SPACE: togglePlay(); return true;
        case VK_LEFT: skip(-5); return true;
        case VK_RIGHT: skip(5); return true;
        case VK_UP:
            if (const Document* d = this->document()) setVolume(d->media.volume + 0.1);
            return true;
        case VK_DOWN:
            if (const Document* d = this->document()) setVolume(d->media.volume - 0.1);
            return true;
        case 'M': toggleMute(); return true;
        default: return false;
        }
    }
    // Stops playback and frees the engine; it must go before the document, whose stream it reads.
    void stopMedia() noexcept try {
        if (child) KillTimer(child, playTimer);
        player.reset();
        live.reset();
        liveValid = false;
        controls.clear();
        videoArea = {};
        grab = Grab::none;
        pendingSeek.reset();
        shownMode = PlayerMode::idle;
        shownSecond = -1;
    } catch (...) {
        log("Stopping the player failed");
    }
    void setVideoArea(const RECT& area) {
        videoArea = area;
        const LONG width = area.right - area.left, height = area.bottom - area.top;
        if (width <= 0 || height <= 0) {
            live.reset();
            liveValid = false;
        } else if (!live || live->width != static_cast<UINT>(width) || live->height != static_cast<UINT>(height)) {
            live.emplace(dib(static_cast<UINT>(width), static_cast<UINT>(height)));
            liveValid = false;
        }
    }
    HRESULT render(size_t at) {
        const auto target = wanted();
        const auto now = view();
        auto page = this->page(target, now, at);
        if (!page) { log(page.error().message.c_str()); return page.error().hr; }
        side = target;
        shown = now;
        first = page->first;
        visible = page->visible;
        total = page->total;
        links = std::move(page->links);
        controls = std::move(page->controls);
        setVideoArea(page->video);
        image.emplace(std::move(page->bitmap));
        return S_OK;
    }
    // A failed re-render keeps the page that is already on screen.
    void scrollTo(size_t at) noexcept try {
        if (!scrollable() || !this->loaded()) return;
        const auto before = first;
        if (FAILED(render(at))) return;
        if (child && first != before) InvalidateRect(child, nullptr, FALSE);
    } catch (...) {
        log("Scrolling failed");
    }
    void scrollBy(long long rows) noexcept {
        const auto target = std::clamp<long long>(static_cast<long long>(first) + rows, 0, static_cast<long long>(total));
        scrollTo(static_cast<size_t>(target));
    }
    bool key(WPARAM code) noexcept {
        if (code == 'C' && (GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000)) return copy();
        if (mediaKey(code)) return true;
        if (!scrollable()) return false;
        const long long page = std::max<long long>(1, static_cast<long long>(visible) - 1);
        switch (code) {
        case VK_UP: scrollBy(-1); return true;
        case VK_DOWN: scrollBy(1); return true;
        case VK_PRIOR: scrollBy(-page); return true;
        case VK_NEXT: scrollBy(page); return true;
        case VK_HOME: scrollTo(0); return true;
        case VK_END: scrollTo(total); return true;
        default: return false;
        }
    }
    void drag(int y) noexcept {
        RECT client{};
        GetClientRect(child, &client);
        const auto area = destination(client);
        const int length = area.bottom - area.top - 6;
        if (length < 8 || !scrollable()) return;
        const int thumb = thumbLength(length), travel = std::max(1, length - thumb);
        const double ratio = std::clamp(double(y - area.top - 3 - thumb / 2) / travel, 0.0, 1.0);
        scrollTo(static_cast<size_t>(ratio * double(total - visible) + 0.5));
    }
    static void fill(HDC dc, const RECT& r, COLORREF color) noexcept {
        SetDCBrushColor(dc, color);
        FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    void paintScroll(HDC dc, const RECT& area) const noexcept {
        constexpr int width = 6, margin = 3;
        const int length = area.bottom - area.top - 2 * margin;
        if (length < 8 || !scrollable()) return;
        const bool light = lightTheme();
        const int thumb = thumbLength(length), travel = length - thumb;
        const int top = area.top + margin + static_cast<int>(double(travel) * double(first) / double(total - visible));
        const RECT track{area.right - margin - width, area.top + margin, area.right - margin, area.bottom - margin};
        fill(dc, track, light ? RGB(0xea, 0xee, 0xf2) : RGB(0x2c, 0x38, 0x4a));
        fill(dc, {track.left, top, track.right, top + thumb}, light ? RGB(0xaf, 0xb8, 0xc1) : RGB(0x7c, 0x8b, 0xa3));
    }
    // Draws the page and, when there is more to see, the scroll bar. Used by WM_PAINT and WM_PRINTCLIENT.
    void draw(HDC dc, const RECT& r) const noexcept {
        // Composite off screen so a scroll does not flicker.
        wil::unique_hdc memory(CreateCompatibleDC(dc));
        wil::unique_hbitmap canvas(memory ? CreateCompatibleBitmap(dc, r.right, r.bottom) : nullptr);
        HGDIOBJ previous = canvas ? SelectObject(memory.get(), canvas.get()) : nullptr;
        HDC target = canvas ? memory.get() : dc;
        // Explorer's own pane is not white in the dark theme, so the bands around a square page must not be either.
        fill(target, r, lightTheme() ? RGB(0xff, 0xff, 0xff) : RGB(0x20, 0x20, 0x20));
        if (image) {
            const auto area = destination(r);
            if (wil::unique_hdc src{CreateCompatibleDC(dc)}) {
                auto old = SelectObject(src.get(), image->handle.get());
                if (!AlphaBlend(target, area.left, area.top, area.right - area.left, area.bottom - area.top, src.get(), 0, 0,
                                static_cast<int>(image->width), static_cast<int>(image->height),
                                {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA})) log("AlphaBlend failed");
                SelectObject(src.get(), old);
            } else log("CreateCompatibleDC failed");
            // Frames are live while the file plays; otherwise the page itself shows the poster or the last picture.
            if (player && player->mode() == PlayerMode::playing) paintLive(target, toClient(videoArea));
            paintScroll(target, area);
        }
        if (canvas) {
            BitBlt(dc, 0, 0, r.right, r.bottom, memory.get(), 0, 0, SRCCOPY);
            SelectObject(memory.get(), previous);
        }
    }
    void paint(HWND hwnd) const noexcept {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r{};
        GetClientRect(hwnd, &r);
        draw(dc, r);
        EndPaint(hwnd, &ps);
    }
    static LRESULT CALLBACK event(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) noexcept try {
        auto self = reinterpret_cast<PreviewWindow*>(data);
        switch (msg) {
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, event, 1);
            self->child = nullptr;
            break;
        case WM_ERASEBKGND:
            if (self->image) return 1;
            break;
        case WM_PAINT:
            if (self->image) {
                self->paint(hwnd);
                return 0;
            }
            break;
        case WM_PRINTCLIENT:
            if (self->image && w) {
                RECT r{};
                GetClientRect(hwnd, &r);
                self->draw(reinterpret_cast<HDC>(w), r);
                return 0;
            }
            break;
        case WM_GETDLGCODE:
            return DefSubclassProc(hwnd, msg, w, l) | DLGC_WANTARROWS;
        case WM_NCHITTEST:
            // The STATIC class is transparent to the mouse, so clicks, drags and the wheel would go to the host window.
            return HTCLIENT;
        case WM_KEYDOWN:
            if (self->key(w)) return 0;
            break;
        case WM_MOUSEWHEEL:
            if (!self->scrollable()) break;
            {
                UINT lines = 3;
                SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
                self->wheel += GET_WHEEL_DELTA_WPARAM(w);
                const int notches = self->wheel / WHEEL_DELTA;
                if (notches) {
                    self->wheel -= notches * WHEEL_DELTA;
                    const long long rows = lines == WHEEL_PAGESCROLL ? std::max<long long>(1, static_cast<long long>(self->visible) - 1)
                                                                      : std::max<long long>(1, lines);
                    self->scrollBy(-notches * rows);
                }
            }
            return 0;
        case WM_LBUTTONDOWN:
            ::SetFocus(hwnd);
            {
                RECT client{};
                GetClientRect(hwnd, &client);
                const auto area = self->destination(client);
                const POINT at{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
                if (self->scrollable() && at.x >= area.right - gutter && at.x < area.right && at.y >= area.top && at.y < area.bottom) {
                    self->dragging = true;
                    SetCapture(hwnd);
                    self->drag(at.y);
                } else if (const auto* link = self->linkAt(at)) {
                    // Like a browser link, it opens when the button is released over the same link.
                    self->pressed = link->target;
                    SetCapture(hwnd);
                } else if (const auto* control = self->controlAt(at)) {
                    self->press(*control, at);
                }
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCLIENT && !self->dragging) {
                POINT at{};
                if (GetCursorPos(&at) && ScreenToClient(hwnd, &at) && (self->linkAt(at) || self->controlAt(at))) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            break;
        case WM_MOUSEMOVE:
            if (self->dragging) self->drag(GET_Y_LPARAM(l));
            else if (self->grab != Grab::none) self->dragTo(GET_X_LPARAM(l));
            break;
        case WM_LBUTTONUP: {
            const bool captured = self->dragging || !self->pressed.empty() || self->grab != Grab::none;
            const std::wstring target = std::move(self->pressed);
            self->pressed.clear();
            self->dragging = false;
            if (self->grab != Grab::none) {
                self->dragTo(GET_X_LPARAM(l), true);
                self->grab = Grab::none;
            }
            if (captured) ReleaseCapture();
            if (!target.empty()) {
                const auto* link = self->linkAt({GET_X_LPARAM(l), GET_Y_LPARAM(l)});
                if (link && link->target == target) self->open(target);
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            self->dragging = false;
            self->grab = Grab::none;
            self->pressed.clear();
            break;
        case WM_TIMER:
            if (w == resizeTimer) {
                KillTimer(hwnd, resizeTimer);
                if (self->loaded() && self->image) {
                    if (SUCCEEDED(self->render(self->first))) InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            if (w == playTimer) {
                self->tick();
                return 0;
            }
            break;
        case mediaMessage:
            self->tick();
            return 0;
        }
        return DefSubclassProc(hwnd, msg, w, l);
    } catch (...) {
        log("Preview window procedure failed");
        return DefSubclassProc(hwnd, msg, w, l);
    }
    HRESULT STDMETHODCALLTYPE SetWindow(HWND hwnd, const RECT* bounds) noexcept override try {
        if (!IsWindow(hwnd) || !bounds) {
            // Explorer keeps the host window it made for a folder window, so that window dies with prevhost.exe.
            logf("SetWindow: invalid host window {}", static_cast<void*>(hwnd));
            return E_INVALIDARG;
        }
        logf("SetWindow {} {}x{}", static_cast<void*>(hwnd), bounds->right - bounds->left, bounds->bottom - bounds->top);
        if (child && hwnd != parent) {
            SetLastError(0);
            if (!SetParent(child, hwnd) && GetLastError()) RETURN_LAST_ERROR();
        }
        parent = hwnd;
        return SetRect(bounds);
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE SetRect(const RECT* bounds) noexcept override try {
        if (!bounds) return E_POINTER;
        if (bounds->right < bounds->left || bounds->bottom < bounds->top ||
            int64_t(bounds->right) - bounds->left > INT_MAX || int64_t(bounds->bottom) - bounds->top > INT_MAX)
            return E_INVALIDARG;
        rect = *bounds;
        if (child) {
            RETURN_IF_WIN32_BOOL_FALSE(MoveWindow(child, rect.left, rect.top,
                rect.right-rect.left, rect.bottom-rect.top, TRUE));
            // While the pane is being dragged the old page is just scaled; it is redrawn once the size settles.
            const auto now = view();
            if (image && (now.width != shown.width || now.height != shown.height || now.dpi != shown.dpi))
                SetTimer(child, resizeTimer, 150, nullptr);
        }
        return S_OK;
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE DoPreview() noexcept override try {
        if (!parent || child) {
            logf("DoPreview: unexpected call (parent {}, window {})", static_cast<void*>(parent), static_cast<void*>(child));
            return E_UNEXPECTED;
        }
        const auto started = GetTickCount64();
        if (const auto hr = render(0); FAILED(hr)) {
            logf("DoPreview: rendering failed ({:#010x})", static_cast<unsigned>(hr));
            return hr;
        }
        child = CreateWindowExW(0, L"STATIC", nullptr, WS_CHILD | WS_CLIPSIBLINGS, rect.left, rect.top,
            rect.right-rect.left, rect.bottom-rect.top, parent, nullptr, nullptr, nullptr);
        if (!child) logf("DoPreview: CreateWindowEx failed ({})", GetLastError());
        RETURN_LAST_ERROR_IF(!child);
        if (!SetWindowSubclass(child, event, 1, reinterpret_cast<DWORD_PTR>(this))) {
            DestroyWindow(child);
            child = nullptr;
            return E_FAIL;
        }
        ShowWindow(child, SW_SHOWNOACTIVATE);
        logf("DoPreview: shown in {} ms", GetTickCount64() - started);
        return S_OK;
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE Unload() noexcept override try {
        logf("Unload");
        HRESULT result = S_OK;
        stopMedia();
        if (child) {
            KillTimer(child, resizeTimer);
            RemoveWindowSubclass(child, event, 1);
            // The host may already have destroyed the pane, and this window with it. The handler state is released either way.
            if (IsWindow(child) && !DestroyWindow(child)) result = HRESULT_FROM_WIN32(GetLastError());
            child = nullptr;
        }
        image.reset();
        links.clear();
        pressed.clear();
        first = visible = total = 0;
        side = 0;
        shown = {};
        wheel = 0;
        dragging = false;
        this->release();
        return result;
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE SetFocus() noexcept override {
        if (!child) return E_UNEXPECTED;
        ::SetFocus(child);
        return GetFocus() == child ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE QueryFocus(HWND* hwnd) noexcept override {
        if (!hwnd) return E_POINTER;
        *hwnd = GetFocus();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE TranslateAccelerator(MSG* msg) noexcept override try {
        if (!msg) return E_POINTER;
        // Scrolling keys are ours while the preview has the focus; everything else (Tab, Alt, ...) goes to the host.
        if (msg->message == WM_KEYDOWN && child && GetFocus() == child && key(msg->wParam)) return S_OK;
        auto frame = site ? site.try_query<IPreviewHandlerFrame>() : nullptr;
        return frame ? frame->TranslateAccelerator(msg) : S_FALSE;
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE GetWindow(HWND* hwnd) noexcept override {
        if (!hwnd) return E_POINTER;
        *hwnd = child ? child : parent;
        return *hwnd ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(BOOL) noexcept override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* value) noexcept override try {
        site = value;
        return S_OK;
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE GetSite(REFIID iid, void** out) noexcept override try {
        if (!out) return E_POINTER;
        *out = nullptr;
        return site ? site->QueryInterface(iid, out) : E_FAIL;
    } CATCH_RETURN()
};

template<class T> HRESULT create(REFIID iid, void** out) {
    auto p = new T();
    auto cleanup = wil::scope_exit([&] { p->Release(); });
    return p->QueryInterface(iid, out);
}
struct Preview final : PreviewWindow<StreamSource> {};
struct FolderPreview final : PreviewWindow<FolderSource> {};
template<class T>
struct Factory final : Object<IClassFactory> {
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** out) noexcept override try {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        return create<T>(iid, out);
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) noexcept override {
        locks += lock ? 1 : -1;
        return S_OK;
    }
};
}

extern "C" HRESULT __stdcall EveGetClassObject(REFCLSID id, REFIID iid, void** out) noexcept try {
    using namespace eve::shell;
    if (!out) return E_POINTER;
    *out = nullptr;
    if (id == __uuidof(Thumbnail)) return create<Factory<Thumbnail>>(iid, out);
    if (id == __uuidof(Preview)) return create<Factory<Preview>>(iid, out);
    if (id == __uuidof(FolderPreview)) return create<Factory<FolderPreview>>(iid, out);
    if (id == __uuidof(PropertyStore)) return create<Factory<PropertyStore>>(iid, out);
    return CLASS_E_CLASSNOTAVAILABLE;
} CATCH_RETURN()
extern "C" HRESULT __stdcall EveCanUnloadNow() noexcept {
    return eve::shell::locks.load() == 0 ? S_OK : S_FALSE;
}
