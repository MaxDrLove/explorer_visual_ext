#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <filesystem>
#include <fstream>
#include <thread>
// The Media Foundation headers come first: the fixtures header removes the `near` macro that they still use.
#include "t_media_fixtures.h"
#include "media.h"

// What needs a real Windows media stack: the stream shared between apartments, Media Foundation's probe, and the player.
// The shared-stream tests need nothing but COM. The others are skipped (and say so) when Media Foundation is missing, and
// accept a clean failure where the machine has no sound device; what they never accept is a hang or a crash.
namespace {
using namespace tests;
using namespace tests::fixture;

bool near(double actual, double expected, double tolerance) { return std::abs(actual - expected) <= tolerance; }

// Polls `done` until it is true or the time is up.
template<class Done> bool waitFor(Done&& done, int milliseconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (std::chrono::steady_clock::now() < end) {
        if (done()) return true;
        Sleep(10);
    }
    return done();
}

wil::com_ptr<IStream> memoryStream(const Buffer& data) {
    wil::com_ptr<IStream> stream;
    THROW_IF_FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    ULONG written = 0;
    THROW_IF_FAILED(stream->Write(data.data(), static_cast<ULONG>(data.size()), &written));
    const LARGE_INTEGER start{};
    THROW_IF_FAILED(stream->Seek(start, STREAM_SEEK_SET, nullptr));
    return stream;
}

// A stream that belongs to the apartment of the thread that made it: unlike the system's memory stream it cannot be used
// from anywhere else, and it counts the calls that arrive on the wrong thread.
class ApartmentStream final : public IStream {
    std::atomic<ULONG> refs_{1};
    const Buffer& data_;
    std::atomic<int>& wrong_;
    const DWORD owner_ = GetCurrentThreadId();
    uint64_t position_{};
    void check() const noexcept { if (GetCurrentThreadId() != owner_) ++wrong_; }
public:
    ApartmentStream(const Buffer& data, std::atomic<int>& wrong) noexcept : data_(data), wrong_(wrong) {}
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
        check();
        const auto count = static_cast<ULONG>(std::min<uint64_t>(bytes, position_ < data_.size() ? data_.size() - position_ : 0));
        if (count) std::memcpy(buffer, data_.data() + position_, count);
        position_ += count;
        if (got) *got = count;
        return S_OK;
    }
    STDMETHODIMP Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP Seek(LARGE_INTEGER offset, DWORD origin, ULARGE_INTEGER* result) override {
        check();
        const LONGLONG base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? static_cast<LONGLONG>(position_)
                                                                                         : static_cast<LONGLONG>(data_.size());
        if (base + offset.QuadPart < 0) return STG_E_INVALIDFUNCTION;
        position_ = static_cast<uint64_t>(base + offset.QuadPart);
        if (result) result->QuadPart = position_;
        return S_OK;
    }
    STDMETHODIMP SetSize(ULARGE_INTEGER) override { return E_NOTIMPL; }
    STDMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    STDMETHODIMP Commit(DWORD) override { return S_OK; }
    STDMETHODIMP Revert() override { return S_OK; }
    STDMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Stat(STATSTG* stat, DWORD) override {
        check();
        *stat = {};
        stat->type = STGTY_STREAM;
        stat->cbSize.QuadPart = data_.size();
        return S_OK;
    }
    STDMETHODIMP Clone(IStream**) override { return E_NOTIMPL; }
};

Buffer noise(size_t size, unsigned seed) {
    std::mt19937 rng(seed);
    Buffer out(size);
    for (auto& b : out) b = static_cast<std::byte>(rng());
    return out;
}

