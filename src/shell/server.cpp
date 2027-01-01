#include "server.h"
#include <shobjidl.h>
#include <thumbcache.h>
#include <propkey.h>
#include <propvarutil.h>
#include <commctrl.h>
#include <atomic>
#include <optional>

namespace eve::shell {
std::atomic<long> locks{};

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
        log("Shell stream initialized");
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

struct Preview final : Provider<IPreviewHandler, IOleWindow, IObjectWithSite> {
    HWND parent{}, child{};
    RECT rect{};
    wil::com_ptr<IUnknown> site;
    std::optional<Bitmap> image;
    ~Preview() noexcept override { Unload(); }
    static LRESULT CALLBACK event(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) noexcept {
        auto self = reinterpret_cast<Preview*>(data);
        if (msg == WM_NCDESTROY) {
            RemoveWindowSubclass(hwnd, event, 1);
            self->child = nullptr;
        }
        if (msg == WM_PAINT && self->image) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT r{};
            GetClientRect(hwnd, &r);
            FillRect(dc, &r, GetSysColorBrush(COLOR_WINDOW));
            const auto& b = *self->image;
            const auto width = static_cast<int>(b.width), height = static_cast<int>(b.height);
            const double factor = std::min(double(r.right)/width, double(r.bottom)/height);
            const int cx = static_cast<int>(width*factor), cy = static_cast<int>(height*factor);
            if (HDC src = CreateCompatibleDC(dc)) {
                auto old = SelectObject(src, b.handle.get());
                if (!AlphaBlend(dc, (r.right-cx)/2, (r.bottom-cy)/2, cx, cy, src, 0, 0, width, height,
                                {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA})) log("AlphaBlend failed");
                SelectObject(src, old);
                DeleteDC(src);
            } else log("CreateCompatibleDC failed");
            EndPaint(hwnd, &ps);
            return 0;
        }
        return DefSubclassProc(hwnd, msg, w, l);
    }
    HRESULT STDMETHODCALLTYPE SetWindow(HWND hwnd, const RECT* bounds) noexcept override try {
        if (!IsWindow(hwnd) || !bounds) return E_INVALIDARG;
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
        if (child) RETURN_IF_WIN32_BOOL_FALSE(MoveWindow(child, rect.left, rect.top,
            rect.right-rect.left, rect.bottom-rect.top, TRUE));
        return S_OK;
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE DoPreview() noexcept override try {
        if (!parent || child) return E_UNEXPECTED;
        RETURN_IF_FAILED(ensureDocument());
        const auto side = static_cast<UINT>(std::clamp(std::max(rect.right-rect.left, rect.bottom-rect.top), 512L, 2048L));
        auto result = doc->handler->render_preview(*doc, side);
        if (!result) { log(result.error().message.c_str()); return result.error().hr; }
        image.emplace(std::move(*result));
        child = CreateWindowExW(0, L"STATIC", nullptr, WS_CHILD | WS_CLIPSIBLINGS, rect.left, rect.top,
            rect.right-rect.left, rect.bottom-rect.top, parent, nullptr, nullptr, nullptr);
        RETURN_LAST_ERROR_IF(!child);
        if (!SetWindowSubclass(child, event, 1, reinterpret_cast<DWORD_PTR>(this))) {
            DestroyWindow(child);
            child = nullptr;
            return E_FAIL;
        }
        ShowWindow(child, SW_SHOWNOACTIVATE);
        return S_OK;
    } CATCH_RETURN()
    HRESULT STDMETHODCALLTYPE Unload() noexcept override try {
        if (child) {
            RemoveWindowSubclass(child, event, 1);
            RETURN_IF_WIN32_BOOL_FALSE(DestroyWindow(child));
            child = nullptr;
        }
        image.reset();
        reset();
        return S_OK;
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
    if (id == __uuidof(PropertyStore)) return create<Factory<PropertyStore>>(iid, out);
    return CLASS_E_CLASSNOTAVAILABLE;
} CATCH_RETURN()
extern "C" HRESULT __stdcall EveCanUnloadNow() noexcept {
    return eve::shell::locks.load() == 0 ? S_OK : S_FALSE;
}
