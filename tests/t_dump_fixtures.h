#pragma once
#include "dump_draw.h"
#include "harness.h"
#include <atomic>

// Fixtures of the DataDumpHandler tests: byte builders, streams that misbehave, hand-made binary reports and the few
// pixel helpers the page tests share. Everything lives in tests::dumpfx, used as `fx::`.
namespace tests::dumpfx {
using namespace eve;
using namespace std::literals;

// ---- Bytes --------------------------------------------------------------------------------------------------------
// Pseudo-random bytes: the same seed gives the same bytes, and their entropy is close to 8 bits per byte.
inline Buffer noise(size_t count, uint32_t seed = 1) {
    Buffer out(count);
    uint32_t state = seed * 2654435761u + 12345u;
    for (auto& b : out) {
        state = state * 1664525u + 1013904223u;
        b = static_cast<std::byte>(state >> 24);
    }
    return out;
}
// `values` as bytes, padded with zeros up to `total`.
inline Buffer raw(std::initializer_list<int> values, size_t total = 0) {
    Buffer out;
    for (const int v : values) out.push_back(static_cast<std::byte>(v));
    if (out.size() < total) out.resize(total);
    return out;
}
// A sequence of ASCII and zeros: `magic` at `at`, the rest zero, `total` bytes long.
inline Buffer stamped(std::string_view magic, size_t at, size_t total) {
    Buffer out(std::max(total, at + magic.size()));
    std::memcpy(out.data() + at, magic.data(), magic.size());
    return out;
}
inline Buffer ramp(size_t count) {   // byte i holds i % 256
    Buffer out(count);
    for (size_t i = 0; i < count; ++i) out[i] = static_cast<std::byte>(i & 255);
    return out;
}
inline Buffer prose(size_t length) {
    static constexpr std::string_view sentence =
        "The quick brown fox jumps over the lazy dog while the band plays an old tune by the river. ";
    std::string text;
    while (text.size() < length) text += sentence;
    text.resize(length);
    return buffer(text);
}
inline Buffer peImage(bool dll, size_t size = 1024) {
    auto out = noise(size, dll ? 11 : 12);
    out.at(0) = std::byte{'M'};
    out.at(1) = std::byte{'Z'};
    put(out, 0x3c, 0x80);
    put(out, 0x80, 0x00004550);                      // "PE\0\0"
    put(out, 0x80 + 22, dll ? 0x2102 : 0x0102, 2);   // characteristics: bit 0x2000 is the DLL flag
    return out;
}
inline Buffer eotFont(size_t size = 512) {
    auto out = noise(size, 5);
    put(out, 0, size);             // EOTSize
    put(out, 4, size - 120);       // FontDataSize
    put(out, 8, 0x00020001);       // version 2.1
    put(out, 34, 0x504C, 2);       // the magic number "LP"
    return out;
}

// ---- Streams ------------------------------------------------------------------------------------------------------
// A file that only exists as a rule (every byte is a hash of its offset), so a 5 GB "file" costs nothing until it is read.
class Endless final : public IByteStream {
    uint64_t size_;

public:
    mutable std::atomic<uint64_t> requested{0}, highest{0};
    mutable std::atomic<size_t> reads{0};
    explicit Endless(uint64_t size) : size_(size) {}
    static std::byte at(uint64_t offset) noexcept {
        return static_cast<std::byte>(((offset + 7) * 0x9e3779b97f4a7c15ull) >> 56);
    }
    uint64_t size() const override { return size_; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > size_ || length > size_ - offset) return fail("Read outside the stream", E_INVALIDARG);
        ++reads;
        requested += length;
        highest = std::max<uint64_t>(highest.load(), offset + length);
        Buffer out(length);
        for (size_t i = 0; i < length; ++i) out[i] = at(offset + i);
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};

// A stream whose first `allowed` reads work (the registry's prefix read is one) and which then misbehaves.
class Hostile final : public IByteStream {
public:
    enum class Mode { fails, throws, shortens, empties };
    Hostile(uint64_t size, Mode mode, size_t allowed = 1) : size_(size), mode_(mode), allowed_(allowed) {}
    uint64_t size() const override { return size_; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > size_ || length > size_ - offset) return fail("Read outside the stream", E_INVALIDARG);
        Buffer out(length);
        for (size_t i = 0; i < length; ++i) out[i] = Endless::at(offset + i);
        if (reads_++ < allowed_) return out;
        switch (mode_) {
        case Mode::fails: return fail("Read error", E_FAIL);
        case Mode::throws: throw std::runtime_error("The disk vanished");
        case Mode::shortens: out.resize(length / 2); return out;
        case Mode::empties: return Buffer{};
        }
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }

private:
    uint64_t size_;
    Mode mode_;
    size_t allowed_;
    mutable std::atomic<size_t> reads_{0};
};

