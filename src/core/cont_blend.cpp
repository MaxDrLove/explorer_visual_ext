#include "cont_blend.h"
#include "tools.h"
#include <miniz.h>
#include <zstd.h>

namespace eve::cont {
namespace {
constexpr size_t chunkBytes = 64 * KiB, dictBytes = TINFL_LZ_DICT_SIZE;
constexpr uint64_t decodedBudget = 8 * MiB;     // decompressed bytes examined at most, wherever the thumbnail sits
constexpr uint64_t inputBudget = 24 * MiB;      // compressed bytes fetched at most
constexpr int zstdWindowLog = 25;               // refuse windows above 32 MiB; Blender itself stays at 2 MiB
constexpr int maxBlocks = 16;
constexpr UINT maxThumbSide = 8192;

bool isGzip(Bytes b) { return b.size() >= 3 && octet(b, 0) == 0x1f && octet(b, 1) == 0x8b && octet(b, 2) == 8; }
bool isZstd(Bytes b) { return b.size() >= 4 && number(b, 0, 4, true) == 0xfd2fb528u; }

// Decoded bytes of the file: plain reads or a streaming decompressor that never produces more than the budget.
class Source {
public:
    virtual ~Source() = default;
    // The next `count` bytes; fewer only at the end of the data or once the decoding budget is spent.
    [[nodiscard]] virtual Buffer take(size_t count) = 0;
    // False when the data ends before `count` more bytes.
    virtual bool skip(uint64_t count) = 0;
};

class PlainSource final : public Source {
    Ranged& ranged_;
    uint64_t at_ = 0;
public:
    explicit PlainSource(Ranged& ranged) : ranged_(ranged) {}
    Buffer take(size_t count) override {
        auto out = ranged_.readUpTo(at_, count);
        at_ += out.size();
        return out;
    }
    bool skip(uint64_t count) override {
        if (count > ranged_.size() - at_) {
            at_ = ranged_.size();
            return false;
        }
        at_ += count;
        return true;
    }
};

// Decompressors produce their output in pieces; this turns that into take()/skip().
class StreamSource : public Source {
    Buffer ready_;
    size_t at_ = 0;
    bool more() {
        if (at_ < ready_.size()) return true;
        ready_.clear();
        at_ = 0;
        return decode(ready_) && !ready_.empty();
    }
protected:
    Ranged& ranged_;
    const Deadline& deadline_;
    uint64_t produced_ = 0, next_ = 0;   // decoded bytes so far; offset of the next compressed byte to fetch
    Buffer in_;
    size_t inAt_ = 0;
    StreamSource(Ranged& ranged, const Deadline& deadline) : ranged_(ranged), deadline_(deadline) {}
    // Appends the next decoded bytes to `out` (at least one) or returns false at the end of the data.
    virtual bool decode(Buffer& out) = 0;
    // Makes sure some compressed input is buffered; returns whether the file has more bytes after this chunk.
    bool feed() {
        if (inAt_ == in_.size() && next_ < ranged_.size()) {
            in_ = ranged_.read(next_, static_cast<size_t>(std::min<uint64_t>(chunkBytes, ranged_.size() - next_)));
            inAt_ = 0;
            next_ += in_.size();
        }
        return next_ < ranged_.size();
    }
public:
    Buffer take(size_t count) override {
        Buffer out;
        out.reserve(std::min<size_t>(count, 4 * MiB));
        while (out.size() < count && more()) {
            const size_t n = std::min(count - out.size(), ready_.size() - at_);
            const auto* from = ready_.data() + at_;
            out.insert(out.end(), from, from + n);
            at_ += n;
        }
        return out;
    }
    bool skip(uint64_t count) override {
        while (count && more()) {
            const size_t n = static_cast<size_t>(std::min<uint64_t>(count, ready_.size() - at_));
            at_ += n;
            count -= n;
        }
        return count == 0;
    }
};

size_t gzipHeaderLength(Bytes b) {
    if (b.size() < 10 || !isGzip(b)) raise("Invalid gzip header");
    const unsigned flags = octet(b, 3);
    if (flags & 0xe0) raise("Reserved gzip flags");
    size_t pos = 10;
    if (flags & 4) pos += 2 + integer(b, pos, 2, true);
    for (const unsigned bit : {8u, 16u}) {
        if (!(flags & bit)) continue;
        while (pos < b.size() && b[pos] != std::byte{0}) ++pos;
        ++pos;
    }
    if (flags & 2) pos += 2;
    if (pos > b.size()) raise("Invalid gzip header");
    return pos;
}

class GzipSource final : public StreamSource {
    std::unique_ptr<tinfl_decompressor> inflate_ = std::make_unique<tinfl_decompressor>();
    std::vector<mz_uint8> dict_ = std::vector<mz_uint8>(dictBytes);
    size_t dictAt_ = 0;
    bool done_ = false;
public:
    GzipSource(Ranged& ranged, const Deadline& deadline) : StreamSource(ranged, deadline) {
        in_ = ranged.readUpTo(0, chunkBytes);
        next_ = in_.size();
        inAt_ = gzipHeaderLength(in_);
        tinfl_init(inflate_.get());
    }
    bool decode(Buffer& out) override {
        for (int idle = 0; !done_ && produced_ < decodedBudget;) {
            deadline_.check();
            const bool more = feed();
            size_t inSize = in_.size() - inAt_, outSize = dictBytes - dictAt_;
            // The dictionary is circular, so the output window must always reach its end.
            const auto status = tinfl_decompress(inflate_.get(),
                reinterpret_cast<const mz_uint8*>(in_.data()) + inAt_, &inSize, dict_.data(),
                dict_.data() + dictAt_, &outSize, more ? TINFL_FLAG_HAS_MORE_INPUT : 0);
            inAt_ += inSize;
            const auto* made = reinterpret_cast<const std::byte*>(dict_.data() + dictAt_);
            out.insert(out.end(), made, made + outSize);
            dictAt_ = (dictAt_ + outSize) & (dictBytes - 1);
            produced_ += outSize;
            if (status == TINFL_STATUS_DONE) done_ = true;
            else if (status == TINFL_STATUS_FAILED_CANNOT_MAKE_PROGRESS) raise("Truncated file");
            else if (status < 0) raise("Corrupt compressed data");
            if (!out.empty()) return true;
            if (!inSize && ++idle > 4) raise("Corrupt compressed data");
        }
        return !out.empty();
    }
};

struct ZstdFree {
    void operator()(ZSTD_DCtx* context) const noexcept { ZSTD_freeDCtx(context); }
};
using ZstdContext = std::unique_ptr<ZSTD_DCtx, ZstdFree>;

ZstdContext zstdContext() {
    ZstdContext context(ZSTD_createDCtx());
    if (!context) raise("Out of memory while reading the file", E_OUTOFMEMORY);
    ZSTD_DCtx_setParameter(context.get(), ZSTD_d_windowLogMax, zstdWindowLog);
    return context;
}

class ZstdSource final : public StreamSource {
    ZstdContext context_ = zstdContext();
    static constexpr size_t outputBytes = 128 * KiB;
    bool inFrame_ = false;   // the last call that made progress left a frame unfinished
public:
    ZstdSource(Ranged& ranged, const Deadline& deadline) : StreamSource(ranged, deadline) {}
    bool decode(Buffer& out) override {
        for (int idle = 0; produced_ < decodedBudget;) {
            deadline_.check();
            const bool more = feed();
            ZSTD_inBuffer src{in_.data() + inAt_, in_.size() - inAt_, 0};
            out.resize(static_cast<size_t>(std::min<uint64_t>(outputBytes, decodedBudget - produced_)));
            ZSTD_outBuffer dst{out.data(), out.size(), 0};
            const size_t hint = ZSTD_decompressStream(context_.get(), &dst, &src);
            if (ZSTD_isError(hint)) raise("Corrupt compressed data");
            inAt_ += src.pos;
            out.resize(dst.pos);
            produced_ += dst.pos;
            // Once a frame is complete the decoder keeps asking for the header of the next one; that is not truncation.
            if (src.pos || dst.pos) inFrame_ = hint != 0;
            if (dst.pos) return true;
            if (inAt_ == in_.size() && !more) {
                if (inFrame_) raise("Truncated file");
                return false;
            }
            if (!src.pos && ++idle > 4) raise("Corrupt compressed data");
        }
        return false;
    }
};

struct Header {
    bool known = true, modern = false, little = true;
    unsigned version = 0, pointerBytes = 4, blockBytes = 20;
};

unsigned digits(Bytes b, size_t at, size_t count) {
    unsigned n = 0;
    for (size_t i = 0; i < count; ++i) {
        const unsigned c = octet(b, at + i);
        if (c < '0' || c > '9') raise("Corrupt Blender file");
        n = n * 10 + (c - '0');
    }
    return n;
}

// "BLENDER-v293" (12 bytes: pointer size, byte order, 3 version digits) or the Blender 5 "BLENDER17-01v0500" layout
// (header length, file format version, byte order, 4 version digits).
Header readHeader(Source& source) {
    auto head = source.take(12);
    if (head.size() < 12 || !startsWith(head, "BLENDER")) raise("Corrupt Blender file");
    Header header;
    if (octet(head, 7) >= '0' && octet(head, 7) <= '9') {
        const unsigned length = digits(head, 7, 2);
        if (length < 13 || length > 64) raise("Corrupt Blender file");
        const auto rest = source.take(length - 12);
        if (rest.size() != length - 12) raise("Truncated file");
        head.insert(head.end(), rest.begin(), rest.end());
        if (octet(head, 9) != '-') raise("Corrupt Blender file");
        const unsigned format = digits(head, 10, 2), order = octet(head, 12);
        if (order != 'v' && order != 'V') raise("Corrupt Blender file");
        header.modern = true;
        header.little = order == 'v';
        header.pointerBytes = 8;
        header.blockBytes = 32;
        header.known = format == 1 && length == 17;
        header.version = length == 17 ? digits(head, 13, 4) : 0;
        return header;
    }
    const unsigned pointer = octet(head, 7), order = octet(head, 8);
    if ((pointer != '_' && pointer != '-') || (order != 'v' && order != 'V')) raise("Corrupt Blender file");
    header.pointerBytes = pointer == '_' ? 4 : 8;
    header.blockBytes = 16 + header.pointerBytes;
    header.little = order == 'v';
    header.version = digits(head, 9, 3);
    return header;
}

void readThumbnail(Source& source, const Header& header, uint64_t length, BlendFile& file) {
    if (length < 8) return;
    const auto sizes = source.take(8);
    if (sizes.size() < 8) return;
    const UINT width = number(sizes, 0, 4, header.little), height = number(sizes, 4, 4, header.little);
    if (!validImage(width, height) || width > maxThumbSide || height > maxThumbSide) return;
    const size_t bytes = size_t(width) * height * 4;
    if (bytes > length - 8 || bytes > decodedBudget) return;
    const auto pixels = source.take(bytes);
    if (pixels.size() != bytes) return;
    // Blender stores the rows bottom-up.
    file.rgba.resize(bytes);
    const size_t row = size_t(width) * 4;
    for (size_t y = 0; y < height; ++y)
        std::memcpy(file.rgba.data() + y * row, pixels.data() + (height - 1 - y) * row, row);
    file.width = width;
    file.height = height;
}

void readRenderInfo(Source& source, const Header& header, uint64_t length, BlendFile& file) {
    const auto body = source.take(static_cast<size_t>(std::min<uint64_t>(length, 72)));
    if (body.size() >= 72) {
        const auto first = static_cast<int32_t>(number(body, 0, 4, header.little));
        const auto last = static_cast<int32_t>(number(body, 4, 4, header.little));
        if (first >= 0 && last >= first && last < 100000000) {
            file.frames = true;
            file.firstFrame = first;
            file.lastFrame = last;
        }
        file.scene = clean(chars(body).substr(8, 64), 64);
    }
    if (length > body.size()) (void)source.skip(length - body.size());
}
}

bool blendProbe(Bytes prefix) try {
    if (isGzip(prefix)) {
        const auto head = gunzip(prefix, 12, true);
        return head && head->size() >= 7 && startsWith(*head, "BLENDER");
    }
    if (isZstd(prefix)) {
        const auto context = zstdContext();
        std::array<std::byte, 16> head{};
        ZSTD_inBuffer src{prefix.data(), prefix.size(), 0};
        ZSTD_outBuffer dst{head.data(), head.size(), 0};
        for (int step = 0; step < 4 && dst.pos < 7; ++step) {
            if (ZSTD_isError(ZSTD_decompressStream(context.get(), &dst, &src))) return false;
            if (src.pos == src.size) break;
        }
        // A first block larger than the prefix cannot be peeked into; the frame header was valid, so accept it.
        return dst.pos < 7 ? true : startsWith(head, "BLENDER");
    }
    return prefix.size() >= 12 && startsWith(prefix, "BLENDER");
} catch (...) {
    return false;
}

std::wstring blendVersion(unsigned version) {
    const unsigned major = version / 100, minor = version % 100;
    return major < 3 ? std::format(L"{}.{:02}", major, minor) : std::format(L"{}.{}", major, minor);
}

Result<BlendFile> readBlend(const Document& doc) {
    return guarded([&]() -> Result<BlendFile> {
        Ranged ranged(doc, inputBudget);
        const Deadline deadline;
        BlendFile file;
        std::unique_ptr<Source> source;
        if (isGzip(doc.data)) {
            file.packing = BlendFile::Packing::gzip;
            source = std::make_unique<GzipSource>(ranged, deadline);
        } else if (isZstd(doc.data)) {
            file.packing = BlendFile::Packing::zstd;
            source = std::make_unique<ZstdSource>(ranged, deadline);
        } else if (startsWith(doc.data, "BLENDER")) {
            source = std::make_unique<PlainSource>(ranged);
        } else {
            raise("Corrupt Blender file");
        }
        const auto header = readHeader(*source);
        file.known = header.known;
        file.modern = header.modern;
        file.version = header.version;
        file.pointerBytes = header.pointerBytes;
        file.little = header.little;
        if (!header.known) return file;
        // REND (scene summary) and TEST (thumbnail) come first, right before GLOB; anything after that is scene data.
        for (int block = 0; block < maxBlocks; ++block) {
            deadline.check();
            const auto head = source->take(header.blockBytes);
            if (head.size() < header.blockBytes) break;
            const auto code = chars(head).substr(0, 4);
            const uint64_t length = header.modern ? integer(head, 16, 8, header.little)
                                                  : number(head, 4, 4, header.little);
            if (length > (uint64_t(1) << 40)) break;
            if (code == "REND") readRenderInfo(*source, header, length, file);
            else if (code == "TEST") {
                readThumbnail(*source, header, length, file);
                break;
            } else if (code == "GLOB" || code == "DATA" || code == "DNA1" || code == "ENDB") break;
            else if (!source->skip(length)) break;
        }
        return file;
    });
}
}
