#pragma once
#include "harness.h"
#include "groups.h"
#include "raw_container.h"
#include "raw_jpeg.h"
#include "raw_layout.h"
#include <climits>
#include <cstdlib>
#include <map>
#include <optional>
#include <tuple>

// In-memory camera files for the RAW tests: JPEG previews, a little TIFF/EXIF writer and the vendor containers
// (RAF, CR3, CRW, MRW, X3F) built with it. Nothing here touches the disk.
namespace rawfx {
using namespace tests;
using namespace eve;
using namespace std::string_view_literals;

inline void pushNumber(Buffer& to, uint64_t value, size_t n, bool little) {
    for (size_t i = 0; i < n; ++i)
        to.push_back(static_cast<std::byte>((value >> (8 * (little ? i : n - 1 - i))) & 255));
}
inline void pushBytes(Buffer& to, Bytes data) { to.insert(to.end(), data.begin(), data.end()); }

// Switches the WIC route off, so that the embedded-preview code runs whichever codecs this machine has.
class NoWic {
    std::string saved_;
    bool had_ = false;
public:
    explicit NoWic(const char* value = "1") {
        char text[64]{};
        const auto n = GetEnvironmentVariableA("EVE_RAW_NO_WIC", text, sizeof text);
        had_ = n > 0 && n < sizeof text;
        if (had_) saved_.assign(text, n);
        _putenv_s("EVE_RAW_NO_WIC", value);
    }
    NoWic(const NoWic&) = delete;
    NoWic& operator=(const NoWic&) = delete;
    ~NoWic() { _putenv_s("EVE_RAW_NO_WIC", had_ ? saved_.c_str() : ""); }
};

// ---- Encoded pictures ---------------------------------------------------------------------------------------------
template<class Color> Buffer encodeImage(const GUID& container, UINT w, UINT h, Color&& color) {   // color(x, y) -> {R, G, B}
    wil::com_ptr<IStream> stream;
    THROW_IF_FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    wil::com_ptr<IWICBitmapEncoder> encoder;
    THROW_IF_FAILED(imaging()->CreateEncoder(container, nullptr, encoder.put()));
    THROW_IF_FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    wil::com_ptr<IWICBitmapFrameEncode> frame;
    THROW_IF_FAILED(encoder->CreateNewFrame(frame.put(), nullptr));
    THROW_IF_FAILED(frame->Initialize(nullptr));
    THROW_IF_FAILED(frame->SetSize(w, h));
    auto format = GUID_WICPixelFormat24bppBGR;
    THROW_IF_FAILED(frame->SetPixelFormat(&format));
    std::vector<BYTE> pixels(size_t(w) * h * 3);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            const auto c = color(x, y);
            BYTE* p = &pixels[(size_t(y) * w + x) * 3];
            p[0] = c[2];
            p[1] = c[1];
            p[2] = c[0];
        }
    THROW_IF_FAILED(frame->WritePixels(h, w * 3, static_cast<UINT>(pixels.size()), pixels.data()));
    THROW_IF_FAILED(frame->Commit());
    THROW_IF_FAILED(encoder->Commit());
    auto input = take(IByteStream::fromCom(stream.get()));
    return take(input->read(0, input->size()));
}
template<class Color> Buffer encodeJpeg(UINT w, UINT h, Color&& color) {
    return encodeImage(GUID_ContainerFormatJpeg, w, h, std::forward<Color>(color));
}

// One gray level all over; cached because encoding is the slow part of most tests.
inline const Buffer& gray(UINT w, UINT h, BYTE level = 90) {
    static std::map<std::tuple<UINT, UINT, BYTE>, Buffer> cache;
    auto& slot = cache[{w, h, level}];
    if (slot.empty()) slot = solidJpeg(w, h, level);
    return slot;
}

