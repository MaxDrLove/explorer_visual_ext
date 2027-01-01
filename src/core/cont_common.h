#pragma once
#include "card.h"
#include <chrono>

// Shared plumbing of the embedded-thumbnail container readers (Blender, Prusa/Bambu bgcode, Paint.NET, Affinity,
// CorelDRAW, GIMP): failure signalling, bounded ranged reads, byte access and the card/property output they all share.
namespace eve::cont {
inline constexpr size_t KiB = 1024;

struct Failure {
    std::string message;
    HRESULT hr = WINCODEC_ERR_BADIMAGE;
};
[[noreturn]] inline void raise(std::string message, HRESULT hr = WINCODEC_ERR_BADIMAGE) {
    throw Failure{std::move(message), hr};
}
// Runs a reader body that reports problems by throwing and turns every failure into the matching Result.
template<class Body> std::invoke_result_t<Body> guarded(Body&& body) {
    try {
        return body();
    } catch (const Failure& e) {
        return fail(e.message, e.hr);
    } catch (const wil::ResultException& e) {
        return fail("Corrupt or unsupported file", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while reading the file", E_OUTOFMEMORY);
    } catch (const std::length_error&) {
        return fail("Out of memory while reading the file", E_OUTOFMEMORY);
    }
}

// Unsigned integer of `count` (1..8) bytes; throws on a read past the end.
[[nodiscard]] inline uint64_t integer(Bytes b, size_t at, size_t count, bool little) {
    if (count <= 4) return number(b, at, count, little);
    const uint64_t first = number(b, at, 4, little), second = number(b, at + 4, count - 4, little);
    return little ? second << 32 | first : first << (8 * (count - 4)) | second;
}
[[nodiscard]] inline bool startsWith(Bytes b, std::string_view magic) { return chars(b).starts_with(magic); }

class Deadline {
    std::chrono::steady_clock::time_point end_;
public:
    explicit Deadline(std::chrono::milliseconds span = std::chrono::milliseconds(2500))
        : end_(std::chrono::steady_clock::now() + span) {}
    void check() const {
        if (std::chrono::steady_clock::now() > end_) raise("Reading took too long", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
    }
};

// Exact, bounded reads of a range-read document. The 64 KiB prefix already held by the Document seeds a window that
// is refilled with read-ahead for small requests; `limit` caps the total number of bytes fetched from the stream.
class Ranged {
    const IByteStream& stream_;
    uint64_t size_, limit_, spent_{}, start_{};
    size_t ahead_;
    Buffer window_;
public:
    // `readAhead` is how much a small request that misses the window fetches beyond what it asked for.
    explicit Ranged(const Document& doc, uint64_t limit = 192 * MiB, size_t readAhead = 256 * KiB)
        : stream_(*doc.stream), size_(doc.stream->size()), limit_(limit), ahead_(readAhead), window_(doc.data) {}
    [[nodiscard]] uint64_t size() const noexcept { return size_; }
    [[nodiscard]] uint64_t spent() const noexcept { return spent_; }
    // Throws when the range leaves the file or the byte budget runs out.
    [[nodiscard]] Buffer read(uint64_t offset, size_t length);
    // Like read() but clipped at the end of the file (empty at or beyond it).
    [[nodiscard]] Buffer readUpTo(uint64_t offset, size_t length);
};

// Text taken from a file: UTF-8 (or the ANSI code page), controls removed, trimmed and limited to `limit` characters.
[[nodiscard]] std::wstring clean(std::string_view raw, size_t limit = 160);
[[nodiscard]] std::wstring clean(std::wstring_view raw, size_t limit = 160);
// "25.4" rather than "25.400000": at most `digits` decimals, trailing zeros removed.
[[nodiscard]] std::wstring decimal(double value, int digits = 2);
[[nodiscard]] inline std::wstring dimensions(uint64_t w, uint64_t h) { return std::format(L"{} x {}", w, h); }
// Decimal digits only; nothing for anything else or for values above `limit`.
[[nodiscard]] inline std::optional<uint64_t> whole(std::wstring_view text, uint64_t limit = UINT32_MAX) {
    if (text.empty()) return std::nullopt;
    uint64_t value = 0;
    for (const wchar_t c : text) {
        if (c < L'0' || c > L'9') return std::nullopt;
        value = value * 10 + static_cast<uint64_t>(c - L'0');
        if (value > limit) return std::nullopt;
    }
    return value;
}
// Straight (non-premultiplied) RGBA8 pixels wrapped as a bitmap; the bytes are copied.
[[nodiscard]] wil::com_ptr<IWICBitmapSource> rgbaBitmap(std::span<const BYTE> pixels, UINT width, UINT height);

struct Row {
    std::wstring label, value;   // label is the English key; it is translated when drawn
};
// What a reader learned about one file: a picture when the format embeds or composes one, plus metadata.
struct Info {
    std::wstring title;          // headline of the preview card
    std::vector<Row> rows;       // most important first (a 256 px card shows about five, a 1024 px one about twelve)
    std::vector<Row> more;       // properties only: facts the card has no room for
    wil::com_ptr<IWICBitmapSource> image;
    UINT width{}, height{}, channels{};
    std::wstring comment;        // the file's own comment; `summary` stands in when there is none
    std::wstring summary;
    void add(std::wstring label, std::wstring value) {
        if (!value.empty()) rows.push_back({std::move(label), std::move(value)});
    }
    void addMore(std::wstring label, std::wstring value) {
        if (!value.empty()) more.push_back({std::move(label), std::move(value)});
    }
};
// Thumbnail/preview card: the picture when there is one, otherwise the labelled type icon (thumbnail) or the rows.
[[nodiscard]] Result<Bitmap> render(const Document& doc, UINT side, bool preview, const Info& info,
                                    const wil::com_ptr<IWICBitmapSource>& image);
[[nodiscard]] Properties properties(const Document& doc, const Info& info);

// Parses once per Document; the thumbnail, the preview and the properties then share the result.
template<class State, class Build>
[[nodiscard]] Result<std::shared_ptr<const State>> cached(const Document& doc, Build&& build) {
    if (doc.cache) return std::static_pointer_cast<const State>(doc.cache);
    Result<State> built = build();
    if (!built) return std::unexpected(built.error());
    auto shared = std::make_shared<State>(std::move(*built));
    doc.cache = shared;
    return shared;
}
}
