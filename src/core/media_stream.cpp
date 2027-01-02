#include "media.h"

namespace eve::media {
namespace {
// What Media Foundation reads: an IStream of its own (its own position) over the shared original.
class Cursor final : public IStream {
    std::atomic<ULONG> refs_{1};
    std::shared_ptr<SharedStream> owner_;
    uint64_t position_{};
public:
    explicit Cursor(std::shared_ptr<SharedStream> owner, uint64_t position = 0) noexcept
        : owner_(std::move(owner)), position_(position) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid != IID_IUnknown && riid != IID_ISequentialStream && riid != IID_IStream) return E_NOINTERFACE;
        *out = static_cast<IStream*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const auto left = --refs_;
        if (!left) delete this;
        return left;
    }

    STDMETHODIMP Read(void* buffer, ULONG bytes, ULONG* got) override {
        if (!buffer && bytes) return STG_E_INVALIDPOINTER;
        ULONG count = 0;
        const HRESULT hr = owner_->read(position_, buffer, bytes, count);
        if (got) *got = count;
        position_ += count;
        if (FAILED(hr)) return hr;
        return count < bytes ? S_FALSE : S_OK;
    }
    STDMETHODIMP Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP Seek(LARGE_INTEGER offset, DWORD origin, ULARGE_INTEGER* result) override {
        LONGLONG base = 0;
        switch (origin) {
        case STREAM_SEEK_SET: break;
        case STREAM_SEEK_CUR: base = static_cast<LONGLONG>(position_); break;
        case STREAM_SEEK_END: base = static_cast<LONGLONG>(owner_->size()); break;
        default: return STG_E_INVALIDFUNCTION;
        }
        if (offset.QuadPart > (1ll << 60) || offset.QuadPart < -base) return STG_E_INVALIDFUNCTION;
        position_ = static_cast<uint64_t>(base + offset.QuadPart);
        if (result) result->QuadPart = position_;
        return S_OK;
    }
    STDMETHODIMP SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    STDMETHODIMP Commit(DWORD) override { return S_OK; }
    STDMETHODIMP Revert() override { return S_OK; }
    STDMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    STDMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    STDMETHODIMP Stat(STATSTG* stat, DWORD) override {
        if (!stat) return STG_E_INVALIDPOINTER;
        *stat = {};
        stat->type = STGTY_STREAM;
        stat->cbSize.QuadPart = owner_->size();
        stat->grfMode = STGM_READ;
        return S_OK;
    }
    STDMETHODIMP Clone(IStream** clone) override {
        if (!clone) return STG_E_INVALIDPOINTER;
        *clone = new (std::nothrow) Cursor(owner_, position_);
        return *clone ? S_OK : E_OUTOFMEMORY;
    }
};
}

Result<std::shared_ptr<SharedStream>> SharedStream::create(IStream* original) {
    if (!original) return fail("Missing stream", E_POINTER);
    std::shared_ptr<SharedStream> shared(new (std::nothrow) SharedStream);
    if (!shared) return fail("Out of memory", E_OUTOFMEMORY);
    STATSTG stat{};
    HRESULT hr = original->Stat(&stat, STATFLAG_NONAME);
    if (FAILED(hr)) return fail("Cannot determine the stream length", hr);
    shared->size_ = stat.cbSize.QuadPart;
    hr = CoCreateInstance(CLSID_StdGlobalInterfaceTable, nullptr, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(shared->table_.put()));
    if (FAILED(hr)) return fail("The global interface table is unavailable", hr);
    hr = shared->table_->RegisterInterfaceInGlobal(original, IID_IStream, &shared->cookie_);
    if (FAILED(hr)) {
        shared->cookie_ = 0;
        return fail("Cannot share the stream between threads", hr);
    }
    return shared;
}

SharedStream::~SharedStream() {
    if (cookie_ && table_) table_->RevokeInterfaceFromGlobal(cookie_);
}

wil::com_ptr<IStream> SharedStream::open() {
    wil::com_ptr<IStream> cursor;
    cursor.attach(new (std::nothrow) Cursor(shared_from_this()));
    return cursor;
}

HRESULT SharedStream::read(uint64_t offset, void* buffer, ULONG bytes, ULONG& got) noexcept {
    got = 0;
    if (cancelled_) return E_ABORT;
    if (offset >= size_ || !bytes) return S_OK;
    bytes = static_cast<ULONG>(std::min<uint64_t>(bytes, size_ - offset));
    // One lock for every share: a share made after a timed-out one reaches the same original stream, and its Seek and
    // Read must not interleave with the last read of the abandoned share.
    static std::mutex lock;
    std::scoped_lock guard(lock);
    wil::com_ptr<IStream> stream;
    HRESULT hr = table_->GetInterfaceFromGlobal(cookie_, IID_PPV_ARGS(stream.put()));
    if (FAILED(hr)) return hr;
    LARGE_INTEGER to{};
    to.QuadPart = static_cast<LONGLONG>(offset);
    hr = stream->Seek(to, STREAM_SEEK_SET, nullptr);
    if (FAILED(hr)) return hr;
    while (got < bytes) {
        if (cancelled_) return E_ABORT;
        ULONG n = 0;
        hr = stream->Read(static_cast<BYTE*>(buffer) + got, bytes - got, &n);
        if (FAILED(hr)) return hr;
        if (!n) break;
        got += n;
    }
    return S_OK;
}

bool pumpWait(HANDLE handle, DWORD milliseconds) noexcept {
    DWORD index = 0;
    const HRESULT hr = CoWaitForMultipleHandles(COWAIT_DISPATCH_CALLS, milliseconds, 1, &handle, &index);
    if (SUCCEEDED(hr)) return index == 0;
    if (hr == RPC_S_CALLPENDING) return false;
    return WaitForSingleObject(handle, milliseconds) == WAIT_OBJECT_0;   // no COM on this thread
}

void pinModule() noexcept {
    HMODULE self{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&pinModule), &self);
}
}