// ---- Documents ----------------------------------------------------------------------------------------------------
// The Preview pane most tests draw in.
inline constexpr Viewport pane{760, 900, 96};
inline Language english() { return take(Language::parse("en")); }
inline Language french() { return take(Language::parse("fr")); }
// A file of no bytes, which IByteStream::fromMemory refuses to make.
inline Document emptyFile(std::string extension = ".bin", std::string_view language = "en") {
    auto doc = take(HandlerRegistry{}.open(std::move(extension), std::make_shared<Endless>(0)));
    doc.language = take(Language::parse(language));
    return doc;
}
// `content` opened as `extension`, with the profile made by hand: the handler sees `report` as what the inspectors found
// (nothing when empty), whatever the real inspectors would say, and the content as binary data, whatever it is. `view` is
// the pane it is drawn in.
inline Document reported(Bytes content, std::optional<binfo::Report> report, Viewport view = pane,
                         std::string extension = ".exe") {
    auto doc = openEnglish(std::move(extension), content);
    auto profile = std::make_shared<dump::Profile>();
    const auto sample = content.first(std::min(content.size(), dump::sampleSize));
    profile->size = content.size();
    profile->kind = dump::sniff(sample, content.size());
    profile->stats = dump::measure(sample);
    profile->report = std::move(report);
    doc.cache = profile;
    doc.view = view;
    return doc;
}
inline Document plain(Bytes content, Viewport view = pane, std::string extension = ".bin") {
    return reported(content, std::nullopt, view, std::move(extension));
}
inline PreviewPage render(const Document& doc, size_t first = 0, UINT side = 256) {
    return take(doc.handler->render_preview_page(doc, side, first));
}
inline dump::Layout layoutFor(Viewport view, uint64_t size) {
    return dump::layoutOf(view, size, dump::draw::probeFonts().ratio);
}

// ---- Pixels -------------------------------------------------------------------------------------------------------
inline UINT rgbAt(const Bitmap& image, UINT x, UINT y) {
    const auto p = pixel(image, x, y);
    return UINT(p[2]) << 16 | UINT(p[1]) << 8 | p[0];
}
inline bool sameBitmap(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
// Pixel rows [ay, ay + count) of `a` are those of [by, by + count) of `b`.
inline bool sameRows(const Bitmap& a, UINT ay, const Bitmap& b, UINT by, UINT count) {
    if (a.width != b.width || ay + count > a.height || by + count > b.height) return false;
    const size_t stride = size_t(a.width) * 4;
    return std::memcmp(a.bits + ay * stride, b.bits + by * stride, count * stride) == 0;
}
// Every pixel row of [top, bottom) is of one colour from `fromX` to the right edge: nothing was drawn there.
inline bool untouchedRight(const Bitmap& image, UINT fromX, UINT top, UINT bottom) {
    for (UINT y = top; y < std::min(bottom, image.height); ++y)
        for (UINT x = fromX + 1; x < image.width; ++x)
            if (rgbAt(image, x, y) != rgbAt(image, fromX, y)) return false;
    return true;
}
// Share of the pixels of a region that are not `background`.
inline double inkShare(const Bitmap& image, UINT background, UINT left, UINT top, UINT right, UINT bottom) {
    size_t inked = 0, all = 0;
    for (UINT y = top; y < std::min(bottom, image.height); ++y)
        for (UINT x = left; x < std::min(right, image.width); ++x, ++all) inked += rgbAt(image, x, y) != background;
    return all ? double(inked) / double(all) : 0.;
}
inline double luminance(const Bitmap& image) {
    double sum = 0;
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i)
        sum += 0.114 * image.bits[4 * i] + 0.587 * image.bits[4 * i + 1] + 0.299 * image.bits[4 * i + 2];
    return sum / double(size_t(image.width) * image.height);
}
inline UINT whole(float value) { return static_cast<UINT>(value); }
// Pixels of exactly `rgb` in the pixel rows [top, bottom) (and the columns [left, right)).
inline size_t countPixels(const Bitmap& image, UINT rgb, UINT top, UINT bottom, UINT left = 0, UINT right = UINT_MAX) {
    size_t found = 0;
    for (UINT y = top; y < std::min(bottom, image.height); ++y)
        for (UINT x = left; x < std::min(right, image.width); ++x) found += rgbAt(image, x, y) == rgb;
    return found;
}
// The columns [first, last] holding text-coloured ink (dark pixels) in the pixel rows [top, bottom) of a light page,
// or {0, 0, false} when there is none.
struct InkSpan {
    UINT first{}, last{};
    bool any{};
};
inline double brightness(UINT rgb) { return 0.299 * (rgb >> 16 & 255) + 0.587 * (rgb >> 8 & 255) + 0.114 * (rgb & 255); }
inline InkSpan inkSpan(const Bitmap& image, UINT top, UINT bottom, UINT left = 0, UINT right = UINT_MAX) {
    InkSpan span;
    for (UINT y = top; y < std::min(bottom, image.height); ++y)
        for (UINT x = left; x < std::min(right, image.width); ++x) {
            if (brightness(rgbAt(image, x, y)) >= 140) continue;
            span.first = span.any ? std::min(span.first, x) : x;
            span.last = span.any ? std::max(span.last, x) : x;
            span.any = true;
        }
    return span;
}
// The runs of ink columns of the pixel rows [top, bottom): neighbouring ones closer than `gap` pixels are one run. The
// cells of a table row are the runs, when the columns are further apart than the words in a cell.
inline std::vector<InkSpan> inkRuns(const Bitmap& image, UINT top, UINT bottom, UINT gap) {
    std::vector<bool> inked(image.width);
    for (UINT y = top; y < std::min(bottom, image.height); ++y)
        for (UINT x = 0; x < image.width; ++x)
            if (brightness(rgbAt(image, x, y)) < 140) inked[x] = true;
    std::vector<InkSpan> runs;
    for (UINT x = 0; x < image.width; ++x) {
        if (!inked[x]) continue;
        if (!runs.empty() && x - runs.back().last <= gap) runs.back().last = x;
        else runs.push_back({x, x, true});
    }
    return runs;
}

