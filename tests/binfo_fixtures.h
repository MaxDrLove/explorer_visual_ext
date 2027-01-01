#pragma once
#include "harness.h"
#include "binary_info.h"
#include "binfo_eot.h"
#include "binfo_pe.h"
#include <algorithm>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <source_location>
#include <stdexcept>

// Fixtures and helpers of the tests/t_binfo_*.cpp files: a text rendering of a Report to check (and to read), lookups
// in it, a stream that records what is read from it, and the builders of PE, Embedded OpenType and PKCS #7 files.
namespace tests::bfx {
using eve::binfo::Block;
using eve::binfo::Report;

inline std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
    std::string out(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

// The whole report as text: a heading per block, "label: value" per field, the columns of a table aligned.
inline std::wstring render(const Report& report) {
    std::wstring out = L"Kind: " + report.kind + (report.partial ? L"   [partial]" : L"") + L"\n";
    for (const auto& block : report.blocks) {
        out += L"\n== " + block.title + L" ==\n";
        for (const auto& field : block.fields) out += L"  " + field.label + L": " + field.value + L"\n";
        const auto& table = block.table;
        if (table.head.empty() && table.rows.empty()) continue;
        std::vector<size_t> widths;
        auto measure = [&](const std::vector<std::wstring>& row) {
            for (size_t i = 0; i < row.size(); ++i) {
                if (widths.size() <= i) widths.resize(i + 1);
                widths[i] = std::max(widths[i], row[i].size());
            }
        };
        measure(table.head);
        for (const auto& row : table.rows) measure(row);
        auto line = [&](const std::vector<std::wstring>& row) {
            std::wstring text = L"  ";
            for (size_t i = 0; i < row.size(); ++i) {
                const bool right = i < table.right.size() && table.right[i];
                const size_t pad = widths[i] - row[i].size();
                text += (right ? std::wstring(pad, L' ') + row[i] : row[i] + std::wstring(pad, L' ')) + L"  ";
            }
            while (!text.empty() && text.back() == L' ') text.pop_back();
            out += text + L"\n";
        };
        if (!table.head.empty()) line(table.head);
        for (const auto& row : table.rows) line(row);
        if (table.omitted) out += std::format(L"  ... {} more\n", table.omitted);
    }
    return out;
}

// ---- Looking into a report ---------------------------------------------------------------------------------------
using Where = std::source_location;
using Row = std::vector<std::wstring>;

inline std::runtime_error complaint(Where where, const std::string& text) {
    return std::runtime_error(std::format("{}:{}: {}", where.file_name(), where.line(), text));
}
// Compares two texts and, unlike CHECK, says what they were.
inline void expectText(std::wstring_view actual, std::wstring_view expected, Where where = Where::current()) {
    if (actual != expected) throw complaint(where, std::format("expected '{}' but got '{}'", utf8(expected), utf8(actual)));
}
inline std::wstring titlesOf(const Report& report) {
    std::wstring out;
    for (const auto& block : report.blocks) out += (out.empty() ? L"" : L" | ") + block.title;
    return out;
}
inline std::wstring labelsOf(const Block& block) {
    std::wstring out;
    for (const auto& field : block.fields) out += (out.empty() ? L"" : L" | ") + field.label;
    return out;
}
// The fields of a block as "label: value" lines.
inline std::wstring fieldsText(const Block& block) {
    std::wstring out;
    for (const auto& field : block.fields) out += field.label + L": " + field.value + L"\n";
    return out;
}
// A table as plain lines: the head, then a line per row, cells separated by " | "; "+N" at the end when rows were left out.
inline std::wstring tableText(const Block& block) {
    std::wstring out;
    auto line = [&](const std::vector<std::wstring>& row) {
        std::wstring text;
        for (size_t i = 0; i < row.size(); ++i) text += (i ? L" | " : L"") + row[i];
        while (!text.empty() && text.back() == L' ') text.pop_back();
        out += text + L"\n";
    };
    line(block.table.head);
    for (const auto& row : block.table.rows) line(row);
    if (block.table.omitted) out += std::format(L"+{}\n", block.table.omitted);
    return out;
}
// The rows of a table, a line each with the cells between bars, so that empty cells show.
inline std::wstring rowsText(const std::vector<Row>& rows) {
    std::wstring out;
    for (const auto& row : rows) {
        out += L"|";
        for (const auto& cell : row) out += L" " + cell + L" |";
        out += L"\n";
    }
    return out;
}
inline void expectRows(const Block& block, const std::vector<Row>& expected, Where where = Where::current()) {
    expectText(rowsText(block.table.rows), rowsText(expected), where);
}
inline void expectHead(const Block& block, const Row& expected, Where where = Where::current()) {
    expectText(rowsText({block.table.head}), rowsText({expected}), where);
}
inline const Block* findBlock(const Report& report, std::wstring_view title) {
    const auto found = std::ranges::find(report.blocks, title, &Block::title);
    return found == report.blocks.end() ? nullptr : &*found;
}
inline const Block& blockOf(const Report& report, std::wstring_view title, Where where = Where::current()) {
    if (const auto* block = findBlock(report, title)) return *block;
    throw complaint(where, std::format("no block '{}' among [{}]", utf8(title), utf8(titlesOf(report))));
}
inline std::optional<std::wstring> fieldOf(const Block& block, std::wstring_view label) {
    for (const auto& field : block.fields)
        if (field.label == label) return field.value;
    return std::nullopt;
}
inline std::wstring valueOf(const Report& report, std::wstring_view title, std::wstring_view label, Where where = Where::current()) {
    if (auto value = fieldOf(blockOf(report, title, where), label)) return *value;
    throw complaint(where, std::format("no field '{}' in block '{}'", utf8(label), utf8(title)));
}
inline size_t columnOf(const Block& block, std::wstring_view head, Where where = Where::current()) {
    const auto found = std::ranges::find(block.table.head, head);
    if (found == block.table.head.end()) throw complaint(where, std::format("no column '{}' in block '{}'", utf8(head), utf8(block.title)));
    return static_cast<size_t>(found - block.table.head.begin());
}
// The row whose cell under `head` is `value`.
inline const Row& rowWhere(const Block& block, std::wstring_view head, std::wstring_view value, Where where = Where::current()) {
    const size_t column = columnOf(block, head, where);
    for (const auto& row : block.table.rows)
        if (column < row.size() && row[column] == value) return row;
    throw complaint(where, std::format("no row with '{}' under '{}' in block '{}'", utf8(value), utf8(head), utf8(block.title)));
}
inline std::wstring cellOf(const Block& block, const Row& row, std::wstring_view head, Where where = Where::current()) {
    const size_t column = columnOf(block, head, where);
    return column < row.size() ? row[column] : std::wstring();
}
inline bool hasRow(const Block& block, std::wstring_view head, std::wstring_view value) {
    const auto found = std::ranges::find(block.table.head, head);
    if (found == block.table.head.end()) return false;
    const auto column = static_cast<size_t>(found - block.table.head.begin());
    return std::ranges::any_of(block.table.rows, [&](const Row& row) { return column < row.size() && row[column] == value; });
}
inline std::vector<std::wstring> column(const Block& block, std::wstring_view head, Where where = Where::current()) {
    const size_t at = columnOf(block, head, where);
    std::vector<std::wstring> out;
    for (const auto& row : block.table.rows) out.push_back(at < row.size() ? row[at] : std::wstring());
    return out;
}

inline eve::Language language(std::string_view name) { return take(eve::Language::parse(name)); }

// `inspect` over a buffer the way the hex view calls it: the first 64 KiB are passed as the head.
inline std::optional<Report> inspectBytes(const Buffer& data, std::string_view name = "en") {
    const auto stream = take(eve::IByteStream::fromMemory(data));
    return eve::binfo::inspect(*stream, data.size(), Bytes(data).first(std::min<size_t>(data.size(), 64 * 1024)), language(name));
}
inline Report reportOf(const Buffer& data, std::string_view name = "en", Where where = Where::current()) {
    auto report = inspectBytes(data, name);
    if (!report) throw complaint(where, "not recognised");
    return std::move(*report);
}

// `inspect` with another time budget than the product's two seconds, by way of the inspectors themselves: tests of the
// caps give a busy machine all the time it needs, tests of the budget give it very little.
inline std::optional<Report> inspectWithin(const eve::IByteStream& stream, uint64_t size, Bytes head, ULONGLONG budgetMs, std::string_view name = "en") {
    const auto words = language(name);
    if (auto report = eve::binfo::detail::inspectPe(stream, size, head, words, budgetMs)) return report;
    return eve::binfo::detail::inspectEot(stream, size, head, words, budgetMs);
}
inline Report reportWithin(const Buffer& data, ULONGLONG budgetMs, std::string_view name = "en", Where where = Where::current()) {
    const auto stream = take(eve::IByteStream::fromMemory(data));
    auto report = inspectWithin(*stream, data.size(), Bytes(data).first(std::min<size_t>(data.size(), 64 * 1024)), budgetMs, name);
    if (!report) throw complaint(where, "not recognised");
    return std::move(*report);
}
inline constexpr ULONGLONG unlimited = 10 * 60 * 1000;   // milliseconds

// A name like "Export00042" without std::format, which costs dozens of microseconds a call in debug builds.
inline std::string numbered(std::string_view prefix, size_t value, size_t width = 5) {
    std::string digits = std::to_string(value);
    if (digits.size() < width) digits.insert(0, width - digits.size(), '0');
    return std::string(prefix) + digits;
}

// ---- What every report keeps, whatever the file ------------------------------------------------------------------
// True for text the view must not be given: control characters, bidirectional overrides and zero-width marks, lone surrogates.
inline bool unsafeText(std::wstring_view text) {
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (c < 0x20 || (c >= 0x7f && c <= 0x9f)) return true;
        if ((c >= 0x200b && c <= 0x200f) || (c >= 0x202a && c <= 0x202e) || (c >= 0x2060 && c <= 0x2064) || (c >= 0x2066 && c <= 0x2069) ||
            c == 0xfeff || (c >= 0xfff9 && c <= 0xfffb))
            return true;
        if (c >= 0xd800 && c <= 0xdbff) {
            if (i + 1 >= text.size() || text[i + 1] < 0xdc00 || text[i + 1] > 0xdfff) return true;
            ++i;
        } else if (c >= 0xdc00 && c <= 0xdfff) {
            return true;
        }
    }
    return false;
}
// Throws unless the report is what the hex view can draw: a kind, the summary first, drawable text, rectangular tables,
// and `partial` set wherever rows were left out.
inline void checkReport(const Report& report, std::wstring_view summary = L"Summary", Where where = Where::current()) {
    auto require = [&](bool ok, std::string_view what, std::wstring_view text = {}) {
        if (!ok) throw complaint(where, std::format("{} [{}]", what, utf8(text.substr(0, 100))));
    };
    require(!report.kind.empty() && !unsafeText(report.kind), "the kind is empty or not drawable", report.kind);
    require(!report.blocks.empty() && report.blocks.front().title == summary && !report.blocks.front().fields.empty(), "the first block is no summary", titlesOf(report));
    for (const auto& block : report.blocks) {
        require(!block.title.empty() && !unsafeText(block.title), "a block title is empty or not drawable", block.title);
        for (const auto& field : block.fields) {
            require(!field.label.empty() && !unsafeText(field.label), "a label is empty or not drawable", block.title + L": " + field.label);
            require(!unsafeText(field.value), "a value is not drawable", block.title + L": " + field.label + L" = " + field.value);
        }
        const auto& table = block.table;
        require(!table.head.empty() || table.rows.empty(), "rows without a head", block.title);
        require(table.right.size() <= table.head.size(), "more alignments than columns", block.title);
        require(!table.omitted || report.partial, "rows were left out but the report is not partial", block.title);
        for (const auto& cell : table.head) require(!unsafeText(cell), "a column head is not drawable", block.title);
        for (const auto& row : table.rows) {
            require(row.size() == table.head.size(), "a row does not have the columns of its head", block.title);
            for (const auto& cell : row) require(!unsafeText(cell), "a cell is not drawable", block.title + L": " + cell);
        }
    }
}

// ---- Building files ----------------------------------------------------------------------------------------------
// A writer of little-endian (and, for fonts, big-endian) values.
struct Out {
    Buffer data;
    [[nodiscard]] uint32_t here() const { return static_cast<uint32_t>(data.size()); }
    Out& num(uint64_t value, size_t count) {
        for (size_t i = 0; i < count; ++i) data.push_back(static_cast<std::byte>((value >> (8 * i)) & 255));
        return *this;
    }
    Out& be(uint64_t value, size_t count) {
        for (size_t i = count; i-- > 0;) data.push_back(static_cast<std::byte>((value >> (8 * i)) & 255));
        return *this;
    }
    Out& u8(uint64_t v) { return num(v, 1); }
    Out& u16(uint64_t v) { return num(v, 2); }
    Out& u32(uint64_t v) { return num(v, 4); }
    Out& u64(uint64_t v) { return num(v, 8); }
    Out& b16(uint64_t v) { return be(v, 2); }
    Out& b32(uint64_t v) { return be(v, 4); }
    Out& text(std::string_view s) { return raw(bytes(s)); }
    Out& cstr(std::string_view s) { return text(s).u8(0); }
    Out& wide(std::wstring_view s) {   // UTF-16LE without a terminator
        for (const wchar_t c : s) u16(c);
        return *this;
    }
    Out& raw(Bytes b) {
        data.insert(data.end(), b.begin(), b.end());
        return *this;
    }
    Out& zeros(size_t count) {
        data.resize(data.size() + count);
        return *this;
    }
    Out& align(size_t to) {
        data.resize((data.size() + to - 1) / to * to);
        return *this;
    }
    Out& patch(size_t at, uint64_t value, size_t count = 4) {
        put(data, at, value, count);
        return *this;
    }
};

inline constexpr uint32_t codeFlags = 0x60000020, dataFlags = 0xc0000040, readFlags = 0x40000040;
enum Slot : size_t { exportTable, importTable, resourceTable, exceptionTable, securityTable, relocationTable, debugTable, architectureTable,
                     globalTable, tlsTable, loadConfigTable, boundTable, addressTable, delayTable, clrTable };

struct Section {
    std::string name;
    uint32_t flags{}, rva{}, virtualSize{};   // virtualSize 0: as long as the data
    Out out;
    [[nodiscard]] uint32_t here() const { return rva + out.here(); }   // the RVA the next byte written gets
};
struct DataDirectory {
    uint32_t address{}, size{};
};

// A PE image assembled from sections the tests fill. Section n starts at RVA 0x1000 + n * 0x400000 (room for big
// tables), its data at the next 0x200 boundary of the file after the 0x400 bytes of headers.
class Image {
public:
    static constexpr uint32_t headersSize = 0x400;