// ---- the shared stream -------------------------------------------------------------------------------------------------
EVE_TEST(media_stream_is_read_through_its_own_apartment) {
    const auto data = noise(1 << 20, 5);
    struct Home {
        std::shared_ptr<media::SharedStream> stream;
        wil::unique_event ready{wil::EventOptions::ManualReset}, stop{wil::EventOptions::ManualReset};
        std::atomic<int> wrong{};
        HRESULT failure = S_OK;
    } home;
    std::thread apartment([&] {
        const auto sta = wil::CoInitializeEx(COINIT_APARTMENTTHREADED);
        wil::com_ptr<IStream> original;
        original.attach(new ApartmentStream(data, home.wrong));
        if (auto created = media::SharedStream::create(original.get())) home.stream = *created;
        else home.failure = created.error().hr;
        home.ready.SetEvent();
        // The owner of the original answers the other threads' calls while it waits, exactly as the Preview pane does.
        while (!media::pumpWait(home.stop.get(), 1000)) {}
        home.stream.reset();
    });
    const auto finish = wil::scope_exit([&] {
        home.stop.SetEvent();
        apartment.join();
    });
    CHECK(home.ready.wait(10000));
    CHECK(SUCCEEDED(home.failure));
    {
        const auto stream = home.stream;
        CHECK(stream);
        CHECK_EQ(stream->size(), uint64_t{1} << 20);
        Buffer chunk(5000);
        ULONG got = 0;
        CHECK(SUCCEEDED(stream->read(12345, chunk.data(), 5000, got)));
        CHECK_EQ(got, 5000ul);
        CHECK(std::memcmp(chunk.data(), data.data() + 12345, 5000) == 0);
        // Short at the end of the file, and nothing beyond it.
        CHECK(SUCCEEDED(stream->read(data.size() - 100, chunk.data(), 5000, got)));
        CHECK_EQ(got, 100ul);
        CHECK(std::memcmp(chunk.data(), data.data() + data.size() - 100, 100) == 0);
        CHECK(SUCCEEDED(stream->read(data.size(), chunk.data(), 10, got)));
        CHECK_EQ(got, 0ul);
        // Several threads at once, each with its own positions.
        std::atomic<int> bad{};
        std::vector<std::thread> readers;
        for (unsigned t = 0; t < 4; ++t)
            readers.emplace_back([&, t] {
                const auto mta = wil::CoInitializeEx(COINIT_MULTITHREADED);
                std::mt19937 rng(t);
                Buffer piece(4096);
                for (int i = 0; i < 40; ++i) {
                    const uint64_t at = rng() % (data.size() - piece.size());
                    ULONG n = 0;
                    if (FAILED(stream->read(at, piece.data(), static_cast<ULONG>(piece.size()), n)) || n != piece.size() ||
                        std::memcmp(piece.data(), data.data() + at, piece.size()) != 0)
                        ++bad;
                }
            });
        for (auto& r : readers) r.join();
        CHECK_EQ(bad.load(), 0);
        // A cancelled stream fails every read at once, so that threads blocked inside Media Foundation can finish.
        stream->cancel();
        CHECK(stream->cancelled());
        CHECK_EQ(stream->read(0, chunk.data(), 10, got), E_ABORT);
    }
    CHECK_EQ(home.wrong.load(), 0);   // every call reached the original on the thread that owns it
}

EVE_TEST(media_stream_cursor_behaves_like_a_file) {
    const auto data = noise(10000, 9);
    const auto original = memoryStream(data);
    auto shared = take(media::SharedStream::create(original.get()));
    const auto cursor = shared->open();
    CHECK(cursor);
    BYTE bytes[64]{};
    ULONG got = 0;
    CHECK_EQ(cursor->Read(bytes, 10, &got), S_OK);
    CHECK_EQ(got, 10ul);
    CHECK(std::memcmp(bytes, data.data(), 10) == 0);
    ULARGE_INTEGER position{};
    LARGE_INTEGER to{};
    to.QuadPart = -5;
    CHECK_EQ(cursor->Seek(to, STREAM_SEEK_END, &position), S_OK);
    CHECK_EQ(position.QuadPart, uint64_t{9995});
    CHECK_EQ(cursor->Read(bytes, 10, &got), S_FALSE);   // only five bytes were left
    CHECK_EQ(got, 5ul);
    CHECK(std::memcmp(bytes, data.data() + 9995, 5) == 0);
    CHECK_EQ(cursor->Read(bytes, 10, &got), S_FALSE);
    CHECK_EQ(got, 0ul);
    to.QuadPart = -1;
    CHECK(FAILED(cursor->Seek(to, STREAM_SEEK_SET, nullptr)));   // before the start
    // A clone has a position of its own.
    to.QuadPart = 100;
    CHECK_EQ(cursor->Seek(to, STREAM_SEEK_SET, nullptr), S_OK);
    wil::com_ptr<IStream> twin;
    CHECK_EQ(cursor->Clone(twin.put()), S_OK);
    to.QuadPart = 200;
    CHECK_EQ(twin->Seek(to, STREAM_SEEK_SET, nullptr), S_OK);
    CHECK_EQ(cursor->Read(bytes, 4, &got), S_OK);
    CHECK(std::memcmp(bytes, data.data() + 100, 4) == 0);
    CHECK_EQ(twin->Read(bytes, 4, &got), S_OK);
    CHECK(std::memcmp(bytes, data.data() + 200, 4) == 0);
    STATSTG stat{};
    CHECK_EQ(cursor->Stat(&stat, STATFLAG_NONAME), S_OK);
    CHECK_EQ(stat.cbSize.QuadPart, uint64_t{10000});
    CHECK_EQ(cursor->Write(bytes, 1, &got), STG_E_ACCESSDENIED);   // read-only
}