// Red | green over blue | yellow: makes every EXIF orientation recognisable.
inline constexpr std::array<std::array<BYTE, 3>, 4> quadrantRgb{{{220, 30, 30}, {30, 200, 30}, {30, 30, 220}, {230, 220, 30}}};
inline const Buffer& quadrants(UINT w = 64, UINT h = 32) {
    static std::map<std::pair<UINT, UINT>, Buffer> cache;
    auto& slot = cache[{w, h}];
    if (slot.empty())
        slot = encodeJpeg(w, h, [&](UINT x, UINT y) { return quadrantRgb[(y >= h / 2 ? 2 : 0) + (x >= w / 2 ? 1 : 0)]; });
    return slot;
}
// Colours at the centres of the four quadrants (top-left, top-right, bottom-left, bottom-right), as R, G, B or Y.
inline std::string quadrantLayout(const Bitmap& image) {
    const auto name = [&](UINT x, UINT y) {
        const auto p = pixel(image, x, y);
        int best = 0, bestDistance = INT_MAX;
        for (int i = 0; i < 4; ++i) {
            const auto& c = quadrantRgb[static_cast<size_t>(i)];
            const int dr = p[2] - c[0], dg = p[1] - c[1], db = p[0] - c[2];
            if (dr * dr + dg * dg + db * db < bestDistance) {
                bestDistance = dr * dr + dg * dg + db * db;
                best = i;
            }
        }
        return "RGBY"[best];
    };
    const UINT w = image.width, h = image.height;
    return {name(w / 4, h / 4), name(3 * w / 4, h / 4), name(w / 4, 3 * h / 4), name(3 * w / 4, 3 * h / 4)};
}
// What the quadrants look like after each EXIF orientation (index = orientation value).
inline constexpr std::array<std::string_view, 9> orientedLayout{"", "RGBY", "GRYB", "YBGR", "BYRG", "RBGY", "BRYG", "YGBR", "GYRB"};

// Trailing zero bytes after the EOI (real files have padding; some containers want a minimum length).
inline Buffer padded(Buffer jpeg, size_t size) {
    if (jpeg.size() < size) jpeg.resize(size);
    return jpeg;
}
inline Buffer withoutEnd(Buffer jpeg) {
    CHECK(jpeg.size() > 2 && jpeg[jpeg.size() - 2] == std::byte{0xFF} && jpeg.back() == std::byte{0xD9});
    jpeg.resize(jpeg.size() - 2);
    return jpeg;
}
// The frame header's size is rewritten; the compressed data stays what it was.
inline Buffer withSize(Buffer jpeg, UINT w, UINT h) {
    for (size_t i = 2; i + 9 < jpeg.size();) {
        CHECK(jpeg[i] == std::byte{0xFF});
        const auto marker = std::to_integer<unsigned>(jpeg[i + 1]);
        const size_t length = (std::to_integer<unsigned>(jpeg[i + 2]) << 8) | std::to_integer<unsigned>(jpeg[i + 3]);
        if (marker >= 0xC0 && marker <= 0xC2) {
            putBE(jpeg, i + 5, h, 2);
            putBE(jpeg, i + 7, w, 2);
            return jpeg;
        }
        i += 2 + length;
    }
    throw std::runtime_error("no frame header");
}

// ---- TIFF writer --------------------------------------------------------------------------------------------------
struct Tag {
    unsigned id{}, type{};
    std::vector<uint64_t> numbers;   // SHORT and LONG values; RATIONAL as numerator, denominator pairs
    Buffer data;                     // ASCII text (without its NUL) and UNDEFINED bytes
    std::optional<uint32_t> count;   // replaces the real count (hostile files)
    std::optional<uint32_t> at;      // the value field holds this offset: the bytes were stored elsewhere by the caller
};
inline Tag ascii(unsigned id, std::string_view s) { return {id, 2, {}, buffer(s), {}}; }
inline Tag shorts(unsigned id, std::vector<uint64_t> v) { return {id, 3, std::move(v), {}, {}}; }
inline Tag longs(unsigned id, std::vector<uint64_t> v) { return {id, 4, std::move(v), {}, {}}; }
inline Tag rational(unsigned id, uint32_t n, uint32_t d) { return {id, 5, {n, d}, {}, {}}; }
inline Tag rationals(unsigned id, std::vector<uint64_t> pairs) { return {id, 5, std::move(pairs), {}, {}}; }
inline Tag srational(unsigned id, int32_t n, int32_t d) {
    return {id, 10, {static_cast<uint32_t>(n), static_cast<uint32_t>(d)}, {}, {}};
}
inline Tag undefined(unsigned id, Buffer data) { return {id, 7, {}, std::move(data), {}}; }
// An entry that points at `count` units stored at `at` (relative to whatever the reader counts offsets from).
inline Tag remote(unsigned id, unsigned type, uint32_t count, uint32_t at) { return {id, type, {}, {}, count, at}; }

