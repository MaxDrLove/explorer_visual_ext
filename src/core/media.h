#pragma once
#include "core.h"
#include <atomic>
#include <functional>
#include <mutex>

// Audio and video files: what they say about themselves (container parsers, no decoding), the picture Windows' Media
// Foundation can decode from them, and the player behind the Preview pane's play button.
namespace eve::media {

struct Tags {
    std::string title, artist, album, albumArtist, composer, genre, year, track, comment;
};
// What a file states about itself. Zero or empty means "not stated".
struct Facts {
    std::string container;               // "MP4", "Matroska", "MP3", ...
    double duration{};                   // seconds
    uint64_t bitrate{};                  // bits per second, of the whole file
    UINT width{}, height{};              // the picture of a video
    double frameRate{};
    std::string videoCodec, audioCodec;  // "H.264", "AAC", ...
    uint32_t sampleRate{}, channels{}, bitsPerSample{};
    bool video{}, audio{};
    Tags tags;
    Buffer cover;                        // an embedded picture (JPEG, PNG, ...), when the file carries one
};

// Reads the container's own description of the file. Fails when the content is not a known audio or video container.
[[nodiscard]] Result<Facts> readFacts(const IByteStream& stream, std::string_view extension);
// True when the first bytes look like a supported container (the extension is only a hint for headerless formats).
[[nodiscard]] bool recognised(Bytes prefix, std::string_view extension) noexcept;
// Containers and codecs Media Foundation has no decoder for on any Windows edition: nothing to play.
[[nodiscard]] bool neverPlayable(const Facts& facts, std::string_view extension) noexcept;

// "3:45", "1:02:03"; seconds are rounded down.
[[nodiscard]] std::wstring clock(double seconds);

// ---- Media Foundation ---------------------------------------------------------------------------------------------
// Media Foundation is loaded on demand (its DLLs are delay-loaded): Windows N editions lack it, and the extension must
// still load there.
[[nodiscard]] bool available() noexcept;
// Makes available() answer false, as on a Windows N edition that has no Media Foundation. For tests.
void pretendUnavailable(bool missing) noexcept;

// A stream that any thread may read: Media Foundation reads the file from its own threads, while the IStream the Shell
// hands over belongs to the thread that received it. The original is registered in the Global Interface Table, and each
// call reaches it through a proxy for the calling thread. The owning thread must keep pumping messages (or be in the MTA)
// while others read; every wait in this module does.
class SharedStream : public std::enable_shared_from_this<SharedStream> {
public:
    // `original` must be used on the calling thread (its apartment) only through this object from now on.
    [[nodiscard]] static Result<std::shared_ptr<SharedStream>> create(IStream* original);
    ~SharedStream();
    SharedStream(const SharedStream&) = delete;
    SharedStream& operator=(const SharedStream&) = delete;
    // An IStream (read-only, seekable) over the same data with its own position; safe to hand to Media Foundation.
    [[nodiscard]] wil::com_ptr<IStream> open();
    // Reads up to `bytes` at `offset` (fewer at the end of the file); callable from any thread.
    [[nodiscard]] HRESULT read(uint64_t offset, void* buffer, ULONG bytes, ULONG& got) noexcept;
    // Makes every later read fail at once, so that threads blocked inside Media Foundation can finish.
    void cancel() noexcept { cancelled_ = true; }
    [[nodiscard]] bool cancelled() const noexcept { return cancelled_; }
    [[nodiscard]] uint64_t size() const noexcept { return size_; }
private:
    SharedStream() = default;
    wil::com_ptr<IGlobalInterfaceTable> table_;
    DWORD cookie_{};
    uint64_t size_{};
    std::atomic<bool> cancelled_{};
};

// What Media Foundation makes of a file: whether it can open it, and one decoded picture of a video.
struct Probe {
    bool opened{};          // a decoder chain exists, so the file can be played
    bool timedOut{};        // Media Foundation took longer than the budget: nothing is known, and the stream was cancelled
    double duration{};      // seconds, when Media Foundation knows it
    UINT width{}, height{};
    Bitmap poster{};        // a frame near `at` (fraction of the duration), BGRA premultiplied; empty without video
    bool hasPoster{};
};
// Runs on a helper thread and waits for it while servicing calls into the calling thread's apartment. `seconds` bounds the
// wait; a file that takes longer yields an unopened probe.
[[nodiscard]] Probe probe(const std::shared_ptr<SharedStream>& stream, std::wstring_view name, bool wantPoster, double at,
                          double seconds);

// Waits for `handle` while the calling thread keeps serving COM calls made into its apartment. True when it was signalled.
[[nodiscard]] bool pumpWait(HANDLE handle, DWORD milliseconds) noexcept;
// Keeps this module loaded for the rest of the process: a helper thread that cannot be stopped in time may still run its
// code after the host unloads the DLL.
void pinModule() noexcept;

// ---- Player -------------------------------------------------------------------------------------------------------
// One Media Foundation media engine playing one file. Calls are made from the thread that owns the window; the engine's
// own threads only touch atomics and call `notify`, which must be cheap and thread-safe (it posts a message).
class Player {
public:
    struct Options {
        bool video{};
        std::function<void()> notify;
    };
    [[nodiscard]] static Result<std::unique_ptr<Player>> open(std::shared_ptr<SharedStream> stream, std::wstring_view name,
                                                             Options options);
    // Cancels the stream, shuts the engine down on a helper thread and waits for it while serving COM calls.
    ~Player();
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;
    void play() noexcept;
    void pause() noexcept;
    void seek(double seconds) noexcept;
    void setVolume(double volume) noexcept;
    void setMuted(bool muted) noexcept;
    [[nodiscard]] PlayerMode mode() const noexcept { return mode_; }
    [[nodiscard]] double position() const noexcept;
    [[nodiscard]] double duration() const noexcept;
    [[nodiscard]] HRESULT failure() const noexcept { return failure_; }
    // The newest video picture, letterboxed into `target` (a 32-bit top-down DIB of the video area's size); false when
    // there is no newer one.
    [[nodiscard]] bool frame(Bitmap& target) noexcept;
    struct Impl;
private:
    Player() = default;
    std::unique_ptr<Impl> impl_;
    std::atomic<PlayerMode> mode_{PlayerMode::loading};
    std::atomic<HRESULT> failure_{S_OK};
    friend struct Impl;
};

// ---- Documents ----------------------------------------------------------------------------------------------------
// The shared stream of a media document, created on first use. Once it exists nothing else may read Document::stream.
[[nodiscard]] Result<std::shared_ptr<SharedStream>> shareOf(const Document& doc);
// True when the document has a picture area (a video); the Preview pane then draws live frames over Page::video.
[[nodiscard]] bool hasVideo(const Document& doc) noexcept;
// Keeps `frame` as the picture shown while the player is paused or finished.
void keepStill(const Document& doc, Bitmap frame) noexcept;
}
