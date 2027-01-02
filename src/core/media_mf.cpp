#include "media.h"
#include "graphics.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <thread>

// The poster and the "can Windows play this" answer come from Media Foundation's source reader, on a helper thread of
// its own: a hostile or slow file can then only cost the time budget, never the preview window.
namespace eve::media {
namespace {
std::atomic<bool> pretendMissing{};
}
bool available() noexcept {
    static const bool present = [] {
        for (const auto* name : {L"mfplat.dll", L"mfreadwrite.dll", L"mf.dll", L"mfmediaengine.dll"}) {
            const HMODULE module = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!module) return false;
            FreeLibrary(module);
        }
        return true;
    }();
    return present && !pretendMissing;
}
void pretendUnavailable(bool missing) noexcept { pretendMissing = missing; }

namespace {
constexpr UINT kPosterSide = 1280;

struct Startup {
    HRESULT hr;
    explicit Startup(DWORD flags) noexcept : hr(MFStartup(MF_VERSION, flags)) {}
    ~Startup() { if (SUCCEEDED(hr)) MFShutdown(); }
};

struct Job {
    std::shared_ptr<SharedStream> stream;
    std::wstring name;
    bool poster{};
    double at{};
    Probe result;
    wil::unique_event finished{wil::EventOptions::ManualReset};
};

// BGRX rows, top row first, whatever the orientation the decoder used.
bool copyFrame(IMFSample& sample, IMFMediaType& type, UINT width, UINT height, std::vector<BYTE>& out) {
    wil::com_ptr<IMFMediaBuffer> buffer;
    if (FAILED(sample.ConvertToContiguousBuffer(buffer.put()))) return false;
    out.assign(static_cast<size_t>(width) * height * 4, 0);
    const size_t row = static_cast<size_t>(width) * 4;
    if (auto flat = buffer.try_query<IMF2DBuffer>()) {
        BYTE* scan0{};
        LONG pitch{};
        if (FAILED(flat->Lock2D(&scan0, &pitch))) return false;
        for (UINT y = 0; y < height; ++y) std::memcpy(out.data() + y * row, scan0 + static_cast<LONGLONG>(y) * pitch, row);
        flat->Unlock2D();
        return true;
    }
    BYTE* data{};
    DWORD maximum{}, length{};
    if (FAILED(buffer->Lock(&data, &maximum, &length))) return false;
    LONG stride = static_cast<LONG>(MFGetAttributeUINT32(&type, MF_MT_DEFAULT_STRIDE, 0));
    if (!stride) stride = -static_cast<LONG>(row);   // RGB32 is bottom-up unless the type says otherwise
    const size_t absolute = static_cast<size_t>(stride < 0 ? -static_cast<LONGLONG>(stride) : stride);
    bool ok = absolute >= row && length >= absolute * (height - 1) + row;
    for (UINT y = 0; ok && y < height; ++y) {
        const size_t from = stride < 0 ? (height - 1 - y) * absolute : y * absolute;
        std::memcpy(out.data() + y * row, data + from, row);
    }
    buffer->Unlock();
    return ok;
}

void readPoster(IMFSourceReader& reader, Job& job, double duration) {
    const DWORD video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    // decodes() has already asked the reader for RGB32. Asking again makes the WMV and VP9 decoders fail, so the current
    // type is only read back.
    wil::com_ptr<IMFMediaType> type;
    if (FAILED(reader.GetCurrentMediaType(video, type.put()))) return;
    UINT32 width{}, height{};
    if (FAILED(MFGetAttributeSize(type.get(), MF_MT_FRAME_SIZE, &width, &height)) || !validImage(width, height)) return;
    job.result.width = width;
    job.result.height = height;
    if (!job.poster) return;
    if (duration > 4 && job.at > 0) {
        PROPVARIANT position{};
        position.vt = VT_I8;
        position.hVal.QuadPart = static_cast<LONGLONG>(duration * job.at * 1e7);
        (void)reader.SetCurrentPosition(GUID_NULL, position);
    }
    std::vector<BYTE> pixels;
    for (int attempt = 0; attempt < 48 && !job.stream->cancelled(); ++attempt) {
        DWORD index{}, flags{};
        LONGLONG stamp{};
        wil::com_ptr<IMFSample> sample;
        if (FAILED(reader.ReadSample(video, 0, &index, &flags, &stamp, sample.put()))) return;
        if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) return;
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            type.reset();
            if (FAILED(reader.GetCurrentMediaType(video, type.put())) ||
                FAILED(MFGetAttributeSize(type.get(), MF_MT_FRAME_SIZE, &width, &height)) || !validImage(width, height))
                return;
        }
        if (!sample || !copyFrame(*sample, *type, width, height, pixels)) continue;
        wil::com_ptr<IWICBitmap> source;
        if (FAILED(imaging()->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGR, width * 4,
                                                     static_cast<UINT>(pixels.size()), pixels.data(), source.put())))
            return;
        job.result.poster = scale(source.get(), kPosterSide);
        job.result.width = width;
        job.result.height = height;
        job.result.hasPoster = true;
        return;
    }
}