// Writes bottom-up: data and child directories first, so that their offsets are known when the parent is written.
class TiffWriter {
    bool little_;
    Buffer out_;

    void number(Buffer& to, uint64_t value, size_t n) const { pushNumber(to, value, n, little_); }
    static uint32_t countOf(const Tag& t) {
        switch (t.type) {
        case 2: return static_cast<uint32_t>(t.data.size() + 1);
        case 5: case 10: return static_cast<uint32_t>(t.numbers.size() / 2);
        case 3: case 4: return static_cast<uint32_t>(t.numbers.size());
        default: return static_cast<uint32_t>(t.data.size());
        }
    }
    Buffer encode(const Tag& t) const {
        Buffer v;
        switch (t.type) {
        case 2: v = t.data; v.push_back(std::byte{0}); break;
        case 3: for (const auto n : t.numbers) number(v, n, 2); break;
        case 4: case 5: case 10: for (const auto n : t.numbers) number(v, n, 4); break;
        default: v = t.data; break;
        }
        return v;
    }
    void align() { if (out_.size() & 1) out_.push_back(std::byte{0}); }
public:
    // `magic` replaces "II*\0" / "MM\0*" (IIRO, IIRS and IIU\0 are the Olympus and Panasonic variants).
    explicit TiffWriter(bool little = true, std::string_view magic = {}) : little_(little) {
        out_ = buffer(magic.empty() ? (little ? "II*\0"sv : "MM\0*"sv) : magic);
        out_.resize(8);
    }
    // No TIFF header: a maker note whose offsets count from its own first byte.
    static TiffWriter note(bool little, std::string_view prefix) {
        TiffWriter w(little);
        w.out_ = buffer(prefix);
        return w;
    }
    [[nodiscard]] uint32_t here() const { return static_cast<uint32_t>(out_.size()); }
    [[nodiscard]] const Buffer& bytes() const { return out_; }   // what has been written (a maker note has no header to finish)
    uint32_t blob(Bytes data) {
        align();
        const auto at = here();
        pushBytes(out_, data);
        return at;
    }
    uint32_t ifd(std::vector<Tag> tags, uint32_t next = 0) {
        std::ranges::stable_sort(tags, {}, &Tag::id);
        align();
        const auto at = here();
        const size_t table = 2 + 12 * tags.size() + 4;
        Buffer entries, extra;
        for (const auto& t : tags) {
            const auto value = encode(t);
            number(entries, t.id, 2);
            number(entries, t.type, 2);
            number(entries, t.count.value_or(countOf(t)), 4);
            if (t.at) {
                number(entries, *t.at, 4);
            } else if (value.size() <= 4) {
                pushBytes(entries, value);
                entries.resize(entries.size() + 4 - value.size());
            } else {
                number(entries, at + table + extra.size(), 4);
                pushBytes(extra, value);
                if (extra.size() & 1) extra.push_back(std::byte{0});
            }
        }
        number(out_, tags.size(), 2);
        pushBytes(out_, entries);
        number(out_, next, 4);
        pushBytes(out_, extra);
        return at;
    }
    Buffer finish(uint32_t ifd0) {
        Buffer head;
        number(head, ifd0, 4);
        std::ranges::copy(head, out_.begin() + 4);
        return out_;
    }
};