    bool pe64;
    uint16_t machine, characteristics, subsystem = 2, dllCharacteristics;
    uint32_t timestamp = 1700000000, entry = 0x1000, checksum = 0;
    std::array<uint8_t, 2> linker{14, 38};
    std::array<uint16_t, 2> osVersion{10, 0}, imageVersion{0, 0}, subsystemVersion{10, 0};
    std::array<DataDirectory, 16> dir{};
    std::vector<std::string> bound;   // the bound import directory, kept in the header area
    Buffer overlay, certificate;      // after the last section; the certificate table starts on an 8-byte boundary
    std::deque<Section> sections;

    explicit Image(bool is64 = true, bool dll = false) : pe64(is64) {
        machine = is64 ? 0x8664 : 0x14c;
        characteristics = static_cast<uint16_t>((is64 ? 0x0022 : 0x0102) | (dll ? 0x2000 : 0));
        dllCharacteristics = is64 ? 0x8160 : 0x8140;
        section(".text", codeFlags).out.data.assign(0x200, std::byte{0xcc});
    }

    Section& section(std::string name, uint32_t flags = readFlags) {
        sections.push_back({std::move(name), flags, static_cast<uint32_t>(0x1000 + sections.size() * 0x400000), 0, {}});
        return sections.back();
    }
    // Makes the 4 bytes at `position` of `at` the file offset `offset` bytes into `target` (pointers that are no RVAs).
    void filePointer(Section& at, uint32_t position, const Section& target, uint32_t offset) { pointers_.push_back({&at, position, &target, offset}); }

