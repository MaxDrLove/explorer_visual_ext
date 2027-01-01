#pragma once
#include "ps_preview.h"
#include "t_raw_fixtures.h"

// In-memory PostScript-family files for the tests: DSC text, hex-encoded EPSI bitmaps, XMP packets with JPEG thumbnails,
// DOS EPS containers, Illustrator's PDF wrapper and a little placeable Windows metafile. Nothing here touches the disk.
namespace psfx {
using namespace rawfx;

// A check inside a loop that names the failing case.
inline void expect(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

// Lines joined with one of the three line endings that PostScript files use.
inline std::string lines(std::initializer_list<std::string_view> list, std::string_view eol = "\n") {
    std::string text;
    for (const auto line : list) {
        text += line;
        text += eol;
    }
    return text;
}

// Standard base64; `wrap` > 0 breaks the text every `wrap` characters with `separator`.
inline std::string base64(Bytes data, size_t wrap = 0, std::string_view separator = "\n") {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string text;
    size_t column = 0;
    const auto put = [&](char c) {
        if (wrap && column == wrap) {
            text += separator;
            column = 0;
        }
        text += c;
        ++column;
    };
    for (size_t i = 0; i < data.size(); i += 3) {
        const auto at = [&](size_t k) { return i + k < data.size() ? std::to_integer<uint32_t>(data[i + k]) : 0u; };
        const uint32_t n = at(0) << 16 | at(1) << 8 | at(2);
        put(alphabet[n >> 18 & 63]);
        put(alphabet[n >> 12 & 63]);
        put(i + 1 < data.size() ? alphabet[n >> 6 & 63] : '=');
        put(i + 2 < data.size() ? alphabet[n & 63] : '=');
    }
    return text;
}

// The metadata packet of an Illustrator or Photoshop file. `title` and `creator` are XML text (already escaped);
// `images` are the contents of the <xmpGImg:image> elements.
struct Xmp {
    std::string title, creator, created;
    std::vector<std::string> images;
    bool attributes = false;   // title, creator and date as attributes of rdf:Description (the compact RDF form)
};
inline std::string xmpPacket(const Xmp& x) {
    std::string t =
        "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"Adobe XMP Core 5.6-c111\">\n"
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        "<rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" "
        "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:xmpGImg=\"http://ns.adobe.com/xap/1.0/g/img/\"";
    if (x.attributes) {
        if (!x.title.empty()) t += " dc:title=\"" + x.title + "\"";
        if (!x.creator.empty()) t += " xmp:CreatorTool=\"" + x.creator + "\"";
        if (!x.created.empty()) t += " xmp:CreateDate=\"" + x.created + "\"";
    }
    t += ">\n";
    if (!x.attributes) {
        if (!x.title.empty())
            t += "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">" + x.title + "</rdf:li></rdf:Alt></dc:title>\n";
        if (!x.creator.empty()) t += "<xmp:CreatorTool>" + x.creator + "</xmp:CreatorTool>\n";
        if (!x.created.empty()) t += "<xmp:CreateDate>" + x.created + "</xmp:CreateDate>\n";
    }
    if (!x.images.empty()) {
        t += "<xmp:Thumbnails><rdf:Alt>";
        for (const auto& image : x.images)
            t += "<rdf:li rdf:parseType=\"Resource\"><xmpGImg:width>256</xmpGImg:width><xmpGImg:height>128</xmpGImg:height>"
                 "<xmpGImg:format>JPEG</xmpGImg:format><xmpGImg:image>" + image + "</xmpGImg:image></rdf:li>";
        t += "</rdf:Alt></xmp:Thumbnails>\n";
    }
    t += "</rdf:Description>\n</rdf:RDF>\n</x:xmpmeta>\n<?xpacket end=\"w\"?>";
    return t;
}
// A thumbnail element as Adobe writes it: base64 wrapped at 76 columns with a character reference for the line break.
inline std::string thumbnailText(const Buffer& jpeg) { return base64(jpeg, 76, "&#xA;"); }

// `depth`-bit samples, most significant bit first, every row padded to whole bytes; value(x, y) < 2^depth.
inline Buffer packRows(UINT w, UINT h, UINT depth, auto&& value) {
    const size_t rowBytes = (size_t(w) * depth + 7) / 8;
    Buffer rows(rowBytes * h);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            const size_t bit = size_t(x) * depth;
            rows[y * rowBytes + bit / 8] |= static_cast<std::byte>(unsigned(value(x, y)) << (8 - depth - bit % 8));
        }
    return rows;
}
// "%%BeginPreview: w h depth lines" with the rows as %-prefixed hexadecimal lines of `perLine` bytes.
inline std::string epsiSection(UINT w, UINT h, UINT depth, const Buffer& rows, size_t perLine = 16, std::string_view eol = "\n") {
    const size_t count = (rows.size() + perLine - 1) / perLine;
    std::string text = std::format("%%BeginPreview: {} {} {} {}", w, h, depth, count);
    text += eol;
    for (size_t at = 0; at < rows.size(); at += perLine) {
        text += '%';
        for (size_t i = at; i < std::min(rows.size(), at + perLine); ++i) text += std::format("{:02X}", std::to_integer<unsigned>(rows[i]));
        text += eol;
    }
    text += "%%EndPreview";
    text += eol;
    return text;
}

// A small, plain EPS program: a header with the given comment lines, then a body that draws nothing.
inline std::string epsProgram(std::initializer_list<std::string_view> header, std::string_view body = {}) {
    std::string text = lines({"%!PS-Adobe-3.0 EPSF-3.0"});
    text += lines(header);
    text += "%%EndComments\n";
    text += body;
    text += "%%BeginProlog\n%%EndProlog\n/Helvetica findfont 12 scalefont setfont\nshowpage\n%%Trailer\n%%EOF\n";
    return text;
}

// DOS EPS: the 30-byte header, then the PostScript, the WMF and the TIFF (or the previews first).
inline Buffer dosEps(const std::string& program, const Buffer& wmf = {}, const Buffer& tiff = {}, bool previewsFirst = false) {
    Buffer file(30);
    const auto add = [&](const Buffer& part, size_t field) {
        if (part.empty()) return;
        put(file, field, file.size());
        put(file, field + 4, part.size());
        pushBytes(file, part);
    };
    if (previewsFirst) {
        add(wmf, 12);
        add(tiff, 20);
        add(buffer(program), 4);
    } else {
        add(buffer(program), 4);
        add(wmf, 12);
        add(tiff, 20);
    }
    put(file, 0, 0xC6D3D0C5);
    put(file, 28, 0xFFFF, 2);
    return file;
}

// A TIFF from the WIC encoder: red left half, blue right half.
inline Buffer wicTiff(UINT w, UINT h) {
    return encodeImage(GUID_ContainerFormatTiff, w, h, [&](UINT x, UINT) {
        return x < w / 2 ? std::array<BYTE, 3>{220, 30, 30} : std::array<BYTE, 3>{30, 30, 220};
    });
}
// An uncompressed 8-bit gray TIFF written by hand, to choose the byte order and the type of the size fields.
inline Buffer grayTiff(UINT w, UINT h, bool little, bool shortSizes, BYTE level, unsigned compression = 1) {
    TiffWriter t(little);
    const Buffer pixels(size_t(w) * h, static_cast<std::byte>(level));
    const auto at = t.blob(pixels);
    const auto size = [&](unsigned id, UINT v) { return shortSizes ? shorts(id, {v}) : longs(id, {v}); };
    const auto ifd = t.ifd({size(0x100, w), size(0x101, h), shorts(0x102, {8}), shorts(0x103, {compression}), shorts(0x106, {1}),
                            longs(0x111, {at}), shorts(0x115, {1}), shorts(0x116, {h}), longs(0x117, {pixels.size()})});
    return t.finish(ifd);
}

struct MetaRect {
    int left, top, right, bottom;
};
// A placeable Windows metafile whose picture is `frame` logical units at `inch` units per inch, with one filled rectangle
// (no outline) in `colorRef` (0x00BBGGRR) at `paint`; `noise` records that change nothing can be added in front of it.
inline Buffer placeableWmf(MetaRect frame, unsigned inch, MetaRect paint, uint32_t colorRef, size_t noise = 0) {
    Buffer body;
    const auto word = [&](uint32_t v) { pushNumber(body, v, 2, true); };
    const auto record = [&](unsigned function, std::initializer_list<uint32_t> params) {
        pushNumber(body, 3 + params.size(), 4, true);
        word(function);
        for (const auto p : params) word(p);
    };
    const auto u = [](int v) { return static_cast<uint32_t>(v); };
    record(0x0103, {8});                                                                  // SETMAPMODE: MM_ANISOTROPIC
    record(0x020B, {u(frame.top), u(frame.left)});                                        // SETWINDOWORG (y, x)
    record(0x020C, {u(frame.bottom - frame.top), u(frame.right - frame.left)});           // SETWINDOWEXT (cy, cx)
    for (size_t i = 0; i < noise; ++i) record(0x001E, {});                                // SAVEDC
    record(0x02FA, {5, 0, 0, 0, 0});                                                      // CREATEPENINDIRECT: PS_NULL
    record(0x02FC, {0, colorRef & 0xFFFF, colorRef >> 16, 0});                            // CREATEBRUSHINDIRECT: solid
    record(0x012D, {0});                                                                  // SELECTOBJECT: the pen
    record(0x012D, {1});                                                                  // SELECTOBJECT: the brush
    record(0x041B, {u(paint.bottom), u(paint.right), u(paint.top), u(paint.left)});      // RECTANGLE
    record(0x0000, {});                                                                   // EOF

    Buffer file;
    pushNumber(file, 0x9AC6CDD7, 4, true);
    pushNumber(file, 0, 2, true);
    for (const int v : {frame.left, frame.top, frame.right, frame.bottom}) pushNumber(file, u(v), 2, true);
    pushNumber(file, inch, 2, true);
    pushNumber(file, 0, 4, true);
    unsigned checksum = 0;
    for (size_t i = 0; i < 20; i += 2)
        checksum ^= std::to_integer<unsigned>(file[i]) | std::to_integer<unsigned>(file[i + 1]) << 8;
    pushNumber(file, checksum, 2, true);

    pushNumber(file, 1, 2, true);                    // type: in memory
    pushNumber(file, 9, 2, true);                    // header size in words
    pushNumber(file, 0x0300, 2, true);               // version
    pushNumber(file, (18 + body.size()) / 2, 4, true);
    pushNumber(file, 2, 2, true);                    // objects
    pushNumber(file, 8, 4, true);                    // largest record in words
    pushNumber(file, 0, 2, true);
    pushBytes(file, body);
    return file;
}

// An Illustrator file of the PDF-compatible kind: the PostScript program and the XMP packet live inside PDF streams.
inline std::string illustratorPdf(std::string_view program, std::string_view xmp) {
    std::string text = "%PDF-1.5\n%\xE2\xE3\xCF\xD3\n1 0 obj\n<</Type/Catalog/Metadata 2 0 R>>\nendobj\n2 0 obj\n"
                       "<</Type/Metadata/Subtype/XML/Length " + std::to_string(xmp.size()) + ">>\nstream\n";
    text += xmp;
    text += "\nendstream\nendobj\n3 0 obj\n<</Length " + std::to_string(program.size()) + ">>\nstream\n";
    text += program;
    text += "\nendstream\nendobj\ntrailer\n<</Root 1 0 R>>\n%%EOF\n";
    return text;
}

// What `ps::analyze` finds in a file, without the handler in between.
inline ps::Layout analyzed(const Buffer& file) {
    raw::Source src{Bytes(file)};
    return ps::analyze(src, Bytes(file).first(std::min<size_t>(file.size(), 64 * 1024)));
}
inline ps::Layout analyzed(std::string_view text) { return analyzed(buffer(text)); }

// The `.eps` / `.ai` handlers exist only in builds with the extra codecs, which the test binary cannot see.
inline bool postScriptBuilt() { return needs(".eps"); }
}