// A TIFF whose IFD0 carries `tags` and the JPEG through JPEGInterchangeFormat; `more` directories may be chained.
inline Buffer tiffWithPreview(const Buffer& jpeg, bool little = true, std::vector<Tag> tags = {}) {
    TiffWriter w(little);
    const auto at = w.blob(jpeg);
    tags.push_back(longs(0x201, {at}));
    tags.push_back(longs(0x202, {jpeg.size()}));
    return w.finish(w.ifd(std::move(tags)));
}
inline Buffer orientationTiff(int orientation, bool little = true) {
    TiffWriter w(little);
    return w.finish(w.ifd({shorts(0x112, {static_cast<uint64_t>(orientation)})}));
}
// IFD0 with `main` tags, an EXIF directory with `exif` tags and (unless `jpeg` is empty) the preview in IFD0.
inline Buffer exifTiff(const Buffer& jpeg, std::vector<Tag> main, std::vector<Tag> exif, bool little = true) {
    TiffWriter w(little);
    if (!jpeg.empty()) {
        const auto at = w.blob(jpeg);
        main.push_back(longs(0x201, {at}));
        main.push_back(longs(0x202, {jpeg.size()}));
    }
    if (!exif.empty()) main.push_back(longs(0x8769, {w.ifd(std::move(exif))}));
    return w.finish(w.ifd(std::move(main)));
}
// The JPEG with an APP1 "Exif" block (a complete TIFF) right after SOI, as cameras write into their previews.
inline Buffer withExif(const Buffer& jpeg, const Buffer& tiff) {
    Buffer segment = buffer("Exif\0\0"sv);
    pushBytes(segment, tiff);
    Buffer out(jpeg.begin(), jpeg.begin() + 2);
    out.push_back(std::byte{0xFF});
    out.push_back(std::byte{0xE1});
    pushNumber(out, segment.size() + 2, 2, false);
    pushBytes(out, segment);
    out.insert(out.end(), jpeg.begin() + 2, jpeg.end());
    return out;
}
// Directories of a typical camera file: a main JPEG in IFD0 (strips, old-style JPEG), two SubIFDs (the second one
// with new-style JPEG strips) and a thumbnail in IFD1. The four previews differ in size and gray level.
struct Ladder {
    static constexpr UINT mainSide = 1000, subSide = 480, bigSide = 1200, thumbSide = 160;
    static constexpr BYTE mainGray = 220, subGray = 90, bigGray = 160, thumbGray = 40;
};
inline Buffer ladderTiff(bool little) {
    using L = Ladder;
    const auto& thumb = gray(L::thumbSide, L::thumbSide * 3 / 4, L::thumbGray);
    const auto& sub = gray(L::subSide, L::subSide * 3 / 4, L::subGray);
    const auto& big = gray(L::bigSide, L::bigSide * 3 / 4, L::bigGray);
    const auto& main = gray(L::mainSide, L::mainSide * 3 / 4, L::mainGray);
    TiffWriter w(little);
    const auto thumbAt = w.blob(thumb), subAt = w.blob(sub), bigAt = w.blob(big), mainAt = w.blob(main);
    const auto ifd1 = w.ifd({longs(0x201, {thumbAt}), longs(0x202, {thumb.size()}), shorts(0x103, {6})});
    const auto subA = w.ifd({longs(0xFE, {1}), longs(0x201, {subAt}), longs(0x202, {sub.size()})});
    const auto subB = w.ifd({longs(0xFE, {1}), shorts(0x103, {7}), longs(0x111, {bigAt}), longs(0x117, {big.size()})});
    const auto ifd0 = w.ifd({ascii(0x10F, "Canon"), ascii(0x110, "Canon EOS 40D"), shorts(0x103, {6}), longs(0x111, {mainAt}),
                             longs(0x117, {main.size()}), longs(0x14A, {subA, subB})}, ifd1);
    return w.finish(ifd0);
}

// ---- Vendor containers ----------------------------------------------------------------------------------------
// Fujifilm RAF: a big-endian header that points at the camera JPEG.
inline Buffer rafFile(const Buffer& jpeg, std::string_view model = "X-T4", uint32_t jpegAt = 0x200) {
    Buffer f(jpegAt, std::byte{0});
    const auto set = [&](size_t at, std::string_view s) { std::memcpy(f.data() + at, s.data(), s.size()); };
    set(0, "FUJIFILMCCD-RAW 0201FF129502"sv);
    set(28, model);
    set(60, "0100"sv);
    putBE(f, 84, jpegAt);
    putBE(f, 88, jpeg.size());
    pushBytes(f, jpeg);
    f.resize(f.size() + 4096);
    return f;
}