// ---- Properties and the texts they hold ---------------------------------------------------------------------------
inline Properties propertiesOf(const Document& doc) { return take(doc.handler->read_properties(doc)); }
inline std::wstring detail(const Properties& properties, std::wstring_view label) {
    for (const auto& [key, value] : properties.details)
        if (key == label) return value;
    throw std::runtime_error("no detail named " + narrow(label));
}
inline bool hasDetail(const Properties& properties, std::wstring_view label) {
    return std::ranges::any_of(properties.details, [&](const auto& pair) { return pair.first == label; });
}
// Say what was found when a text is not what it should be, which CHECK cannot.
inline void expectStart(const std::wstring& actual, std::wstring_view prefix) {
    if (!actual.starts_with(prefix))
        throw std::runtime_error("expected \"" + narrow(prefix) + "\" but got \"" + narrow(actual) + "\"");
}
inline void expectSame(const std::wstring& actual, std::wstring_view expected) {
    if (actual != expected) throw std::runtime_error("expected \"" + narrow(expected) + "\" but got \"" + narrow(actual) + "\"");
}

// ---- Reports ------------------------------------------------------------------------------------------------------
// What the PE inspector is expected to say about a program: a summary of about ten fields (one with a long path), a
// sections table with numeric columns and an imports table that the inspector cut short.
inline binfo::Report peReport(size_t imports = 12, size_t omitted = 9, bool partial = false) {
    binfo::Report report;
    report.kind = L"PE32+ executable (x64)";
    report.partial = partial;

    binfo::Block summary;
    summary.title = L"Summary";
    summary.fields = {
        {L"Format", L"PE32+ executable for x64 (64-bit)"},
        {L"Subsystem", L"Windows GUI"},
        {L"Entry point", L"0x00001A40 (.text + 0x0A40)"},
        {L"Image base", L"0x0000000140000000"},
        {L"Linker version", L"14.38"},
        {L"Compiled", L"2024-03-14 09:26:53 UTC"},
        {L"Size of image", L"1,245,184 bytes"},
        {L"Checksum", L"0x0013A7F2 (valid)"},
        {L"Characteristics", L"Executable, large address aware, ASLR, DEP, control flow guard"},
        {L"Signed", L"No"},
        {L"Debug file", L"D:\\a\\_work\\1\\s\\artifacts\\obj\\x64\\Release\\net8.0\\win-x64\\native\\very_long_project_name.pdb"}};
    report.blocks.push_back(std::move(summary));

    binfo::Block sections;
    sections.title = L"Sections";
    sections.table.head = {L"Name", L"Virtual size", L"Virtual address", L"Raw size", L"Raw offset", L"Flags"};
    sections.table.right = {false, true, true, true, true, false};
    struct Section {
        const wchar_t* name;
        unsigned size, address, rawSize, rawOffset;
        const wchar_t* flags;
    };
    static constexpr Section list[]{{L".text", 0x000A1F30, 0x00001000, 0x000A2000, 0x00000400, L"code, execute, read"},
                                    {L".rdata", 0x0004C2A8, 0x000A3000, 0x0004C400, 0x000A2400, L"initialized data, read"},
                                    {L".data", 0x00003A10, 0x000F0000, 0x00001200, 0x000EE800, L"initialized data, read, write"},
                                    {L".pdata", 0x00007B5C, 0x000F4000, 0x00007C00, 0x000EFA00, L"initialized data, read"},
                                    {L".rsrc", 0x0001F3D8, 0x000FC000, 0x0001F400, 0x000F7600, L"initialized data, read"},
                                    {L".reloc", 0x00000B18, 0x0011C000, 0x00000C00, 0x00116A00, L"initialized data, discardable"}};
    for (const auto& s : list)
        sections.table.rows.push_back({s.name, std::format(L"0x{:08X}", s.size), std::format(L"0x{:08X}", s.address),
                                       std::format(L"0x{:08X}", s.rawSize), std::format(L"0x{:08X}", s.rawOffset), s.flags});
    report.blocks.push_back(std::move(sections));

    binfo::Block imported;
    imported.title = L"Imports";
    imported.table.head = {L"Library", L"Function", L"Hint"};
    imported.table.right = {false, false, true};
    static constexpr const wchar_t* functions[]{L"CreateFileW", L"ReadFile", L"WriteFile", L"CloseHandle", L"GetLastError",
                                                L"HeapAlloc", L"HeapFree", L"GetProcAddress", L"LoadLibraryExW",
                                                L"MessageBoxW", L"RegOpenKeyExW", L"ShellExecuteW"};
    static constexpr const wchar_t* libraries[]{L"KERNEL32.dll", L"KERNEL32.dll", L"KERNEL32.dll", L"KERNEL32.dll",
                                                L"KERNEL32.dll", L"KERNEL32.dll", L"KERNEL32.dll", L"KERNEL32.dll",
                                                L"KERNEL32.dll", L"USER32.dll",   L"ADVAPI32.dll", L"SHELL32.dll"};
    for (size_t i = 0; i < imports; ++i)
        imported.table.rows.push_back({libraries[i % std::size(libraries)], functions[i % std::size(functions)],
                                       std::to_wstring(100 + 37 * i)});
    imported.table.omitted = omitted;
    report.blocks.push_back(std::move(imported));
    return report;
}