    [[nodiscard]] uint64_t imageBase() const { return pe64 ? 0x140000000ull : 0x400000; }
    // Where the header of section `index` is in the file, and where the entry of the data directory `slot` is.
    [[nodiscard]] uint32_t headerOffset(size_t index) const { return 0x80 + 24 + (pe64 ? 240 : 224) + 40 * static_cast<uint32_t>(index); }
    [[nodiscard]] uint32_t directoryOffset(Slot slot) const { return 0x80 + 24 + (pe64 ? 112 : 96) + 8 * static_cast<uint32_t>(slot); }
    [[nodiscard]] std::vector<uint32_t> rawOffsets() const {
        std::vector<uint32_t> out;
        uint32_t next = headersSize;
        for (const auto& s : sections) {
            out.push_back(s.out.data.empty() ? 0 : next);
            next += static_cast<uint32_t>((s.out.data.size() + 0x1ff) / 0x200 * 0x200);
        }
        return out;
    }
    // Where in the file the byte at `rva` is.
    [[nodiscard]] uint32_t fileOffset(uint32_t rva) const {
        const auto raw = rawOffsets();
        for (size_t i = 0; i < sections.size(); ++i)
            if (rva >= sections[i].rva && rva - sections[i].rva < sections[i].out.data.size()) return raw[i] + (rva - sections[i].rva);
        throw std::runtime_error("RVA outside the sections");
    }

