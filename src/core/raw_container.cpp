#include "raw_container.h"
#include "raw_tiff.h"
#include <charconv>

namespace eve::raw {
namespace {
constexpr size_t maxBoxes = 512;

Buffer grab(Source& src, uint64_t at, size_t n) {
    auto bytes = src.read(at, n);
    return bytes ? std::move(*bytes) : Buffer{};
}

bool hasJpegStart(Bytes b, size_t at = 0) {
    return at + 3 <= b.size() && octet(b, at) == 0xFF && octet(b, at + 1) == 0xD8 && octet(b, at + 2) == 0xFF;
}

int orientationOfRotation(uint32_t degrees) {
    switch (degrees) {
    case 90: return 6;
    case 180: return 3;
    case 270: return 8;
    default: return 0;
    }
}

// Fujifilm RAF: big endian header that points at the camera JPEG (which carries the EXIF data).
void walkRaf(Source& src, Meta& meta, std::vector<Candidate>& found) {
    const Buffer h = grab(src, 0, 100);
    if (h.size() < 92) return;
    meta.make = "FUJIFILM";
    meta.model = cleanText(Bytes(h).subspan(28, 32));
    addCandidate(found, rd32(h, 84, false), rd32(h, 88, false));
}

// ISO base media file format (Canon CR3).
struct Box {
    uint64_t at{}, body{}, end{};
    std::string type;
};
std::optional<Box> boxAt(Source& src, uint64_t at, uint64_t limit) {
    if (at + 8 > limit) return std::nullopt;
    const Buffer h = grab(src, at, 16);
    if (h.size() < 8) return std::nullopt;
    uint64_t size = rd32(h, 0, false), body = at + 8;
    if (size == 1) {
        if (h.size() < 16) return std::nullopt;
        size = (uint64_t(rd32(h, 8, false)) << 32) | rd32(h, 12, false);
        body = at + 16;
    } else if (size == 0) size = limit - at;
    if (size < body - at) return std::nullopt;
    return Box{at, body, std::min(limit, at + size), std::string(chars(Bytes(h).subspan(4, 4)))};
}

constexpr std::array<unsigned char, 16> canonUuid{0x85, 0xc0, 0xb6, 0x87, 0x82, 0x0f, 0x11, 0xe0,
                                                  0x81, 0x11, 0xf4, 0xce, 0x46, 0x2b, 0x6a, 0x48};
constexpr std::array<unsigned char, 16> previewUuid{0xea, 0xf4, 0x2b, 0x5e, 0x1c, 0x98, 0x4b, 0x88,
                                                    0xb9, 0xfb, 0xb7, 0xdc, 0x40, 0x6e, 0x4d, 0x16};

bool sameId(Bytes got, const std::array<unsigned char, 16>& want) {
    return got.size() >= 16 && std::ranges::equal(got.first(16), want, [](std::byte a, unsigned char b) {
               return std::to_integer<unsigned char>(a) == b;
           });
}

struct Cr3 {
    Source& src;
    Meta& meta;
    std::vector<Candidate>& found;
    size_t boxes = 0;
};

// THMB and PRVW: a few header fields, then the JPEG; its size is stored `sizeAt` bytes into the payload.
void cr3Jpeg(Cr3& st, const Box& box, size_t sizeAt) {
    const Buffer p = grab(st.src, box.body, 48);
    const auto text = chars(p);
    const auto soi = text.find("\xff\xd8\xff"sv, 8);
    if (soi == text.npos) return;
    const uint64_t start = box.body + soi;
    uint64_t length = sizeAt + 4 <= p.size() ? rd32(p, sizeAt, false) : 0;
    if (length < 4 || length > box.end - start) length = box.end - start;
    addCandidate(st.found, start, length);
}

void cr3Canon(Cr3& st, const Box& uuid) {
    std::optional<Box> cmt1, cmt2, cmt3;
    for (uint64_t at = uuid.body + 16; st.boxes < maxBoxes;) {
        const auto box = boxAt(st.src, at, uuid.end);
        if (!box) break;
        ++st.boxes;
        if (box->type == "CMT1") cmt1 = box;
        else if (box->type == "CMT2") cmt2 = box;
        else if (box->type == "CMT3") cmt3 = box;
        else if (box->type == "THMB") cr3Jpeg(st, *box, 8);
        at = box->end;
    }
    // The EXIF block is read first: its capture date and lens model win over what IFD0 and the maker note say.
    if (cmt2) walkTiff(st.src, cmt2->body, Start::exif, st.meta, st.found);
    if (cmt3) walkTiff(st.src, cmt3->body, Start::canon, st.meta, st.found);
    if (cmt1) walkTiff(st.src, cmt1->body, Start::tiff, st.meta, st.found);
}

void cr3Level(Cr3& st, uint64_t from, uint64_t end, int depth) {
    for (uint64_t at = from; st.boxes < maxBoxes;) {
        const auto box = boxAt(st.src, at, end);
        if (!box) return;
        ++st.boxes;
        if (box->type == "moov" && depth < 2) cr3Level(st, box->body, box->end, depth + 1);
        else if (box->type == "uuid") {
            const Buffer id = grab(st.src, box->body, 16);
            if (sameId(id, canonUuid)) cr3Canon(st, *box);
            else if (sameId(id, previewUuid))
                for (const uint64_t skip : {24, 16})   // the PRVW box follows 8 bytes of count/flags
                    if (const auto child = boxAt(st.src, box->at + skip + 8, box->end); child && child->type == "PRVW") {
                        cr3Jpeg(st, *child, 12);
                        break;
                    }
        }
        at = box->end;
    }
}

void walkCr3(Source& src, Meta& meta, std::vector<Candidate>& found) {
    Cr3 st{src, meta, found};
    cr3Level(st, 0, src.size(), 0);
}

// Canon CIFF (CRW): a heap of records; the record table sits at the end of each block.
struct Crw {
    Source& src;
    Meta& meta;
    std::vector<Candidate>& found;
    size_t records = 0;
};

void crwBlock(Crw& st, uint64_t start, uint64_t end, int depth) {
    if (depth > 4 || end > st.src.size() || end < start + 6) return;
    const uint64_t table = start + rd32(grab(st.src, end - 4, 4), 0, true);
    if (table + 2 > end - 4) return;
    const size_t count = std::min<size_t>(rd16(grab(st.src, table, 2), 0, true), 512);
    const Buffer recs = grab(st.src, table + 2, count * 10);
    for (size_t k = 0; k + 10 <= recs.size() && st.records < 2048; k += 10) {
        ++st.records;
        const unsigned code = rd16(recs, k, true);
        const uint64_t length = rd32(recs, k + 2, true), offset = rd32(recs, k + 6, true);
        const unsigned tag = code & 0x3FFF, kind = (code >> 8) & 0x38;
        if ((code >> 14) != 0 || offset > end - start || length > end - start - offset) continue;   // inline or damaged
        const uint64_t at = start + offset;
        if (kind == 0x28 || kind == 0x30) {
            crwBlock(st, at, at + length, depth + 1);
        } else if (tag == 0x080A) {   // camera make and model, two NUL-terminated strings
            const Buffer d = grab(st.src, at, static_cast<size_t>(std::min<uint64_t>(length, 160)));
            const auto text = chars(d);
            const auto nul = text.find('\0');
            if (nul != text.npos && st.meta.make.empty()) {
                st.meta.make = cleanText(Bytes(d).first(nul));
                st.meta.model = cleanText(Bytes(d).subspan(nul + 1));
            }
        } else if (tag == 0x180E) {
            if (st.meta.date.empty()) st.meta.date = unixDate(rd32(grab(st.src, at, 4), 0, true));
        } else if (tag == 0x1810 && length >= 16) {   // image width, height, pixel aspect, rotation
            const Buffer d = grab(st.src, at, 16);
            const UINT w = rd32(d, 0, true), h = rd32(d, 4, true);
            if (plausibleSize(w, h) && !st.meta.width) {
                st.meta.width = w;
                st.meta.height = h;
            }
            if (!st.meta.orientation) st.meta.orientation = orientationOfRotation(rd32(d, 12, true));
        } else if (kind == 0x20 && length >= 2048 && length <= maxJpegBytes && hasJpegStart(grab(st.src, at, 4))) {
            addCandidate(st.found, at, length);
        }
    }
}

void walkCrw(Source& src, Meta& meta, std::vector<Candidate>& found) {
    const uint64_t heap = rd32(grab(src, 0, 8), 2, true);
    Crw st{src, meta, found};
    crwBlock(st, heap, src.size(), 0);
}

// Minolta MRW: big endian blocks (PRD = sizes, TTW = a complete TIFF with EXIF data and a thumbnail).
void walkMrw(Source& src, Meta& meta, std::vector<Candidate>& found) {
    const Buffer head = grab(src, 0, 8);
    if (head.size() < 8) return;
    const uint64_t end = std::min<uint64_t>(8 + uint64_t(rd32(head, 4, false)), src.size());
    std::vector<std::pair<uint64_t, uint64_t>> tiffs;
    for (uint64_t at = 8; at + 8 <= end && tiffs.size() < 8;) {
        const Buffer b = grab(src, at, 8);
        if (b.size() < 8) break;
        const auto tag = chars(b).substr(1, 3);
        const uint64_t body = at + 8, length = rd32(b, 4, false);
        if (tag == "PRD") {
            const Buffer p = grab(src, body, 16);
            const UINT h = rd16(p, 12, false), w = rd16(p, 14, false);
            if (plausibleSize(w, h) && !meta.width) {
                meta.width = w;
                meta.height = h;
            }
        } else if (tag == "TTW") tiffs.emplace_back(body, length);
        at = body + length;
    }
    for (const auto& [body, length] : tiffs) walkTiff(src, body, Start::tiff, meta, found);
}

// Sigma/Foveon X3F: little endian, section directory at the end of the file.
std::string utf8Of(char16_t unit) {
    if (unit < 0x80) return std::string(1, static_cast<char>(unit));
    if (unit < 0x800) return {static_cast<char>(0xC0 | (unit >> 6)), static_cast<char>(0x80 | (unit & 0x3F))};
    if (unit >= 0xD800 && unit < 0xE000) return "?";
    return {static_cast<char>(0xE0 | (unit >> 12)), static_cast<char>(0x80 | ((unit >> 6) & 0x3F)),
            static_cast<char>(0x80 | (unit & 0x3F))};
}

double parseNumber(std::string_view text) {
    double value{};
    const auto* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    return error == std::errc{} && stop != text.data() ? value : 0.0;
}

void x3fProperties(Source& src, uint64_t offset, uint64_t length, Meta& meta) {
    const Buffer s = grab(src, offset, static_cast<size_t>(std::min<uint64_t>(length, 64 * 1024)));
    if (s.size() < 24 || chars(s).substr(0, 4) != "SECp") return;
    const size_t count = std::min<size_t>(rd32(s, 8, true), 96);
    const size_t text = 24 + 8 * count;   // UTF-16 strings follow the table of (name, value) offsets
    const auto str = [&](uint32_t unit) {
        std::string out;
        for (size_t i = 0; i < 96; ++i) {
            const size_t at = text + (size_t(unit) + i) * 2;
            if (at + 2 > s.size()) break;
            const auto c = static_cast<char16_t>(rd16(s, at, true));
            if (!c) break;
            out += utf8Of(c);
        }
        return out;
    };
    for (size_t k = 0; k < count && 24 + 8 * (k + 1) <= s.size(); ++k) {
        const auto name = str(rd32(s, 24 + 8 * k, true)), value = str(rd32(s, 28 + 8 * k, true));
        if (name == "CAMMANUF") meta.make = cleanText(std::as_bytes(std::span(value)));
        else if (name == "CAMMODEL") meta.model = cleanText(std::as_bytes(std::span(value)));
        else if (name == "ISO") meta.iso = static_cast<uint32_t>(std::clamp(parseNumber(value), 0.0, 1.0e7));
        else if (name == "SHUTTER") meta.exposure = parseNumber(value);
        else if (name == "APERTURE") meta.aperture = parseNumber(value);
        else if (name == "FLENGTH") meta.focal = parseNumber(value);
        else if (name == "TIME") meta.date = unixDate(static_cast<uint64_t>(std::max(0.0, parseNumber(value))));
    }
}

void walkX3f(Source& src, Meta& meta, std::vector<Candidate>& found) {
    const uint64_t total = src.size();
    const Buffer head = grab(src, 0, 40);
    if (head.size() < 40 || total < 64) return;
    if (const UINT w = rd32(head, 28, true), h = rd32(head, 32, true); plausibleSize(w, h)) {
        meta.width = w;
        meta.height = h;
    }
    meta.orientation = orientationOfRotation(rd32(head, 36, true));
    const uint64_t dir = rd32(grab(src, total - 4, 4), 0, true);
    const Buffer d = grab(src, dir, 12);
    if (d.size() < 12 || chars(d).substr(0, 4) != "SECd") return;
    const size_t count = std::min<size_t>(rd32(d, 8, true), 64);
    const Buffer entries = grab(src, dir + 12, count * 12);
    for (size_t k = 0; k + 12 <= entries.size(); k += 12) {
        const uint64_t offset = rd32(entries, k, true), length = rd32(entries, k + 4, true);
        const auto type = chars(entries).substr(k + 8, 4);
        if (type == "PROP") {
            x3fProperties(src, offset, length, meta);
            continue;
        }
        if ((type != "IMA2" && type != "IMAG") || length < 28) continue;
        const Buffer s = grab(src, offset, 28);
        if (s.size() < 28 || chars(s).substr(0, 4) != "SECi" || rd32(s, 8, true) != 2) continue;   // 2 = processed image
        const uint32_t format = rd32(s, 12, true), cols = rd32(s, 16, true), rows = rd32(s, 20, true);
        const uint64_t data = offset + 28, size = length - 28;
        if (format == 18) addCandidate(found, data, size);
        else if (format == 3 && validImage(cols, rows) && uint64_t(cols) * rows <= 4 * MiB) {
            const uint32_t row = std::max<uint32_t>(rd32(s, 24, true), cols * 3);
            if (uint64_t(row) * rows <= size) addCandidate(found, data, uint64_t(row) * rows, cols, rows, row);
        }
    }
}
}

Format detect(Bytes b) {
    const auto s = chars(b);
    if (s.starts_with("FUJIFILMCCD-RAW"sv)) return Format::raf;
    if (b.size() >= 12 && s.substr(4, 8) == "ftypcrx "sv) return Format::cr3;
    if (b.size() >= 14 && s.starts_with("II"sv) && s.substr(6, 8) == "HEAPCCDR"sv) return Format::crw;
    if (s.starts_with("\0MRM"sv)) return Format::mrw;
    if (s.starts_with("FOVb"sv)) return Format::x3f;
    if (const auto t = tiffHeader(b); t.ok && t.ifd0 >= 8) return Format::tiff;
    if (bigTiffHeader(b)) return Format::bigTiff;
    return Format::none;
}

void walkContainer(Format format, Source& src, Meta& meta, std::vector<Candidate>& found) {
    switch (format) {
    case Format::tiff: walkTiff(src, 0, Start::tiff, meta, found); break;
    case Format::raf: walkRaf(src, meta, found); break;
    case Format::cr3: walkCr3(src, meta, found); break;
    case Format::crw: walkCrw(src, meta, found); break;
    case Format::mrw: walkMrw(src, meta, found); break;
    case Format::x3f: walkX3f(src, meta, found); break;
    default: break;
    }
}
}