// ---- Windows' media stack ----------------------------------------------------------------------------------------------
bool skipped(bool present, const char* what) {
    if (!present) std::cout << "  (" << what << ": skipped)" << std::endl;
    return !present;
}

EVE_TEST(media_windows_opens_and_plays_a_wav) {
    if (skipped(media::available(), "Media Foundation is not installed")) return;
    const auto file = wavFile({.rate = 22050, .channels = 1, .seconds = 3.0, .amplitude = 0.01});
    const auto original = memoryStream(file);
    auto share = take(media::SharedStream::create(original.get()));

    const auto found = media::probe(share, L"tone.wav", false, 0.1, 10);
    CHECK(found.opened);
    CHECK(!found.timedOut);
    CHECK(near(found.duration, 3.0, 0.05));
    CHECK(!found.hasPoster);

    std::atomic<int> events{};
    auto player = take(media::Player::open(share, L"tone.wav", {.video = false, .notify = [&] { ++events; }}));
    player->setMuted(true);
    CHECK(waitFor([&] { return player->mode() != PlayerMode::loading; }, 10000));
    if (player->mode() == PlayerMode::failed) {   // a machine without a sound device
        std::cout << "  (no sound output: 0x" << std::hex << static_cast<unsigned>(player->failure()) << std::dec << ")" << std::endl;
        return;
    }
    CHECK(player->mode() == PlayerMode::playing);
    CHECK(waitFor([&] { return player->position() > 0.25; }, 6000));
    CHECK(near(player->duration(), 3.0, 0.05));
    CHECK(events > 0);

    player->pause();
    CHECK(waitFor([&] { return player->mode() == PlayerMode::paused; }, 3000));
    const double held = player->position();
    Sleep(300);
    CHECK(near(player->position(), held, 0.05));   // a paused player stands still

    player->seek(2.0);
    CHECK(waitFor([&] { return near(player->position(), 2.0, 0.3); }, 3000));
    player->play();
    CHECK(waitFor([&] { return player->mode() == PlayerMode::ended; }, 6000));
    player->play();   // from the end: starts over
    CHECK(waitFor([&] { return player->mode() == PlayerMode::playing && player->position() < 1.5; }, 4000));
    player->setVolume(0.3);
    player->setMuted(false);
    player->setMuted(true);

    const auto start = std::chrono::steady_clock::now();
    player.reset();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(6));
}