// Canon CR3: ISO base media boxes.
inline Buffer box(std::string_view type, const Buffer& body) {
    Buffer b;
    pushNumber(b, 8 + body.size(), 4, false);
    pushBytes(b, bytes(type));
    pushBytes(b, body);
    return b;
}
inline constexpr std::array<uint8_t, 16> canonUuid{0x85, 0xc0, 0xb6, 0x87, 0x82, 0x0f, 0x11, 0xe0,
                                                   0x81, 0x11, 0xf4, 0xce, 0x46, 0x2b, 0x6a, 0x48};
inline constexpr std::array<uint8_t, 16> previewUuid{0xea, 0xf4, 0x2b, 0x5e, 0x1c, 0x98, 0x4b, 0x88,
                                                     0xb9, 0xfb, 0xb7, 0xdc, 0x40, 0x6e, 0x4d, 0x16};
inline Buffer uuidBox(const std::array<uint8_t, 16>& id, const Buffer& body) {
    Buffer payload;
    for (const auto c : id) payload.push_back(static_cast<std::byte>(c));
    pushBytes(payload, body);
    return box("uuid", payload);
}
struct Cr3 {
    Buffer thumbnail, preview;   // JPEGs of the THMB box and of the PRVW box; empty = no such box
    Buffer cmt1, cmt2, cmt3;     // TIFF blocks: camera, EXIF and Canon maker note; empty = no such box
    UINT thumbnailSide = 160, previewSide = 1620;
};
inline Buffer cr3File(const Cr3& parts) {
    Buffer ftyp;
    pushBytes(ftyp, bytes("crx "sv));
    pushNumber(ftyp, 1, 4, false);
    pushBytes(ftyp, bytes("crx isom"sv));
    Buffer canon = box("CNCV", buffer("CanonCR3_001/00.09.00/00.00.00"sv));
    if (!parts.cmt1.empty()) pushBytes(canon, box("CMT1", parts.cmt1));
    if (!parts.cmt2.empty()) pushBytes(canon, box("CMT2", parts.cmt2));
    if (!parts.cmt3.empty()) pushBytes(canon, box("CMT3", parts.cmt3));
    if (!parts.thumbnail.empty()) {
        Buffer thmb;   // version, width, height, JPEG size, reserved, JPEG
        pushNumber(thmb, 0, 4, false);
        pushNumber(thmb, parts.thumbnailSide, 2, false);
        pushNumber(thmb, parts.thumbnailSide * 3 / 4, 2, false);
        pushNumber(thmb, parts.thumbnail.size(), 4, false);
        pushNumber(thmb, 1, 4, false);
        pushBytes(thmb, parts.thumbnail);
        pushBytes(canon, box("THMB", thmb));
    }
    Buffer out = box("ftyp", ftyp);
    pushBytes(out, box("moov", uuidBox(canonUuid, canon)));
    if (!parts.preview.empty()) {
        Buffer prvw;   // version, 1, width, height, 1, JPEG size, JPEG
        pushNumber(prvw, 0, 4, false);
        pushNumber(prvw, 1, 2, false);
        pushNumber(prvw, parts.previewSide, 2, false);
        pushNumber(prvw, parts.previewSide * 2 / 3, 2, false);
        pushNumber(prvw, 1, 2, false);
        pushNumber(prvw, parts.preview.size(), 4, false);
        pushBytes(prvw, parts.preview);
        Buffer body;
        pushNumber(body, 0, 4, false);
        pushNumber(body, 1, 4, false);
        pushBytes(body, box("PRVW", prvw));
        pushBytes(out, uuidBox(previewUuid, body));
    }
    pushBytes(out, box("mdat", Buffer(4096)));
    return out;
}