// `blocks` blocks, each with a title, `fields` fields and a table of `rows` rows of `columns` short cells.
inline binfo::Report bulkReport(size_t blocks, size_t fields, size_t rows, size_t columns = 3, size_t omitted = 0) {
    binfo::Report report;
    report.kind = L"Bulk test";
    for (size_t b = 0; b < blocks; ++b) {
        binfo::Block block;
        block.title = std::format(L"Block {}", b);
        for (size_t f = 0; f < fields; ++f)
            block.fields.push_back({std::format(L"Field {}", f), std::format(L"Value {}.{}", b, f)});
        if (rows) {
            for (size_t c = 0; c < columns; ++c) block.table.head.push_back(std::format(L"Column {}", c));
            for (size_t r = 0; r < rows; ++r) {
                std::vector<std::wstring> cells;
                for (size_t c = 0; c < columns; ++c) cells.push_back(std::format(L"{}.{}.{}", b, r, c));
                block.table.rows.push_back(std::move(cells));
            }
            block.table.omitted = omitted;
        }
        report.blocks.push_back(std::move(block));
    }
    return report;
}
// The same shape as bulkReport, but every field and every cell of every block holds the same short text, so that reports of
// a hundred thousand rows cost next to nothing to make.
inline binfo::Report repeatedReport(size_t blocks, size_t fields, size_t rows, size_t columns = 3, size_t omitted = 0) {
    binfo::Report report;
    report.kind = L"Repeated test";
    binfo::Block block;
    block.title = L"Block";
    block.fields.assign(fields, binfo::Field{L"Field", L"Value"});
    if (rows) {
        block.table.head.assign(columns, L"Column");
        block.table.rows.assign(rows, std::vector<std::wstring>(columns, L"cell"));
        block.table.omitted = omitted;
    }
    report.blocks.assign(blocks, block);
    return report;
}
}
