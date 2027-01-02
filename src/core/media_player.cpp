#include "media.h"
#include <d3d11.h>
#include <d3d11_4.h>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <mferror.h>
#include <cmath>
#include <thread>

// The Preview pane's player: one Media Foundation media engine (the engine behind the HTML5 video element of Edge) fed
// from the shared stream. Video is pulled in "frame server" mode, so the picture is drawn by the Preview pane itself;
// audio goes straight to the default output device.
namespace eve::media {
namespace {
// The engine's events arrive on its own threads; the player can be destroyed while one is in flight, so the callback
// holds the player's state only until `detach`.
class Callback final : public IMFMediaEngineNotify {
    std::atomic<ULONG> refs_{1};
    std::mutex lock_;
    Player::Impl* target_;
public:
    explicit Callback(Player::Impl* target) noexcept : target_(target) {}
    void detach() noexcept {
        std::scoped_lock guard(lock_);
        target_ = nullptr;
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid != IID_IUnknown && riid != __uuidof(IMFMediaEngineNotify)) return E_NOINTERFACE;
        *out = static_cast<IMFMediaEngineNotify*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const auto left = --refs_;
        if (!left) delete this;
        return left;
    }
    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR first, DWORD second) override;
};

HRESULT createDevice(wil::com_ptr<ID3D11Device>& device, wil::com_ptr<ID3D11DeviceContext>& context) noexcept {
    constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    constexpr D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                         D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = E_FAIL;
    for (const auto type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        device.reset();
        context.reset();
        hr = D3D11CreateDevice(nullptr, type, nullptr, flags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, device.put(),
                               nullptr, context.put());
        if (SUCCEEDED(hr)) return S_OK;
    }
    return hr;
}

RECT letterbox(DWORD nativeWidth, DWORD nativeHeight, UINT width, UINT height) noexcept {
    if (!nativeWidth || !nativeHeight) return {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    const double factor = std::min(static_cast<double>(width) / nativeWidth, static_cast<double>(height) / nativeHeight);
    const LONG w = std::max<LONG>(1, std::lround(nativeWidth * factor));
    const LONG h = std::max<LONG>(1, std::lround(nativeHeight * factor));
    const LONG x = (static_cast<LONG>(width) - w) / 2, y = (static_cast<LONG>(height) - h) / 2;
    return {x, y, x + w, y + h};
}
}

struct Player::Impl {
    Player& owner;
    std::shared_ptr<SharedStream> stream;
    std::function<void()> notify;
    bool video{};
    bool started{};
    wil::com_ptr<Callback> callback;
    wil::com_ptr<IMFMediaEngineEx> engine;
    wil::com_ptr<IMFDXGIDeviceManager> manager;
    wil::com_ptr<ID3D11Device> device;
    wil::com_ptr<ID3D11DeviceContext> context;
    wil::com_ptr<ID3D11Texture2D> target, staging;
    UINT targetWidth{}, targetHeight{};
    std::atomic<double> lastDuration{};

    explicit Impl(Player& player) noexcept : owner(player) {}