// Canon CRW (CIFF): heap records, the table at the end of each block.
struct Record {
    unsigned code{};
    Buffer data;
};
inline Buffer ciffBlock(const std::vector<Record>& records) {
    Buffer b;
    std::vector<uint32_t> offsets;
    for (const auto& r : records) {
        offsets.push_back(static_cast<uint32_t>(b.size()));
        pushBytes(b, r.data);
        if (b.size() & 1) b.push_back(std::byte{0});
    }
    const auto table = static_cast<uint32_t>(b.size());
    pushNumber(b, records.size(), 2, true);
    for (size_t i = 0; i < records.size(); ++i) {
        pushNumber(b, records[i].code, 2, true);
        pushNumber(b, records[i].data.size(), 4, true);
        pushNumber(b, offsets[i], 4, true);
    }
    pushNumber(b, table, 4, true);
    return b;
}
inline Buffer crwFile(const std::vector<Record>& records) {
    Buffer f = buffer("II"sv);
    pushNumber(f, 26, 4, true);
    pushBytes(f, bytes("HEAPCCDR"sv));
    pushNumber(f, 0x00010002, 4, true);
    f.resize(26);
    pushBytes(f, ciffBlock(records));
    return f;
}

// Minolta MRW: big-endian blocks; TTW is a complete TIFF.
inline Buffer mrwFile(UINT width, UINT height, const Buffer& ttw) {
    const auto block = [](std::string_view tag, const Buffer& body) {
        Buffer b{std::byte{0}};
        pushBytes(b, bytes(tag));
        pushNumber(b, body.size(), 4, false);
        pushBytes(b, body);
        return b;
    };
    Buffer prd(24);   // version, sensor size, image size
    std::memcpy(prd.data(), "27730001", 8);
    putBE(prd, 8, height, 2);
    putBE(prd, 10, width, 2);
    putBE(prd, 12, height, 2);
    putBE(prd, 14, width, 2);
    Buffer blocks = block("PRD", prd);
    pushBytes(blocks, block("TTW", ttw));
    pushBytes(blocks, block("WBG", Buffer(12)));
    pushBytes(blocks, block("RIF", Buffer(8)));
    Buffer f = buffer("\0MRM"sv);
    pushNumber(f, blocks.size(), 4, false);
    pushBytes(f, blocks);
    f.resize(f.size() + 4096);
    return f;
}

// Sigma/Foveon X3F: little endian, the section directory at the end.
struct X3fImage {
    uint32_t format{}, cols{}, rows{}, rowSize{};
    Buffer data;
    uint32_t type = 2;   // 2 = processed image, 1 = raw
    std::string_view section = "IMA2";
};
inline Buffer x3fProperties(const std::vector<std::pair<std::string, std::string>>& properties) {
    Buffer text;   // UTF-16LE, NUL terminated
    std::vector<std::pair<uint32_t, uint32_t>> at;
    const auto add = [&](const std::string& s) {
        const auto unit = static_cast<uint32_t>(text.size() / 2);
        for (const char c : s) pushNumber(text, static_cast<unsigned char>(c), 2, true);
        pushNumber(text, 0, 2, true);
        return unit;
    };
    for (const auto& [name, value] : properties) {
        const auto n = add(name);
        at.emplace_back(n, add(value));
    }
    Buffer b = buffer("SECp"sv);
    pushNumber(b, 0x00020000, 4, true);
    pushNumber(b, properties.size(), 4, true);
    pushNumber(b, 0, 4, true);
    pushNumber(b, 0, 4, true);
    pushNumber(b, text.size() / 2, 4, true);
    for (const auto& [n, v] : at) {
        pushNumber(b, n, 4, true);
        pushNumber(b, v, 4, true);
    }
    pushBytes(b, text);
    return b;
}
inline Buffer x3fFile(UINT cols, UINT rows, UINT rotation, const std::vector<X3fImage>& images, const Buffer& properties = {}) {
    Buffer f(40);
    std::memcpy(f.data(), "FOVb", 4);
    put(f, 4, 0x00020003);
    put(f, 28, cols);
    put(f, 32, rows);
    put(f, 36, rotation);
    struct Entry {
        uint32_t offset, length;
        std::string_view type;
    };
    std::vector<Entry> directory;
    for (const auto& image : images) {
        Buffer s = buffer("SECi"sv);
        pushNumber(s, 0x00020000, 4, true);
        pushNumber(s, image.type, 4, true);
        pushNumber(s, image.format, 4, true);
        pushNumber(s, image.cols, 4, true);
        pushNumber(s, image.rows, 4, true);
        pushNumber(s, image.rowSize, 4, true);
        pushBytes(s, image.data);
        directory.push_back({static_cast<uint32_t>(f.size()), static_cast<uint32_t>(s.size()), image.section});
        pushBytes(f, s);
    }
    if (!properties.empty()) {
        directory.push_back({static_cast<uint32_t>(f.size()), static_cast<uint32_t>(properties.size()), "PROP"});
        pushBytes(f, properties);
    }
    const auto at = static_cast<uint32_t>(f.size());
    pushBytes(f, bytes("SECd"sv));
    pushNumber(f, 0x00020000, 4, true);
    pushNumber(f, directory.size(), 4, true);
    for (const auto& e : directory) {
        pushNumber(f, e.offset, 4, true);
        pushNumber(f, e.length, 4, true);
        pushBytes(f, bytes(e.type));
    }
    pushNumber(f, at, 4, true);
    return f;
}

