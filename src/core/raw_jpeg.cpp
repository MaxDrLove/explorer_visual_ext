#include "raw_jpeg.h"
#include "raw_tiff.h"

namespace eve::raw {
JpegInfo inspectJpeg(Bytes b, bool more, bool headerOnly) {
    using State = JpegInfo::State;
    JpegInfo r;
    const size_t n = b.size();
    if (n < 3) {
        if (more) r.state = State::needMore;
        return r;
    }
    if (octet(b, 0) != 0xFF || octet(b, 1) != 0xD8 || octet(b, 2) != 0xFF) return r;
    const auto u16 = [&](size_t i) { return (octet(b, i) << 8) | octet(b, i + 1); };
    bool frame = false, scan = false;
    const auto starved = [&] {
        r.length = n;
        r.state = more ? State::needMore : (frame && scan ? State::ok : State::invalid);
        return r;
    };
    size_t i = 2;
    for (int segments = 0; segments < 4096; ++segments) {
        if (i >= n) return starved();
        if (octet(b, i) != 0xFF) return r;
        while (i < n && octet(b, i) == 0xFF) ++i;   // fill bytes
        if (i >= n) return starved();
        const unsigned marker = octet(b, i++);
        if (marker == 0x00 || marker == 0xD8) return r;
        if (marker == 0xD9) {
            if (!scan) return r;
            r.terminated = true;
            r.length = i;
            r.state = State::ok;
            return r;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
        if (i + 2 > n) return starved();
        const size_t length = u16(i);
        if (length < 2) return r;
        // Lossless, differential and arithmetic-coded frames are not something a preview should be.
        if (marker >= 0xC3 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) return r;
        if (marker <= 0xC2 && marker >= 0xC0) {
            if (i + 8 > n) return starved();
            const unsigned precision = octet(b, i + 2), components = octet(b, i + 7);
            const UINT height = u16(i + 3), width = u16(i + 5);
            if (frame || precision != 8 || (components != 1 && components != 3) || length < 8 + 3 * components ||
                !validImage(width, height))
                return r;
            frame = true;
            r.width = width;
            r.height = height;
            if (headerOnly) {
                r.state = State::ok;
                return r;
            }
        } else if (marker == 0xE1 && !r.exifSize && length >= 8) {
            if (i + 8 > n) return starved();
            if (chars(b.subspan(i + 2, 6)) == "Exif\0\0"sv) {
                r.exifOffset = i + 8;
                r.exifSize = length - 8;
            }
        } else if (marker == 0xDA) {
            if (!frame) return r;
            if (i + length > n) return starved();
            scan = true;
            size_t p = i + length;
            for (;;) {
                const auto* hit = static_cast<const std::byte*>(memchr(b.data() + p, 0xFF, n - p));
                if (!hit) return starved();
                p = static_cast<size_t>(hit - b.data());
                if (p + 1 >= n) return starved();
                const unsigned next = octet(b, p + 1);
                if (next == 0x00 || (next >= 0xD0 && next <= 0xD7)) { p += 2; continue; }
                if (next == 0xFF) { ++p; continue; }
                break;
            }
            i = p;
            continue;
        }
        i += length;
        if (i > n) return starved();
    }
    return r;
}

bool validateJpeg(Source& src, Candidate& c) {
    const uint64_t total = src.size();
    if (c.rowBytes || c.offset >= total || c.length > maxJpegBytes) return false;
    if (c.length > total - c.offset) {
        c.length = total - c.offset;
        c.truncated = true;
    }
    const uint64_t room = c.length ? c.length : total - c.offset;
    for (const size_t window : {size_t{4096}, size_t{64} * 1024, size_t{256} * 1024}) {
        const auto want = static_cast<size_t>(std::min<uint64_t>(window, room));
        auto head = src.read(c.offset, want);
        if (!head) return false;
        const auto info = inspectJpeg(*head, want < room, true);
        if (info.state == JpegInfo::State::needMore) continue;
        if (info.state != JpegInfo::State::ok) return false;
        c.width = info.width;
        c.height = info.height;
        if (c.longest() < minPreviewSide) return false;
        if (info.exifSize && info.exifOffset + info.exifSize <= head->size()) {
            c.exifAt = static_cast<uint32_t>(info.exifOffset);
            c.exifSize = static_cast<uint32_t>(info.exifSize);
            c.orientation = exifOrientation(Bytes(*head).subspan(c.exifAt, c.exifSize));
        }
        return true;
    }
    return false;
}

Result<Buffer> readJpeg(Source& src, Candidate& c) {
    // A declared length is only a hint: it may be too short (the stream continues) or too long (other data follows).
    size_t window = c.length ? static_cast<size_t>(std::min<uint64_t>(c.length, maxJpegBytes)) : 256 * 1024;
    for (;;) {
        auto bytes = src.read(c.offset, window);
        if (!bytes) return bytes;
        const bool more = bytes->size() == window && window < maxJpegBytes && c.offset + window < src.size();
        const auto info = inspectJpeg(*bytes, more, false);
        if (info.state == JpegInfo::State::needMore) {
            window = std::min(window * 4, maxJpegBytes);
            continue;
        }
        if (info.state != JpegInfo::State::ok) return fail("Unsupported or corrupt embedded image");
        c.length = info.length;
        c.truncated = !info.terminated;
        bytes->resize(static_cast<size_t>(info.length));
        return bytes;
    }
}

std::vector<uint64_t> findJpegStarts(Source& src, uint64_t from, uint64_t to, size_t limit) {
    std::vector<uint64_t> hits;
    constexpr size_t chunk = MiB;
    to = std::min(to, src.size());
    for (uint64_t at = from; at < to && hits.size() < limit; at += chunk) {
        // Two bytes of overlap so a marker split across chunks is still seen once.
        auto bytes = src.read(at, static_cast<size_t>(std::min<uint64_t>(chunk + 2, to - at)));
        if (!bytes) break;
        const auto text = chars(*bytes);
        for (auto found = text.find("\xff\xd8\xff"sv); found != text.npos && found < chunk && hits.size() < limit;
             found = text.find("\xff\xd8\xff"sv, found + 1))
            hits.push_back(at + found);
    }
    return hits;
}
}
