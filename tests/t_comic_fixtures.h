#pragma once
#include "t_packed_blobs.h"
#include "t_packed_fixtures.h"

// Shared by the comic tests: page images of known colours, ComicInfo.xml documents and helpers that read the cover
// back from the rendered thumbnail and preview. The comic handler belongs to ENABLE_EBOOK, a private definition of the
// core library that the tests do not see, so every test asks the registry at run time whether the handler is there.
namespace tests::comicfx {
using namespace eve;
using namespace tests::packedfx;

struct Colour {
    int r, g, b;
};
inline constexpr Colour red{220, 30, 30}, green{30, 200, 60}, blue{20, 40, 230};   // the pages of the cb7 blobs

inline bool available() { return HandlerRegistry{}.lookup(".cbz") != nullptr; }
inline UINT rgb(Colour c) { return static_cast<UINT>((c.r << 16) | (c.g << 8) | c.b); }
inline Buffer page(Colour c, UINT w = 40, UINT h = 60) { return solidPng(w, h, rgb(c)); }
inline std::string asText(const Buffer& data) { return std::string(chars(data)); }

using Entries = std::vector<std::pair<std::string, Buffer>>;
// Three pages stored out of reading order: the cover is "Page 1", then "Page 2", and "Page 10" comes last.
inline Entries threePages() { return {{"Page 10.png", page(blue)}, {"Page 2.png", page(green)}, {"Page 1.png", page(red)}}; }
inline uint64_t sizeOf(const Entries& entries) {
    uint64_t total = 0;
    for (const auto& [name, data] : entries) total += data.size();
    return total;
}

struct Info {
    std::string series, number, title, writer, publisher, year, genre, summary;
};
// The values are written as they are, so a test can pass entities or CDATA; `more` is appended inside the root.
inline std::string comicInfo(const Info& info, std::string_view more = {}) {
    std::string xml = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<ComicInfo xmlns:xsd=\"http://www.w3.org/2001/XMLSchema\">\n";
    const auto add = [&](std::string_view tag, const std::string& value) {
        if (!value.empty()) xml += std::format("  <{0}>{1}</{0}>\n", tag, value);
    };
    add("Title", info.title);
    add("Series", info.series);
    add("Number", info.number);
    add("Year", info.year);
    add("Writer", info.writer);
    add("Publisher", info.publisher);
    add("Genre", info.genre);
    add("Summary", info.summary);
    xml += more;
    return xml + "</ComicInfo>\n";
}
inline Info standardInfo() {
    return {.series = "Space Rangers", .number = "12", .title = "The Final Frontier", .writer = "Ada Lovelace",
            .publisher = "Boom Studios", .year = "2016", .genre = "Adventure", .summary = "Rangers meet the stars."};
}
// The pages plus a ComicInfo.xml.
inline Entries withInfo(std::string_view xml, Entries pages = threePages()) {
    pages.emplace_back("ComicInfo.xml", buffer(xml));
    return pages;
}
// What standardInfo() must read back as.
inline void expectStandardInfo(const Properties& properties) {
    CHECK(detail(properties, L"Series") == L"Space Rangers" && detail(properties, L"Number") == L"12");
    CHECK(detail(properties, L"Title") == L"The Final Frontier" && detail(properties, L"Writer") == L"Ada Lovelace");
    CHECK(detail(properties, L"Publisher") == L"Boom Studios" && detail(properties, L"Year") == L"2016");
    CHECK(detail(properties, L"Genre") == L"Adventure" && detail(properties, L"Summary") == L"Rangers meet the stars.");
}
inline std::vector<std::wstring> labels(const Properties& properties) {
    std::vector<std::wstring> out;
    for (const auto& [label, value] : properties.details) out.push_back(label);
    return out;
}

// A comic as the outside world sees it: its properties and the two renders.
struct Shown {
    Properties properties;
    Bitmap thumbnail, preview;
};
inline Shown shownOf(Document& doc) {
    Shown shown{take(doc.handler->read_properties(doc)), take(doc.handler->render_thumbnail(doc, 96)),
                take(doc.handler->render_preview(doc, 400))};
    validate(shown.thumbnail, 96);
    validate(shown.preview, 400);
    return shown;
}
inline Shown show(std::string ext, Bytes data, bool french = false) {
    auto doc = french ? openFrench(std::move(ext), data) : openEnglish(std::move(ext), data);
    return shownOf(doc);
}
// The same through a stream of the caller's, which can count what is asked of it.
inline Shown show(std::string ext, std::shared_ptr<IByteStream> stream) {
    auto doc = take(HandlerRegistry{}.open(std::move(ext), std::move(stream)));
    doc.language = take(Language::parse("en"));
    return shownOf(doc);
}
inline Properties props(std::string ext, Bytes data, bool french = false) {
    auto doc = french ? openFrench(std::move(ext), data) : openEnglish(std::move(ext), data);
    return take(doc.handler->read_properties(doc));
}
// The pages the handler counts, or 0 when it refuses the bytes.
inline size_t pageCount(const std::string& ext, Bytes data) {
    auto stream = IByteStream::fromMemory(data);
    if (!stream) return 0;
    auto doc = HandlerRegistry{}.open(ext, *stream);
    if (!doc) return 0;
    const auto properties = doc->handler->read_properties(*doc);
    return properties ? properties->files : 0;
}
inline bool isColour(const Bitmap& image, UINT x, UINT y, Colour c, int tolerance = 3) {
    const auto p = pixel(image, x, y);
    return p[3] == 255 && std::abs(p[2] - c.r) <= tolerance && std::abs(p[1] - c.g) <= tolerance &&
           std::abs(p[0] - c.b) <= tolerance;
}
// The thumbnail is the cover scaled to fit, so the cover colour sits in its centre.
inline bool coverIs(const Shown& shown, Colour c, int tolerance = 3) {
    return isColour(shown.thumbnail, shown.thumbnail.width / 2, shown.thumbnail.height / 2, c, tolerance);
}
inline size_t countColour(const Bitmap& image, Colour c, int tolerance = 3) {
    size_t n = 0;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x) n += isColour(image, x, y, c, tolerance);
    return n;
}

// Opens, reads and renders whatever it can: failing is fine, crashing or hanging is not.
inline void exercise(const std::string& ext, Bytes data, bool render = true) {
    auto stream = IByteStream::fromMemory(data);
    if (!stream) return;
    auto doc = HandlerRegistry{}.open(ext, *stream);
    if (!doc) return;
    const Stopwatch watch{};
    (void)doc->handler->read_properties(*doc);
    if (render) {
        (void)doc->handler->render_thumbnail(*doc, 64);
        (void)doc->handler->render_preview(*doc, 128);
    }
    CHECK(watch.ms() < 3000);
}
// Every length from the start of the file, then every `step`-th one. Rendering costs about ten milliseconds a cut, so
// only the lengths that are a multiple of sixteen (and the whole file) are rendered.
inline void exerciseCuts(const std::string& ext, Bytes whole, size_t dense = 700, size_t step = 13) {
    for (size_t length = 1; length <= whole.size(); length += length < dense ? 1 : step)
        exercise(ext, whole.first(length), length % 16 == 0);
    exercise(ext, whole);
}
}