// ---- Helpers for the assertions -----------------------------------------------------------------------------
// The test binary does not see the CMake option, so optional extensions are detected at run time.
inline bool registered(std::string_view ext) { return HandlerRegistry{}.lookup(ext) != nullptr; }
inline std::vector<std::string> rawExtensions() {
    std::vector<std::string> all{".cr2", ".cr3", ".nef", ".arw", ".dng", ".raf", ".rw2", ".orf", ".pef", ".srw"};
    for (const auto ext : groups::rawExtra)
        if (registered(ext)) all.emplace_back(ext);
    return all;
}
// What the container walkers alone find (no scanner, nothing validated): previews are where the structure says.
struct Walked {
    raw::Format format{};
    raw::Meta meta;
    std::vector<raw::Candidate> found;
    [[nodiscard]] bool has(uint64_t offset) const {
        return std::ranges::any_of(found, [&](const raw::Candidate& c) { return c.offset == offset; });
    }
};
inline Walked walk(const Buffer& file) {
    Walked w;
    w.format = raw::detect(file);
    raw::Source src{Bytes(file)};
    raw::walkContainer(w.format, src, w.meta, w.found);
    return w;
}
// Where `part` sits in `file` (the fixtures' JPEGs are distinct enough to be found by content).
inline uint64_t offsetOf(const Buffer& file, const Buffer& part) {
    const auto hit = std::ranges::search(file, part);
    return hit.empty() ? UINT64_MAX : static_cast<uint64_t>(hit.begin() - file.begin());
}
inline Buffer joined(Buffer file, const Buffer& tail) {
    pushBytes(file, tail);
    return file;
}
inline Properties props(const Document& d) { return take(d.handler->read_properties(d)); }
inline Bitmap thumb(const Document& d, UINT side) { return take(d.handler->render_thumbnail(d, side)); }
inline std::wstring detail(const Properties& p, std::wstring_view label) {
    for (const auto& [key, value] : p.details)
        if (key == label) return value;
    return {};
}
// Green channel of the centre pixel: solid fixtures are gray, so it tells which preview was decoded.
inline int level(const Bitmap& image) { return pixel(image, image.width / 2, image.height / 2)[1]; }
inline bool within(int value, int expected, int tolerance = 8) { return std::abs(value - expected) <= tolerance; }
// The thumbnail for `side` is `width` wide (previews are never enlarged) and has this gray level.
inline bool shows(const Document& d, UINT side, UINT width, BYTE expected) {
    const auto image = thumb(d, side);
    return image.width == width && within(level(image), expected, 6);
}
// Optional extensions (not built with the extra codecs) are skipped with a note.
inline bool needs(std::string_view ext) {
    if (registered(ext)) return true;
    std::cout << "  skipped: " << ext << " is not registered in this build\n";
    return false;
}
}