    [[nodiscard]] Buffer build() const {
        const auto raws = rawOffsets();
        uint32_t fileEnd = headersSize, imageSize = 0x1000;
        for (const auto& s : sections) {
            fileEnd += static_cast<uint32_t>((s.out.data.size() + 0x1ff) / 0x200 * 0x200);
            imageSize = std::max(imageSize, s.rva + (std::max(s.virtualSize, s.out.here()) + 0xfff) / 0x1000 * 0x1000);
        }
        fileEnd += static_cast<uint32_t>(overlay.size());
        const uint32_t certificateAt = (fileEnd + 7) / 8 * 8;

        auto dirs = dir;
        Out boundData;
        if (!bound.empty()) {
            auto names = static_cast<uint32_t>(8 * (bound.size() + 1));
            for (const auto& name : bound) {
                boundData.u32(timestamp).u16(names).u16(0);
                names += static_cast<uint32_t>(name.size() + 1);
            }
            boundData.zeros(8);
            for (const auto& name : bound) boundData.cstr(name);
            dirs[boundTable] = {0x300, boundData.here()};
        }
        if (!certificate.empty()) dirs[securityTable] = {certificateAt, static_cast<uint32_t>(certificate.size())};

        Out h;
        h.text("MZ").zeros(0x3a).u32(0x80).align(0x80);
        h.text(std::string_view("PE\0\0", 4)).u16(machine).u16(sections.size()).u32(timestamp).u32(0).u32(0).u16(pe64 ? 240 : 224).u16(characteristics);
        h.u16(pe64 ? 0x20b : 0x10b).u8(linker[0]).u8(linker[1]).u32(0x200).u32(0x200).u32(0).u32(entry).u32(0x1000);
        if (pe64) h.u64(imageBase());
        else h.u32(0x3000).u32(imageBase());
        h.u32(0x1000).u32(0x200);   // section and file alignment
        h.u16(osVersion[0]).u16(osVersion[1]).u16(imageVersion[0]).u16(imageVersion[1]).u16(subsystemVersion[0]).u16(subsystemVersion[1]);
        h.u32(0).u32(imageSize).u32(headersSize).u32(checksum).u16(subsystem).u16(dllCharacteristics);
        if (pe64) h.u64(0x100000).u64(0x1000).u64(0x100000).u64(0x1000);
        else h.u32(0x100000).u32(0x1000).u32(0x100000).u32(0x1000);
        h.u32(0).u32(16);
        for (const auto& d : dirs) h.u32(d.address).u32(d.size);
        for (size_t i = 0; i < sections.size(); ++i) {
            const auto& s = sections[i];
            std::string name = s.name;
            name.resize(8, '\0');
            h.text(name).u32(std::max(s.virtualSize, s.out.here())).u32(s.rva).u32((s.out.data.size() + 0x1ff) / 0x200 * 0x200).u32(raws[i]);
            h.u32(0).u32(0).u16(0).u16(0).u32(s.flags);
        }
        Buffer file = h.data;
        file.resize(headersSize);
        std::ranges::copy(boundData.data, file.begin() + 0x300);
        for (size_t i = 0; i < sections.size(); ++i) {
            if (sections[i].out.data.empty()) continue;
            Buffer data = sections[i].out.data;
            for (const auto& p : pointers_) {
                if (p.at != &sections[i]) continue;
                const auto target = static_cast<size_t>(std::ranges::find_if(sections, [&](const Section& s) { return &s == p.target; }) - sections.begin());
                put(data, p.position, raws[target] + p.offset, 4);
            }
            data.resize((data.size() + 0x1ff) / 0x200 * 0x200);
            file.insert(file.end(), data.begin(), data.end());
        }
        file.insert(file.end(), overlay.begin(), overlay.end());
        if (!certificate.empty()) {
            file.resize(certificateAt);
            file.insert(file.end(), certificate.begin(), certificate.end());
        }
        return file;
    }

private:
    struct Pointer {
        Section* at;
        uint32_t position;
        const Section* target;
        uint32_t offset;
    };
    std::vector<Pointer> pointers_;
};

// Where the directory `slot` of `image` starts inside the section `s` that holds it (to patch its fields).
inline uint32_t offsetOf(const Image& image, const Section& s, Slot slot) { return image.dir[slot].address - s.rva; }

// The export table of `s`. `ordinal` is the number (not the index) of each export; a non-empty `forward` makes a forwarder.
struct Export {
    std::string name;
    uint32_t ordinal{};
    std::string forward{};
};
inline void addExports(Image& image, Section& s, std::string_view dll, const std::vector<Export>& exports, uint32_t base = 1) {
    uint32_t highest = base;
    for (const auto& e : exports) highest = std::max(highest, e.ordinal);
    const uint32_t count = highest - base + 1;
    std::vector<const Export*> named;
    for (const auto& e : exports)
        if (!e.name.empty()) named.push_back(&e);
    std::ranges::sort(named, {}, [](const Export* e) -> const std::string& { return e->name; });

    s.out.align(4);
    const uint32_t start = s.here(), startOffset = s.out.here();
    const uint32_t functionsAt = start + 40, namesAt = functionsAt + 4 * count, ordinalsAt = namesAt + 4 * static_cast<uint32_t>(named.size());
    const uint32_t stringsAt = (ordinalsAt + 2 * static_cast<uint32_t>(named.size()) + 3) & ~3u;
    Out strings;
    const uint32_t dllAt = stringsAt + strings.here();
    strings.cstr(dll);
    std::vector<uint32_t> nameAt;
    for (const auto* e : named) {
        nameAt.push_back(stringsAt + strings.here());
        strings.cstr(e->name);
    }
    std::map<uint32_t, uint32_t> forwardAt;   // ordinal -> RVA of its forwarder string
    for (const auto& e : exports)
        if (!e.forward.empty()) {
            forwardAt[e.ordinal] = stringsAt + strings.here();
            strings.cstr(e.forward);
        }

    auto& o = s.out;
    o.u32(0).u32(image.timestamp).u16(0).u16(0).u32(dllAt).u32(base).u32(count).u32(named.size()).u32(functionsAt).u32(namesAt).u32(ordinalsAt);
    std::vector<uint32_t> functions(count, 0);
    for (const auto& e : exports) functions[e.ordinal - base] = e.forward.empty() ? 0x1000 + (e.ordinal - base) * 0x10 : forwardAt[e.ordinal];
    for (const auto f : functions) o.u32(f);
    for (const auto rva : nameAt) o.u32(rva);
    for (const auto* e : named) o.u16(e->ordinal - base);
    o.align(4).raw(strings.data);
    image.dir[exportTable] = {start, o.here() - startOffset};
}

// One function of an import table: by name (with its hint), by number when `ordinal` is not 0, or, when `rva` is not 0,
// a thunk that points there (to build tables whose names lie far away).
struct Import {
    std::string name;
    uint16_t hint{};
    uint16_t ordinal{};
    uint32_t rva{};
};
struct ImportedDll {
    std::string dll;
    std::vector<Import> imports;
};
// Import descriptors (or, when `delay`, delay-load descriptors with RVAs or, when `addresses`, the virtual addresses old
// linkers wrote), each DLL's thunk arrays, the hint/name entries and the DLL names.
inline void writeImports(Image& image, Section& s, const std::vector<ImportedDll>& dlls, bool delay, bool addresses = false) {
    const uint32_t width = image.pe64 ? 8 : 4, descriptor = delay ? 32 : 20;
    const auto shift = addresses ? static_cast<uint32_t>(image.imageBase()) : 0u;
    s.out.align(8);
    const uint32_t start = s.here(), startOffset = s.out.here();
    uint32_t arrays = start + descriptor * static_cast<uint32_t>(dlls.size() + 1);
    std::vector<std::array<uint32_t, 2>> thunks;   // where each DLL's name table (INT) and address table (IAT) are
    for (const auto& d : dlls) {
        const uint32_t size = width * static_cast<uint32_t>(d.imports.size() + 1);
        thunks.push_back({arrays, arrays + size});
        arrays += 2 * size;
    }
    Out tail;
    std::vector<uint32_t> nameAt;
    std::vector<std::vector<uint32_t>> entryAt;
    for (const auto& d : dlls) {
        entryAt.emplace_back();
        for (const auto& f : d.imports) {
            entryAt.back().push_back(f.rva ? f.rva : arrays + tail.here());
            if (!f.ordinal && !f.rva) tail.u16(f.hint).cstr(f.name).align(2);
        }
        nameAt.push_back(arrays + tail.here());
        tail.cstr(d.dll).align(2);
    }

    auto& o = s.out;
    for (size_t i = 0; i < dlls.size(); ++i) {
        if (delay) o.u32(addresses ? 0 : 1).u32(nameAt[i] + shift).u32(thunks[i][1] + shift).u32(thunks[i][1] + shift).u32(thunks[i][0] + shift).u32(0).u32(0).u32(0);
        else o.u32(thunks[i][0]).u32(0).u32(0).u32(nameAt[i]).u32(thunks[i][1]);
    }
    o.zeros(descriptor);
    const uint64_t ordinalFlag = image.pe64 ? 1ull << 63 : 1ull << 31;
    for (size_t i = 0; i < dlls.size(); ++i)
        for (int copy = 0; copy < 2; ++copy) {   // the table of names and the address table start out the same
            for (size_t j = 0; j < dlls[i].imports.size(); ++j)
                o.num(dlls[i].imports[j].ordinal ? ordinalFlag | dlls[i].imports[j].ordinal : entryAt[i][j] + (dlls[i].imports[j].rva ? 0 : shift), width);
            o.zeros(width);
        }
    o.raw(tail.data);
    image.dir[delay ? delayTable : importTable] = {start, delay ? o.here() - startOffset : descriptor * static_cast<uint32_t>(dlls.size() + 1)};
}
inline void addImports(Image& image, Section& s, const std::vector<ImportedDll>& dlls) { writeImports(image, s, dlls, false); }
inline void addDelayImports(Image& image, Section& s, const std::vector<ImportedDll>& dlls, bool addresses = false) { writeImports(image, s, dlls, true, addresses); }

// One resource: a numeric `type` (RT_ICON is 3, RT_VERSION 16, ...) or, with `typeName`, a named one.
struct Resource {
    uint32_t type{};
    uint32_t id{1}, language{0x409};
    Buffer data{};
    std::wstring typeName{};
};
inline void addResources(Image& image, Section& s, const std::vector<Resource>& resources) {
    struct Leaf {
        uint32_t language;
        const Resource* resource;
    };
    struct Name {
        uint32_t id;
        std::vector<Leaf> leaves;
    };
    struct Type {
        uint32_t id;
        std::wstring name;
        std::vector<Name> names;
    };
    std::vector<Type> types;
    for (const auto& r : resources) {
        auto type = std::ranges::find_if(types, [&](const Type& t) { return t.id == r.type && t.name == r.typeName; });
        if (type == types.end()) type = types.insert(types.end(), {r.type, r.typeName, {}});
        auto name = std::ranges::find(type->names, r.id, &Name::id);
        if (name == type->names.end()) name = type->names.insert(type->names.end(), {r.id, {}});
        name->leaves.push_back({r.language, &r});
    }
    std::ranges::stable_sort(types, [](const Type& a, const Type& b) {   // named types first, as the format has it
        if (a.name.empty() != b.name.empty()) return !a.name.empty();
        return a.name.empty() ? a.id < b.id : a.name < b.name;
    });

    s.out.align(4);
    const uint32_t base = s.out.here();
    uint32_t cursor = 16 + 8 * static_cast<uint32_t>(types.size());
    std::vector<uint32_t> typeAt, stringAt;
    std::vector<std::vector<uint32_t>> nameAt, leafAt, dataAt;
    for (const auto& t : types) {
        typeAt.push_back(cursor);
        cursor += 16 + 8 * static_cast<uint32_t>(t.names.size());
    }
    for (const auto& t : types) {
        nameAt.emplace_back();
        for (const auto& n : t.names) {
            nameAt.back().push_back(cursor);
            cursor += 16 + 8 * static_cast<uint32_t>(n.leaves.size());
        }
    }
    for (const auto& t : types) {
        leafAt.emplace_back();
        for (const auto& n : t.names)
            for (size_t i = 0; i < n.leaves.size(); ++i) {
                leafAt.back().push_back(cursor);
                cursor += 16;
            }
    }
    for (const auto& t : types) {
        stringAt.push_back(cursor);
        if (!t.name.empty()) cursor += (2 + 2 * static_cast<uint32_t>(t.name.size()) + 3) & ~3u;
    }
    for (const auto& t : types) {
        dataAt.emplace_back();
        for (const auto& n : t.names)
            for (const auto& leaf : n.leaves) {
                dataAt.back().push_back(cursor);
                cursor += (static_cast<uint32_t>(leaf.resource->data.size()) + 3) & ~3u;
            }
    }

    auto& o = s.out;
    auto header = [&](uint32_t named, uint32_t ids) { o.u32(0).u32(0).u16(0).u16(0).u16(named).u16(ids); };
    const auto namedTypes = static_cast<uint32_t>(std::ranges::count_if(types, [](const Type& t) { return !t.name.empty(); }));
    header(namedTypes, static_cast<uint32_t>(types.size()) - namedTypes);
    for (size_t t = 0; t < types.size(); ++t) o.u32(types[t].name.empty() ? types[t].id : 0x80000000u | stringAt[t]).u32(0x80000000u | typeAt[t]);
    for (size_t t = 0; t < types.size(); ++t) {
        header(0, static_cast<uint32_t>(types[t].names.size()));
        for (size_t n = 0; n < types[t].names.size(); ++n) o.u32(types[t].names[n].id).u32(0x80000000u | nameAt[t][n]);
    }
    for (size_t t = 0; t < types.size(); ++t) {
        size_t leaf = 0;
        for (size_t n = 0; n < types[t].names.size(); ++n) {
            header(0, static_cast<uint32_t>(types[t].names[n].leaves.size()));
            for (const auto& l : types[t].names[n].leaves) o.u32(l.language).u32(leafAt[t][leaf++]);
        }
    }
    for (size_t t = 0; t < types.size(); ++t) {
        size_t leaf = 0;
        for (const auto& n : types[t].names)
            for (const auto& l : n.leaves) {
                o.u32(s.rva + base + dataAt[t][leaf]).u32(l.resource->data.size()).u32(0).u32(0);
                ++leaf;
            }
    }
    for (const auto& t : types)
        if (!t.name.empty()) o.u16(t.name.size()).wide(t.name).align(4);
    for (const auto& t : types)
        for (const auto& n : t.names)
            for (const auto& l : n.leaves) o.raw(l.resource->data).align(4);
    image.dir[resourceTable] = {s.rva + base, o.here() - base};
}

// A node of VS_VERSIONINFO: length, value length, type, the key, then a DWORD-aligned value and children.
inline Buffer versionNode(std::wstring_view key, uint16_t type, uint16_t valueLength, const Buffer& value, const std::vector<Buffer>& children) {
    Out n;
    n.u16(0).u16(valueLength).u16(type).wide(key).u16(0).align(4).raw(value);
    if (!children.empty()) n.align(4);
    for (size_t i = 0; i < children.size(); ++i) {
        n.raw(children[i]);
        if (i + 1 < children.size()) n.align(4);
    }
    n.patch(0, n.here(), 2);
    return n.data;
}
struct VersionTable {
    std::wstring language = L"040904B0";   // language and code page in hexadecimal
    std::vector<std::pair<std::wstring, std::wstring>> strings;
};
inline Buffer versionInfo(const std::vector<VersionTable>& tables, std::array<uint16_t, 4> file = {1, 2, 3, 4}, std::array<uint16_t, 4> product = {5, 6, 7, 8}) {
    Out fixed;
    fixed.u32(0xfeef04bd).u32(0x10000).u32(uint32_t{file[0]} << 16 | file[1]).u32(uint32_t{file[2]} << 16 | file[3]);
    fixed.u32(uint32_t{product[0]} << 16 | product[1]).u32(uint32_t{product[2]} << 16 | product[3]).u32(0x3f).u32(0).u32(0x40004).u32(1).u32(0).u32(0).u32(0);
    std::vector<Buffer> tableNodes;
    for (const auto& t : tables) {
        std::vector<Buffer> strings;
        for (const auto& [key, text] : t.strings) {
            Out value;
            value.wide(text).u16(0);
            strings.push_back(versionNode(key, 1, static_cast<uint16_t>(text.size() + 1), value.data, {}));
        }
        tableNodes.push_back(versionNode(t.language, 1, 0, {}, strings));
    }
    Out translation;
    translation.u16(0x409).u16(0x4b0);
    const Buffer varInfo = versionNode(L"VarFileInfo", 1, 0, {}, {versionNode(L"Translation", 0, 4, translation.data, {})});
    return versionNode(L"VS_VERSION_INFO", 0, 52, fixed.data, {versionNode(L"StringFileInfo", 1, 0, {}, tableNodes), varInfo});
}

// The debug directory: a CodeView (RSDS) entry and optionally the REPRO and extended-DLL-characteristics (CET) entries.
struct DebugSpec {
    std::string pdb = "C:\\build\\app.pdb";
    uint32_t age = 7;
    bool codeView = true, repro = false, cet = false;
};
inline void addDebug(Image& image, Section& s, const DebugSpec& spec = {}) {
    struct Entry {
        uint32_t type, size;
        Out data;
    };
    std::vector<Entry> entries;
    if (spec.codeView) {
        Out d;
        d.text("RSDS").u32(0x01234567).u16(0x89ab).u16(0xcdef);
        for (const int b : {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef}) d.u8(static_cast<uint64_t>(b));
        d.u32(spec.age).cstr(spec.pdb);
        entries.push_back({2, d.here(), d});
    }
    if (spec.repro) entries.push_back({16, 0, {}});
    if (spec.cet) {
        Out d;
        d.u32(1);
        entries.push_back({20, 4, d});
    }
    s.out.align(4);
    const uint32_t start = s.here();
    uint32_t dataAt = s.out.here() + 28 * static_cast<uint32_t>(entries.size());
    for (const auto& e : entries) {
        s.out.u32(0).u32(0).u16(0).u16(0).u32(e.type).u32(e.size).u32(e.size ? s.rva + dataAt : 0);
        if (e.size) image.filePointer(s, s.out.here(), s, dataAt);
        s.out.u32(0);
        dataAt += e.size;
    }
    for (const auto& e : entries) s.out.raw(e.data.data);
    image.dir[debugTable] = {start, 28 * static_cast<uint32_t>(entries.size())};
}

// A load configuration directory (0x100 bytes) with the fields the inspector reads.
struct LoadConfig {
    bool cookie = true, safeSeh = false, arm64x = false;
    uint64_t chpe = 0;   // the CHPE metadata pointer of an ARM64EC image
};
inline void addLoadConfig(Image& image, Section& s, const LoadConfig& spec = {}) {
    s.out.align(8);
    const uint32_t at = s.here();
    Out c;
    c.u32(0x100).zeros(0xfc);
    if (image.pe64) {
        if (spec.cookie) c.patch(0x58, 0x140004000ull, 8);
        if (spec.chpe) c.patch(0xc8, spec.chpe, 8);
    } else {
        if (spec.cookie) c.patch(0x3c, 0x404000);
        if (spec.safeSeh) c.patch(0x40, 0x405000).patch(0x44, 3);
    }
    if (spec.arm64x) {
        const auto index = static_cast<uint32_t>(std::ranges::find_if(image.sections, [&](const Section& x) { return &x == &s; }) - image.sections.begin());
        c.patch(0xc0, image.imageBase() + 0x1000, 8).patch(0xe0, s.out.here() + 0x100).patch(0xe4, index + 1, 2);
    }
    s.out.raw(c.data);
    if (spec.arm64x) s.out.u32(1).u32(12).u64(6).u32(0);   // one dynamic relocation: symbol 6 with no base relocations
    image.dir[loadConfigTable] = {at, 0x100};
}

// A .NET header with a metadata root that names the runtime.
inline void addClr(Image& image, Section& s, uint32_t flags = 1, uint32_t entryToken = 0x06000001, std::string_view runtime = "v4.0.30319") {
    s.out.align(4);
    const uint32_t header = s.here();
    std::string version(runtime);
    version.resize((version.size() + 4) / 4 * 4, '\0');
    Out root;
    root.u32(0x424a5342).u16(1).u16(1).u32(0).u32(version.size()).text(version).u16(0).u16(0);
    s.out.u32(72).u16(2).u16(5).u32(header + 72).u32(root.here()).u32(flags).u32(entryToken).zeros(6 * 8);
    s.out.raw(root.data);
    image.dir[clrTable] = {header, 72};
}

// An Authenticode-style certificate table entry around a PKCS #7 blob.
inline Buffer winCertificate(Bytes blob, uint16_t type = 2) {
    Out c;
    c.u32(8 + blob.size()).u16(0x200).u16(type).raw(blob).align(8);
    return c.data;
}

inline Buffer manifestXml(std::string_view level, bool uiAccess = false) {
    return buffer(std::format("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?><assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\">"
                              "<trustInfo xmlns=\"urn:schemas-microsoft-com:asm.v3\"><security><requestedPrivileges>"
                              "<requestedExecutionLevel level=\"{}\" uiAccess=\"{}\"/></requestedPrivileges></security></trustInfo></assembly>",
                              level, uiAccess ? "true" : "false"));
}

// Deterministic noise: the entropy of a few KiB of it is close to 8 bits per byte.
inline Buffer randomBytes(size_t count, uint32_t seed = 1) {
    std::mt19937 rng(seed);
    Buffer out(count);
    for (auto& b : out) b = static_cast<std::byte>(rng() & 255);
    return out;
}

// A small signed-data blob (PKCS #7) with a self-signed ECDSA certificate: subject and issuer CN=Eve Test Signer,
// valid 2024-01-02 03:04:05 to 2034-01-02 03:04:05 UTC. Made once with .NET's CertificateRequest and SignedCms.
inline Buffer pkcs7Sample() {
    constexpr std::string_view text =
        "MIICWwYJKoZIhvcNAQcCoIICTDCCAkgCAQExDTALBglghkgBZQMEAgEwEwYJKoZIhvcNAQcBoAYEBAECAwSgggFrMIIBZzCCAQ6gAwIBAgIIDl4mvAkNBBswCgYIKoZIzj0E"
        "AwIwOjEeMBwGA1UEChMVRXhwbG9yZXIgVmlzdWFsIFRlc3RzMRgwFgYDVQQDEw9FdmUgVGVzdCBTaWduZXIwHhcNMjQwMTAyMDMwNDA1WhcNMzQwMTAyMDMwNDA1WjA6MR4w"
        "HAYDVQQKExVFeHBsb3JlciBWaXN1YWwgVGVzdHMxGDAWBgNVBAMTD0V2ZSBUZXN0IFNpZ25lcjBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABJfKqB3NAqp/8FUH+UtJqvj4"
        "5E0PY/ZvzZ27pe2cgGk8XktPvXI5mWX8unAd6MkLkFI1z60EYbbT9i7zWon/7B4wCgYIKoZIzj0EAwIDRwAwRAIgTvP/l6kVUbpZ+TkeASIwRLK5JuJ8dlNbH4V0e9fDs2IC"
        "IHRSpu9S2hBqB59tMn5yoBn8o7o89HGzGC8wNXZenD7dMYGvMIGsAgEBMEYwOjEeMBwGA1UEChMVRXhwbG9yZXIgVmlzdWFsIFRlc3RzMRgwFgYDVQQDEw9FdmUgVGVzdCBT"
        "aWduZXICCA5eJrwJDQQbMAsGCWCGSAFlAwQCATAKBggqhkjOPQQDAgRGMEQCIHCsygE5kefydIRrYyglRQRIsf9J+0MFZPCnIbdsA2T4AiANdnpnitvlXykREFRAUTjJEZnR"
        "FsNzkgEcTrInr5MnhQ==";
    Buffer out;
    uint32_t accumulator = 0;
    int bits = 0;
    for (const char c : text) {
        const auto at = std::string_view("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/").find(c);
        if (at == std::string_view::npos) continue;   // padding
        accumulator = accumulator << 6 | static_cast<uint32_t>(at);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::byte>((accumulator >> bits) & 255));
        }
    }
    return out;
}