    void refreshDuration() noexcept {
        if (!engine) return;
        const double length = engine->GetDuration();
        if (std::isfinite(length) && length > 0) lastDuration = length;
    }
    void handle(DWORD event, DWORD_PTR first, DWORD second) noexcept {
        switch (event) {
        case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
        case MF_MEDIA_ENGINE_EVENT_DURATIONCHANGE:
            refreshDuration();
            break;
        case MF_MEDIA_ENGINE_EVENT_PLAYING:
            if (owner.mode_ != PlayerMode::failed) owner.mode_ = PlayerMode::playing;
            break;
        case MF_MEDIA_ENGINE_EVENT_PAUSE:
            if (owner.mode_ == PlayerMode::playing || owner.mode_ == PlayerMode::loading) owner.mode_ = PlayerMode::paused;
            break;
        case MF_MEDIA_ENGINE_EVENT_SEEKED:
            if (owner.mode_ == PlayerMode::ended) owner.mode_ = PlayerMode::paused;
            break;
        case MF_MEDIA_ENGINE_EVENT_ENDED:
            if (owner.mode_ != PlayerMode::failed) owner.mode_ = PlayerMode::ended;
            break;
        case MF_MEDIA_ENGINE_EVENT_ERROR:
            owner.failure_ = FAILED(static_cast<HRESULT>(second)) ? static_cast<HRESULT>(second)
                                                                  : (first ? E_FAIL : MF_E_INVALIDMEDIATYPE);
            owner.mode_ = PlayerMode::failed;
            break;
        default:
            return;
        }
        if (notify) notify();
    }
    [[nodiscard]] bool ensureTarget(UINT width, UINT height) noexcept {
        if (target && staging && targetWidth == width && targetHeight == height) return true;
        target.reset();
        staging.reset();
        D3D11_TEXTURE2D_DESC description{};
        description.Width = width;
        description.Height = height;
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&description, nullptr, target.put()))) return false;
        description.Usage = D3D11_USAGE_STAGING;
        description.BindFlags = 0;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&description, nullptr, staging.put()))) {
            target.reset();
            return false;
        }
        targetWidth = width;
        targetHeight = height;
        return true;
    }
    void shutdown() noexcept {
        if (callback) callback->detach();
        if (engine) engine->Shutdown();
        engine.reset();
        callback.reset();
        target.reset();
        staging.reset();
        context.reset();
        manager.reset();
        device.reset();
        stream.reset();
        if (started) MFShutdown();
        started = false;
    }
};

STDMETHODIMP Callback::EventNotify(DWORD event, DWORD_PTR first, DWORD second) {
    std::scoped_lock guard(lock_);
    if (target_) target_->handle(event, first, second);
    return S_OK;
}