// Two halves, red above blue, encoded as H.264 in an MP4 by Windows itself: a real file from a real muxer. The MP4 sink
// refuses a byte stream made over a memory stream (E_INVALIDARG), so the clip goes through a temporary file.
std::optional<Buffer> encodeClip(UINT width, UINT height, UINT frames, UINT fps) try {
    if (!media::available() || FAILED(MFStartup(MF_VERSION, MFSTARTUP_FULL))) return std::nullopt;
    const auto shutdown = wil::scope_exit([] { MFShutdown(); });
    std::error_code ignored;
    const auto file = std::filesystem::temp_directory_path(ignored) / std::format(L"eve-clip-{}-{}.mp4", GetCurrentProcessId(), GetTickCount64());
    const auto removeFile = wil::scope_exit([&] { std::filesystem::remove(file, ignored); });
    wil::com_ptr<IMFAttributes> attributes;
    THROW_IF_FAILED(MFCreateAttributes(attributes.put(), 1));
    THROW_IF_FAILED(attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4));
    wil::com_ptr<IMFSinkWriter> writer;
    THROW_IF_FAILED(MFCreateSinkWriterFromURL(file.c_str(), nullptr, attributes.get(), writer.put()));

    const auto describe = [&](const GUID& subtype) {
        wil::com_ptr<IMFMediaType> type;
        THROW_IF_FAILED(MFCreateMediaType(type.put()));
        THROW_IF_FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
        THROW_IF_FAILED(type->SetGUID(MF_MT_SUBTYPE, subtype));
        THROW_IF_FAILED(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
        THROW_IF_FAILED(MFSetAttributeSize(type.get(), MF_MT_FRAME_SIZE, width, height));
        THROW_IF_FAILED(MFSetAttributeRatio(type.get(), MF_MT_FRAME_RATE, fps, 1));
        THROW_IF_FAILED(MFSetAttributeRatio(type.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
        return type;
    };
    auto output = describe(MFVideoFormat_H264);
    THROW_IF_FAILED(output->SetUINT32(MF_MT_AVG_BITRATE, 800'000));
    DWORD stream = 0;
    THROW_IF_FAILED(writer->AddStream(output.get(), &stream));
    auto input = describe(MFVideoFormat_NV12);   // what the encoder takes as it is: no converter in between
    THROW_IF_FAILED(writer->SetInputMediaType(stream, input.get(), nullptr));
    THROW_IF_FAILED(writer->BeginWriting());
    const LONGLONG step = 10'000'000LL / fps;
    const DWORD size = width * height * 3 / 2;
    for (UINT i = 0; i < frames; ++i) {
        wil::com_ptr<IMFMediaBuffer> buffer;
        THROW_IF_FAILED(MFCreateMemoryBuffer(size, buffer.put()));
        BYTE* pixels{};
        THROW_IF_FAILED(buffer->Lock(&pixels, nullptr, nullptr));
        // BT.601: red is (82, 90, 240) and blue (41, 240, 110) as Y, U and V.
        for (UINT y = 0; y < height; ++y) std::memset(pixels + size_t(y) * width, y < height / 2 ? 82 : 41, width);
        BYTE* chroma = pixels + size_t(width) * height;
        for (UINT y = 0; y < height / 2; ++y)
            for (UINT x = 0; x < width; x += 2) {
                const bool top = y < height / 4;
                chroma[size_t(y) * width + x] = top ? 90 : 240;        // U
                chroma[size_t(y) * width + x + 1] = top ? 240 : 110;   // V
            }
        THROW_IF_FAILED(buffer->Unlock());
        THROW_IF_FAILED(buffer->SetCurrentLength(size));
        wil::com_ptr<IMFSample> sample;
        THROW_IF_FAILED(MFCreateSample(sample.put()));
        THROW_IF_FAILED(sample->AddBuffer(buffer.get()));
        THROW_IF_FAILED(sample->SetSampleTime(step * i));
        THROW_IF_FAILED(sample->SetSampleDuration(step));
        THROW_IF_FAILED(writer->WriteSample(stream, sample.get()));
    }
    THROW_IF_FAILED(writer->Finalize());
    writer.reset();   // the file is closed with the writer
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    const std::vector<char> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Buffer out(raw.size());
    std::memcpy(out.data(), raw.data(), raw.size());
    return out;
} catch (const wil::ResultException& e) {
    std::cout << "  (no H.264 encoder: 0x" << std::hex << static_cast<unsigned>(e.GetErrorCode()) << std::dec << " at line "
              << e.GetFailureInfo().uLineNumber << ")" << std::endl;
    return std::nullopt;
}

bool reddish(const std::array<BYTE, 4>& bgra) { return bgra[2] > 170 && bgra[1] < 100 && bgra[0] < 100; }
bool bluish(const std::array<BYTE, 4>& bgra) { return bgra[0] > 170 && bgra[1] < 100 && bgra[2] < 100; }

EVE_TEST(media_windows_decodes_and_plays_a_video) {
    if (skipped(media::available(), "Media Foundation is not installed")) return;
    const auto clip = encodeClip(160, 128, 45, 15);
    if (skipped(clip.has_value(), "this machine cannot encode H.264")) return;

    // The container parser against a file a real muxer wrote.
    const auto facts = take(media::readFacts(*take(IByteStream::fromMemory(*clip)), ".mp4"));
    CHECK(facts.video);
    CHECK_EQ(facts.width, 160u);
    CHECK_EQ(facts.height, 128u);
    CHECK_EQ(facts.videoCodec, "H.264");
    CHECK(near(facts.duration, 3.0, 0.2));
    CHECK(near(facts.frameRate, 15.0, 1.0));

    // Windows opens it and gives a picture, the right way up.
    const auto original = memoryStream(*clip);
    auto share = take(media::SharedStream::create(original.get()));
    const auto found = media::probe(share, L"clip.mp4", true, 0.1, 20);
    CHECK(found.opened);
    CHECK(found.hasPoster);
    CHECK_EQ(found.width, 160u);
    CHECK_EQ(found.height, 128u);
    CHECK(reddish(pixel(found.poster, found.poster.width / 2, found.poster.height / 5)));
    CHECK(bluish(pixel(found.poster, found.poster.width / 2, found.poster.height * 4 / 5)));

    // The handler: a thumbnail made of that picture, and a page with a picture area and working controls.
    auto doc = openEnglish(".mp4", *clip);
    const auto thumbnail = take(doc.handler->render_thumbnail(doc, 256));
    validate(thumbnail, 256);
    CHECK(reddish(pixel(thumbnail, thumbnail.width / 2, thumbnail.height / 6)));
    CHECK(bluish(pixel(thumbnail, thumbnail.width / 2, thumbnail.height * 5 / 6)));
    doc.view = {.width = 640, .height = 480, .dpi = 96};
    const auto page = take(doc.handler->render_preview_page(doc, 400, 0));
    CHECK(doc.media.playable);
    CHECK(!IsRectEmpty(&page.video));
    const bool hasPlay = std::ranges::any_of(page.controls, [](const PreviewControl& c) { return c.kind == ControlKind::play; });
    CHECK(hasPlay);

    // The player in frame-server mode: the pictures come out of the engine, letterboxed into the area we give it.
    auto player = take(media::Player::open(share, L"clip.mp4", {.video = true, .notify = {}}));
    CHECK(waitFor([&] { return player->mode() != PlayerMode::loading; }, 15000));
    CHECK(player->mode() != PlayerMode::failed);
    Bitmap area = dib(320, 240);
    const bool framed = waitFor([&] { return player->frame(area); }, 10000);
    CHECK(framed);
    CHECK(reddish(pixel(area, 160, 60)));
    CHECK(bluish(pixel(area, 160, 180)));
    // A wider area gets black bars either side of the same picture.
    Bitmap wide = dib(480, 240);
    CHECK(waitFor([&] { return player->frame(wide); }, 5000));
    CHECK(pixel(wide, 20, 120)[0] < 30 && pixel(wide, 20, 120)[2] < 30);
    CHECK(reddish(pixel(wide, 240, 60)));
    CHECK(waitFor([&] { return player->position() > 0.3; }, 5000));
    CHECK(near(player->duration(), 3.0, 0.2));
    player->pause();
    CHECK(waitFor([&] { return player->mode() == PlayerMode::paused; }, 3000));
    player->seek(2.5);
    player->play();
    // Like the Preview pane, keep collecting pictures: in frame-server mode the engine waits for them.
    const bool finished = waitFor([&] { (void)player->frame(area); return player->mode() == PlayerMode::ended; }, 8000);
    if (!finished)
        std::cout << "  (the video did not end: mode " << static_cast<int>(player->mode()) << ", position " << player->position()
                  << " of " << player->duration() << ", failure 0x" << std::hex << static_cast<unsigned>(player->failure()) << std::dec
                  << ")" << std::endl;
    CHECK(finished);
    const auto start = std::chrono::steady_clock::now();
    player.reset();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(6));
}
}