// ---- Embedded OpenType ---------------------------------------------------------------------------------------------
struct NameEntry {
    uint32_t id;
    std::wstring text;
};
// An sfnt name table with Windows / Unicode BMP / US English records.
inline Buffer nameTable(const std::vector<NameEntry>& entries) {
    Out table, strings;
    table.b16(0).b16(entries.size()).b16(6 + 12 * entries.size());
    for (const auto& e : entries) {
        table.b16(3).b16(1).b16(0x409).b16(e.id).b16(e.text.size() * 2).b16(strings.here());
        for (const wchar_t c : e.text) strings.b16(c);
    }
    table.raw(strings.data);
    return table.data;
}
inline Buffer sfnt(const std::vector<std::pair<std::string, Buffer>>& tables, uint32_t version = 0x00010000) {
    Out head, data;
    head.b32(version).b16(tables.size()).b16(0).b16(0).b16(0);
    const uint32_t first = 12 + 16 * static_cast<uint32_t>(tables.size());
    for (const auto& [tag, table] : tables) {
        head.text(tag).b32(0).b32(first + data.here()).b32(table.size());
        data.raw(table).align(4);
    }
    return head.raw(data.data).data;
}
inline Buffer sampleFont() {
    return sfnt({{"cmap", Buffer(32)}, {"head", Buffer(54)},
                 {"name", nameTable({{0, L"(c) Test Foundry"}, {1, L"Test Sans"}, {9, L"Ada Lovelace"}, {14, L"https://license.example.test/"}})}});
}
struct EotFont {
    uint32_t version = 0x00020002, flags = 0, weight = 400;
    uint8_t charset = 1, italic = 0;
    uint16_t fsType = 0;
    std::wstring family = L"Test Sans", style = L"Regular", versionName = L"Version 1.000", fullName = L"Test Sans Regular", root = L"https://example.test/";
    Buffer font{};   // the sfnt; empty: sampleFont()
};
inline Buffer eotFile(const EotFont& spec = {}) {
    Buffer font = spec.font.empty() ? sampleFont() : spec.font;
    if (spec.flags & 0x10000000) {
        for (auto& b : font) b ^= std::byte{0x50};
    }
    Out o;
    o.u32(0).u32(font.size()).u32(spec.version).u32(spec.flags);
    for (uint8_t i = 1; i <= 10; ++i) o.u8(i);   // PANOSE
    o.u8(spec.charset).u8(spec.italic).u32(spec.weight).u16(spec.fsType).u16(0x504c);
    o.u32(0x11111111).u32(0x22222222).u32(0x33333333).u32(0x44444444).u32(0x5555).u32(0x6666).u32(0x7777).zeros(16).u16(0);
    auto text = [&](const std::wstring& s, bool padded) {
        if (padded) o.u16(0);
        o.u16(s.size() * 2).wide(s);
    };
    text(spec.family, false);
    text(spec.style, true);
    text(spec.versionName, true);
    text(spec.fullName, true);
    if (spec.version >= 0x00020001) text(spec.root, true);
    if (spec.version >= 0x00020002) o.u32(0).u32(0).u16(0).u16(0).u32(0).u32(0);   // checksum, EUDC code page, signature, EUDC flags and size
    o.raw(font).patch(0, o.here());
    return o.data;
}