// A decoder exists for the first stream of this kind (true), or there is no such stream (nullopt-like via `present`).
bool decodes(IMFSourceReader& reader, DWORD stream, const GUID& major, const GUID& subtype, bool& present) {
    wil::com_ptr<IMFMediaType> wanted;
    if (FAILED(MFCreateMediaType(wanted.put()))) return false;
    wanted->SetGUID(MF_MT_MAJOR_TYPE, major);
    wanted->SetGUID(MF_MT_SUBTYPE, subtype);
    const HRESULT hr = reader.SetCurrentMediaType(stream, nullptr, wanted.get());
    present = hr != MF_E_INVALIDSTREAMNUMBER;
    return SUCCEEDED(hr);
}

void work(const std::shared_ptr<Job>& job) noexcept try {
    const auto coInit = wil::CoInitializeEx(COINIT_MULTITHREADED);
    const Startup startup(MFSTARTUP_LITE);
    if (FAILED(startup.hr)) return;
    const auto cursor = job->stream->open();
    wil::com_ptr<IMFByteStream> bytes;
    if (!cursor || FAILED(MFCreateMFByteStreamOnStream(cursor.get(), bytes.put()))) return;
    if (auto attributes = bytes.try_query<IMFAttributes>())
        attributes->SetString(MF_BYTESTREAM_ORIGIN_NAME, job->name.c_str());
    wil::com_ptr<IMFAttributes> config;
    if (FAILED(MFCreateAttributes(config.put(), 1))) return;
    config->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    wil::com_ptr<IMFSourceReader> reader;
    if (FAILED(MFCreateSourceReaderFromByteStream(bytes.get(), config.get(), reader.put()))) return;
    PROPVARIANT value;
    PropVariantInit(&value);
    if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION,
                                                   &value)) && value.vt == VT_UI8)
        job->result.duration = static_cast<double>(value.uhVal.QuadPart) / 1e7;
    PropVariantClear(&value);
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), TRUE);
    bool hasVideo = false, hasAudio = false;
    const bool videoOk = decodes(*reader, static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), MFMediaType_Video,
                                 MFVideoFormat_RGB32, hasVideo);
    const bool audioOk = decodes(*reader, static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), MFMediaType_Audio,
                                 MFAudioFormat_PCM, hasAudio);
    job->result.opened = (hasVideo && videoOk) || (hasAudio && audioOk);
    if (hasVideo && videoOk) {
        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);
        readPoster(*reader, *job, job->result.duration);
    }
} catch (...) {
}
}

Probe probe(const std::shared_ptr<SharedStream>& stream, std::wstring_view name, bool wantPoster, double at,
            double seconds) {
    if (!stream || !available()) return {};
    auto job = std::make_shared<Job>();
    job->stream = stream;
    job->name = name;
    job->poster = wantPoster;
    job->at = std::clamp(at, 0.0, 0.9);
    std::thread worker([job] {
        work(job);
        job->finished.SetEvent();
    });
    const DWORD budget = static_cast<DWORD>(std::clamp(seconds, 0.2, 60.0) * 1000);
    bool done = pumpWait(job->finished.get(), budget);
    if (done) {
        worker.join();
        return std::move(job->result);
    }
    stream->cancel();   // reads fail at once, so the helper winds down by itself
    if (pumpWait(job->finished.get(), 1000)) worker.join();
    else {
        pinModule();
        worker.detach();
    }
    Probe late;
    late.timedOut = true;
    return late;
}
}