Result<std::unique_ptr<Player>> Player::open(std::shared_ptr<SharedStream> stream, std::wstring_view name,
                                             Options options) try {
    if (!stream || !available()) return fail("Media Foundation is not available on this edition of Windows", E_NOTIMPL);
    std::unique_ptr<Player> player(new Player);
    auto impl = std::make_unique<Impl>(*player);
    const auto cleanup = wil::scope_exit([&] { if (impl) impl->shutdown(); });   // a failure below releases everything
    impl->stream = std::move(stream);
    impl->notify = std::move(options.notify);
    impl->video = options.video;
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(hr)) return fail("Cannot start Media Foundation", hr);
    impl->started = true;

    if (impl->video) {
        UINT token = 0;
        if (SUCCEEDED(createDevice(impl->device, impl->context)) &&
            SUCCEEDED(MFCreateDXGIDeviceManager(&token, impl->manager.put())) &&
            SUCCEEDED(impl->manager->ResetDevice(impl->device.get(), token))) {
            if (auto guard = impl->device.try_query<ID3D11Multithread>()) guard->SetMultithreadProtected(TRUE);
        } else {
            impl->video = false;   // no usable graphics device: the sound still plays
            impl->manager.reset();
            impl->context.reset();
            impl->device.reset();
        }
    }

    wil::com_ptr<IMFMediaEngineClassFactory> factory;
    hr = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put()));
    if (FAILED(hr)) return fail("The Windows media engine is not installed", hr);
    wil::com_ptr<IMFAttributes> attributes;
    hr = MFCreateAttributes(attributes.put(), 4);
    if (FAILED(hr)) return fail("Out of memory", hr);
    impl->callback.attach(new (std::nothrow) Callback(impl.get()));
    if (!impl->callback) return fail("Out of memory", E_OUTOFMEMORY);
    attributes->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, impl->callback.get());
    DWORD flags = 0;
    if (impl->video) {
        attributes->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, impl->manager.get());
        attributes->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
    } else {
        flags |= MF_MEDIA_ENGINE_AUDIOONLY;
    }
    wil::com_ptr<IMFMediaEngine> created;
    hr = factory->CreateInstance(flags, attributes.get(), created.put());
    if (FAILED(hr)) return fail("Cannot create the media engine", hr);
    impl->engine = created.query<IMFMediaEngineEx>();

    const auto cursor = impl->stream->open();
    wil::com_ptr<IMFByteStream> bytes;
    if (!cursor || FAILED(hr = MFCreateMFByteStreamOnStream(cursor.get(), bytes.put())))
        return fail("Cannot read the file", FAILED(hr) ? hr : E_OUTOFMEMORY);
    const std::wstring label(name);
    if (auto marks = bytes.try_query<IMFAttributes>()) marks->SetString(MF_BYTESTREAM_ORIGIN_NAME, label.c_str());
    const wil::unique_bstr url(SysAllocStringLen(label.c_str(), static_cast<UINT>(label.size())));
    hr = impl->engine->SetSourceFromByteStream(bytes.get(), url.get());
    if (FAILED(hr)) return fail("Windows cannot open this file", hr);
    impl->engine->Play();
    player->impl_ = std::move(impl);
    return player;
} catch (const wil::ResultException& e) {
    return fail("Cannot start the player", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory", E_OUTOFMEMORY);
} catch (...) {
    return fail("Cannot start the player", E_FAIL);
}

Player::~Player() {
    if (!impl_) return;
    impl_->callback->detach();
    impl_->stream->cancel();   // a read the engine is blocked in fails, so shutting down cannot wait for the file
    struct Gone {
        std::unique_ptr<Impl> impl;
        wil::unique_event done{wil::EventOptions::ManualReset};
    };
    auto gone = std::make_shared<Gone>();
    gone->impl = std::move(impl_);
    // The engine's threads may be waiting for a read that only this thread's apartment can answer, so the shutdown runs
    // elsewhere while this thread keeps serving COM calls.
    std::thread worker([gone] {
        const auto coInit = wil::CoInitializeEx(COINIT_MULTITHREADED);
        gone->impl->shutdown();
        gone->impl.reset();
        gone->done.SetEvent();
    });
    if (pumpWait(gone->done.get(), 3000)) worker.join();
    else {
        pinModule();
        worker.detach();
    }
}

void Player::play() noexcept {
    auto& m = *impl_;
    if (mode_ == PlayerMode::failed || !m.engine) return;
    if (mode_ == PlayerMode::ended) m.engine->SetCurrentTime(0);
    if (mode_ == PlayerMode::paused || mode_ == PlayerMode::ended) mode_ = PlayerMode::playing;
    m.engine->Play();
}
void Player::pause() noexcept {
    if (impl_->engine && mode_ != PlayerMode::failed) impl_->engine->Pause();
}
void Player::seek(double seconds) noexcept {
    auto& m = *impl_;
    if (!m.engine || mode_ == PlayerMode::failed) return;
    const double length = duration();
    if (length > 0) seconds = std::min(seconds, length);
    m.engine->SetCurrentTime(std::max(0.0, seconds));
}
void Player::setVolume(double volume) noexcept {
    if (impl_->engine) impl_->engine->SetVolume(std::clamp(volume, 0.0, 1.0));
}
void Player::setMuted(bool muted) noexcept {
    if (impl_->engine) impl_->engine->SetMuted(muted ? TRUE : FALSE);
}
double Player::position() const noexcept {
    if (!impl_->engine) return 0;
    const double now = impl_->engine->GetCurrentTime();
    return std::isfinite(now) && now > 0 ? now : 0;
}
double Player::duration() const noexcept {
    if (!impl_->engine) return 0;
    const double length = impl_->engine->GetDuration();
    if (std::isfinite(length) && length > 0) return length;
    return impl_->lastDuration;
}

bool Player::frame(Bitmap& out) noexcept try {
    auto& m = *impl_;
    if (!m.video || !m.engine || !out.bits || !out.width || !out.height) return false;
    LONGLONG stamp{};
    if (m.engine->OnVideoStreamTick(&stamp) != S_OK) return false;
    if (!m.ensureTarget(out.width, out.height)) return false;
    DWORD nativeWidth{}, nativeHeight{};
    m.engine->GetNativeVideoSize(&nativeWidth, &nativeHeight);
    const RECT to = letterbox(nativeWidth, nativeHeight, out.width, out.height);
    const MFARGB black{0, 0, 0, 0xFF};
    if (FAILED(m.engine->TransferVideoFrame(m.target.get(), nullptr, &to, &black))) return false;
    m.context->CopyResource(m.staging.get(), m.target.get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m.context->Map(m.staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    const size_t row = static_cast<size_t>(out.width) * 4;
    for (UINT y = 0; y < out.height; ++y)
        std::memcpy(out.bits + y * row, static_cast<const BYTE*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch, row);
    m.context->Unmap(m.staging.get(), 0);
    return true;
} catch (...) {
    return false;
}
}