// ---- Streams ---------------------------------------------------------------------------------------------------------
// A stream over a buffer (zeros beyond it, up to `size`) that counts what is read from it and can fail or be slow.
class Probe final : public eve::IByteStream {
public:
    explicit Probe(Bytes data, uint64_t size = 0) : data_(data.begin(), data.end()), size_(size ? size : data_.size()) {
        head_.assign(static_cast<size_t>(std::min<uint64_t>(size_, 64 * 1024)), std::byte{});
        std::copy_n(data_.begin(), std::min(head_.size(), data_.size()), head_.begin());
    }
    [[nodiscard]] uint64_t size() const override { return size_; }
    [[nodiscard]] eve::Result<Buffer> read(uint64_t offset, size_t length) const override {
        std::scoped_lock lock(mutex_);
        ++reads;
        total += length;
        longest = std::max(longest, length);
        if (reads > throwAfter) throw std::runtime_error("the stream throws");
        if (reads > failAfter) return eve::fail("the stream fails", E_FAIL);
        if (offset > size_ || length > size_ - offset) {
            ++beyond;
            return eve::fail("read past the end", E_FAIL);
        }
        if (pause) Sleep(pause);
        Buffer out(length);
        if (offset < data_.size()) std::copy_n(data_.begin() + static_cast<ptrdiff_t>(offset), std::min<uint64_t>(length, data_.size() - offset), out.begin());
        return out;
    }
    [[nodiscard]] wil::com_ptr<IStream> rewind() const override { return {}; }
    // The first bytes, as the hex view passes them to inspect().
    [[nodiscard]] Bytes head() const { return head_; }

    mutable size_t reads{}, longest{}, beyond{};   // `beyond`: reads that reached past the end of the stream
    mutable uint64_t total{};
    size_t failAfter = SIZE_MAX;    // reads after this many fail
    size_t throwAfter = SIZE_MAX;   // reads after this many throw
    DWORD pause = 0;                // milliseconds each read takes
private:
    Buffer data_, head_;
    uint64_t size_;
    mutable std::mutex mutex_;
};
inline std::optional<Report> inspectProbe(const Probe& stream, std::string_view name = "en") {
    return eve::binfo::inspect(stream, stream.size(), stream.head(), language(name));
}

// A rich file: every part an inspector reads is present once, so that truncating or damaging it reaches all of them.
// With `gap`, that many bytes of padding lie before the data section and the resources, so that the file is long and the
// parts that matter are in chunks of their own.
inline Buffer richImage(bool pe64 = true, size_t gap = 0) {
    Image image(pe64, true);
    auto& rdata = image.section(".rdata");
    addExports(image, rdata, "rich.dll", {{"Alpha", 1}, {"Beta", 2}, {"", 3}, {"Fwd", 4, "NTDLL.RtlFwd"}, {"?Foo@Bar@@QEAAHH@Z", 5}});
    addImports(image, rdata, {{"KERNEL32.dll", {{"CreateFileW", 0x1a2}, {"", 0, 17}, {"ExitProcess", 0x8c}}}, {"mscoree.dll", {{"_CorDllMain", 0}}}});
    addDelayImports(image, rdata, {{"ADVAPI32.dll", {{"RegOpenKeyExW", 0x31}}}});
    image.bound = {"KERNEL32.dll"};
    addDebug(image, rdata, {.repro = true, .cet = true});
    addLoadConfig(image, rdata);
    addClr(image, rdata);
    if (gap) image.section(".pad1").out.zeros(gap);
    image.section(".data", dataFlags).out.zeros(0x80);
    if (gap) image.section(".pad2").out.zeros(gap);
    auto& rsrc = image.section(".rsrc");
    addResources(image, rsrc,
                 {{.type = 16, .data = versionInfo({{.strings = {{L"CompanyName", L"Eve Tests"}, {L"FileDescription", L"A rich sample"}, {L"FileVersion", L"1.2.3.4"}}}})},
                  {.type = 24, .id = 2, .data = manifestXml("asInvoker")},
                  {.type = 14, .id = 1, .data = Buffer(16)},
                  {.type = 3, .id = 1, .data = Buffer(16)},
                  {.type = 6, .id = 7, .data = Buffer(16)}});
    image.overlay = buffer("PK\x03\x04 and whatever else follows");
    image.certificate = winCertificate(pkcs7Sample());
    return image.build();
}
}
