#include "t_toolpath.h"
#include <chrono>
#include <cmath>
#include <limits>
#include <random>

namespace {
using namespace tests;
using namespace tests::tp;

using XY = std::array<double, 2>;
using V3 = std::array<double, 3>;

std::string num(double v) { return std::format("{:.6f}", v); }
std::string vec3(const V3& v) { return std::format("{},{},{}", num(v[0]), num(v[1]), num(v[2])); }
std::string hollerith(std::string_view value) { return std::format("{}H{}", value.size(), value); }
std::wstring dims(int a, int b, int c) { return std::format(L"{} \u00d7 {} \u00d7 {} mm", a, b, c); }

// Directory and parameter details of one entity that a test may want to bend.
struct IgsEntry {
    int form = 0, color = 0, matrix = 0;
    std::string status = "00000000";
    int parameterType = -1;    // type written at the start of the parameter record when it differs from the directory's
    int pointer = -1;          // parameter pointer written in the directory when it differs from the real one
};

// Cuts tokens (each already followed by its delimiter) into records of `width` columns: whole tokens per record when
// `packed`, otherwise exactly `width` characters per record as the oldest writers did.
std::vector<std::string> wrapped(const std::vector<std::string>& tokens, size_t width, bool packed) {
    std::vector<std::string> out;
    if (!packed) {
        std::string all;
        for (const auto& token : tokens) all += token;
        for (size_t at = 0; at < all.size(); at += width) out.push_back(all.substr(at, width));
        return out;
    }
    std::string current;
    for (std::string token : tokens) {
        if (!current.empty() && current.size() + token.size() > width) out.push_back(std::exchange(current, {}));
        while (token.size() > width) {
            out.push_back(token.substr(0, width));
            token.erase(0, width);
        }
        current += token;
    }
    if (!current.empty()) out.push_back(current);
    return out;
}

// An IGES 5.3 file with the five sections written the way exporters do. Entities are numbered in the order they are
// added; the functions return the directory pointer (1, 3, 5...) that other entities use to refer to them.
struct Igs {
    struct Row {
        int type;
        std::string params;
        IgsEntry entry;
    };
    struct Sections {
        std::string s, g, d, p, t;
        size_t sCount = 0, gCount = 0, dCount = 0, pCount = 0;
    };

    std::vector<std::string> notes{"Test part for the IGES reader"};
    std::array<std::string, 26> fields;     // global parameters 3 to 25 by their number, as written in the file
    char delimiter = ',', terminator = ';';
    bool packed = true, terminate = true, scrambled = false, dropLastDirectory = false;
    std::vector<Row> rows;

    Igs() {
        set(3, "TESTPRT");
        set(4, "TESTPRT.IGES");
        set(5, "MKIGES 1.0");
        set(6, "Py Tools");
        raw(7, "32");
        raw(8, "38");
        raw(9, "6");
        raw(10, "308");
        raw(11, "15");
        set(12, "TESTPRT");
        raw(13, "1.0");
        raw(14, "2");
        set(15, "MM");
        raw(16, "1");
        raw(17, "0.25");
        set(18, "20240315.101530");
        raw(19, "1E-06");
        raw(20, "500.0");
        set(21, "Tester");
        set(22, "Example");
        raw(23, "11");
        raw(24, "0");
        set(25, "20240316.111111");
    }
    void set(size_t n, std::string_view value) { fields[n] = hollerith(value); }
    void raw(size_t n, std::string value) { fields[n] = std::move(value); }

    // `params` are the numbers after the type, separated by commas whatever delimiter the file uses.
    int add(int type, std::string params, IgsEntry entry = {}) {
        rows.push_back({type, std::move(params), std::move(entry)});
        return static_cast<int>(2 * rows.size() - 1);
    }
    [[nodiscard]] int next() const { return static_cast<int>(2 * rows.size() + 1); }

    int line(const V3& a, const V3& b, IgsEntry entry = {}) { return add(110, vec3(a) + "," + vec3(b), std::move(entry)); }
    int arc(const XY& centre, const XY& from, const XY& to, double z = 0, IgsEntry entry = {}) {
        return add(100, std::format("{},{},{},{},{},{},{}", num(z), num(centre[0]), num(centre[1]), num(from[0]), num(from[1]), num(to[0]), num(to[1])),
                   std::move(entry));
    }
    int point(const V3& p, IgsEntry entry = {}) { return add(116, vec3(p) + ",0", std::move(entry)); }
    int matrix(const std::array<double, 9>& r, const V3& t, IgsEntry entry = {}) {
        return add(124,
                   std::format("{},{},{},{},{},{},{},{},{},{},{},{}", num(r[0]), num(r[1]), num(r[2]), num(t[0]), num(r[3]), num(r[4]), num(r[5]),
                               num(t[1]), num(r[6]), num(r[7]), num(r[8]), num(t[2])),
                   std::move(entry));
    }
    int composite(const std::vector<int>& members, IgsEntry entry = {}) {
        std::string list = std::to_string(members.size());
        for (const int member : members) list += "," + std::to_string(member);
        return add(102, std::move(list), std::move(entry));
    }
    int definition(const std::vector<int>& members) {
        std::string list = std::format("0,{},{}", hollerith("PART"), members.size());
        for (const int member : members) list += "," + std::to_string(member);
        return add(308, std::move(list));
    }
    int instance(int def, const V3& at = {0, 0, 0}, double scale = 1) {
        return add(408, std::format("{},{},{},{},{}", def, num(at[0]), num(at[1]), num(at[2]), num(scale)));
    }
    void rect(double w, double h, const IgsEntry& entry = {}) {
        line({0, 0, 0}, {w, 0, 0}, entry);
        line({w, 0, 0}, {w, h, 0}, entry);
        line({w, h, 0}, {0, h, 0}, entry);
        line({0, h, 0}, {0, 0, 0}, entry);
    }
    // Twelve edges: base (bottom of the height ramp), top and four uprights.
    void cube(double s = 10) {
        for (const double z : {0.0, s}) {
            line({0, 0, z}, {s, 0, z});
            line({s, 0, z}, {s, s, z});
            line({s, s, z}, {0, s, z});
            line({0, s, z}, {0, 0, z});
        }
        for (const V3 corner : {V3{0, 0, 0}, V3{s, 0, 0}, V3{s, s, 0}, V3{0, s, 0}}) line(corner, {corner[0], corner[1], s});
    }

    [[nodiscard]] std::vector<std::string> tokens(int type, std::string_view params) const {
        std::vector<std::string> out{std::to_string(type)};
        if (!params.empty()) {
            for (size_t at = 0; at <= params.size();) {
                const size_t end = std::min(params.find(',', at), params.size());
                out.emplace_back(params.substr(at, end - at));
                at = end + 1;
            }
        }
        for (size_t i = 0; i < out.size(); ++i) out[i] += i + 1 < out.size() ? delimiter : terminator;
        return out;
    }

    [[nodiscard]] Sections build(std::string_view eol = "\n") const {
        Sections out;
        const auto record = [&](std::string& into, size_t& count, std::string body, char letter) {
            body.resize(72, ' ');
            ++count;
            into += body;
            into += letter;
            into += std::format("{:>7}", count);
            into += eol;
        };
        for (const auto& note : notes) record(out.s, out.sCount, note, 'S');

        std::vector<std::string> global{std::format("1H{}{}", delimiter, delimiter), std::format("1H{}{}", terminator, delimiter)};
        for (size_t n = 3; n <= 25; ++n) global.push_back(fields[n] + (n < 25 ? delimiter : terminator));
        for (const auto& piece : wrapped(global, 72, packed)) record(out.g, out.gCount, piece, 'G');

        std::vector<std::vector<std::string>> parameterLines;
        for (const auto& row : rows)
            parameterLines.push_back(wrapped(tokens(row.entry.parameterType >= 0 ? row.entry.parameterType : row.type, row.params), 64, packed));

        size_t first = 1;
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows[i];
            const int pointer = row.entry.pointer >= 0 ? row.entry.pointer : static_cast<int>(first);
            record(out.d, out.dCount,
                   std::format("{:>8}{:>8}{:>8}{:>8}{:>8}{:>8}{:>8}{:>8}{}", row.type, pointer, 0, 0, 0, 0, row.entry.matrix, 0, row.entry.status), 'D');
            if (!dropLastDirectory || i + 1 < rows.size())
                record(out.d, out.dCount,
                       std::format("{:>8}{:>8}{:>8}{:>8}{:>8}{:>8}{:>8}{:8}{:>8}", row.type, 0, row.entry.color, parameterLines[i].size(),
                                   row.entry.form, 0, 0, "", 0),
                       'D');
            for (const auto& piece : parameterLines[i]) {
                ++out.pCount;
                std::string body = piece;
                body.resize(64, ' ');
                const size_t back = scrambled ? (i * 7919 + 13) % 99'999'999 : 2 * i + 1;
                out.p += body + std::format("{:>8}P{:>7}", back, out.pCount);
                out.p += eol;
            }
            first += parameterLines[i].size();
        }
        out.t = std::format("S{:>7}G{:>7}D{:>7}P{:>7}{:40}T{:>7}", out.sCount, out.gCount, out.dCount, out.pCount, "", 1);
        out.t += eol;
        return out;
    }
    // `eol` empty gives 80-byte records without any line break.
    [[nodiscard]] std::string text(std::string_view eol = "\n") const {
        const auto b = build(eol);
        return b.s + b.g + b.d + b.p + (terminate ? b.t : std::string());
    }
};

Document openText(std::string_view data, bool french = false, const char* ext = ".igs") {
    return french ? openFrench(ext, bytes(data)) : openEnglish(ext, bytes(data));
}
Properties propsOfText(std::string_view data) { return props(openText(data)); }
Properties propsOf(const Igs& f) { return propsOfText(f.text()); }
std::wstring extentsOfText(std::string_view data) { return detail(propsOfText(data), L"Model extents"); }
std::wstring extentsOf(const Igs& f) { return extentsOfText(f.text()); }
Bitmap thumbOf(const Igs& f, UINT side = 256) { return thumb(openText(f.text()), side); }

// "a x b x c [unit]" as three numbers.
std::array<double, 3> sizeOf(const std::wstring& extents) {
    if (extents.empty()) throw std::runtime_error("the file has no \"Model extents\"");
    std::array<double, 3> out{};
    size_t at = 0;
    for (auto& value : out) {
        value = std::stod(narrow(extents.substr(at)));
        at = extents.find(L'\u00d7', at);
        if (at == std::wstring::npos) break;
        ++at;
    }
    return out;
}
// Mean row of the pixels dominated by `channel` (the badge corner is skipped); -1 when there are none.
double centroidY(const Bitmap& image, size_t channel, int margin = 30) {
    double sum = 0;
    size_t n = 0;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x) {
            if (x * 10 >= image.width * 6 && y * 10 >= image.height * 6) continue;
            const auto rgb = rgbAt(image, x, y);
            bool wins = true;
            for (size_t k = 0; k < 3; ++k) wins = wins && (k == channel || rgb[channel] >= rgb[k] + margin);
            if (wins) sum += y, ++n;
        }
    return n ? sum / static_cast<double>(n) : -1;
}
// Opens every prefix of `text` (every `stride` bytes) and renders it: nothing may throw or hang.
void sweep(std::string_view ext, const std::string& text, size_t stride) {
    for (size_t cut = 1; cut < text.size(); cut += stride) {
        const auto part = text.substr(0, cut);
        auto opened = HandlerRegistry{}.open(std::string(ext), take(IByteStream::fromMemory(bytes(part))));
        if (!opened) continue;
        opened->language = take(Language::parse("en"));
        (void)props(*opened);
        (void)thumb(*opened, 64);
        (void)preview(*opened, 128);
    }
}

// A virtual file made of literal text and of records repeated millions of times: nothing is ever stored.
struct IgsRun {
    std::string text;
    uint64_t repeat = 0;     // 0: the text as it is; otherwise the text (one or more records) repeated this many times
    [[nodiscard]] uint64_t size() const { return repeat ? repeat * text.size() : text.size(); }
};
std::shared_ptr<GeneratedStream> assembled(std::vector<IgsRun> runs) {
    std::vector<uint64_t> starts;
    uint64_t total = 0;
    for (const auto& run : runs) {
        starts.push_back(total);
        total += run.size();
    }
    return std::make_shared<GeneratedStream>(total, [runs = std::move(runs), starts = std::move(starts)](uint64_t offset, char* out, size_t length) {
        auto i = static_cast<size_t>(std::ranges::upper_bound(starts, offset) - starts.begin()) - 1;
        for (size_t done = 0; done < length && i < runs.size(); ++i) {
            const auto& run = runs[i];
            const uint64_t inside = offset + done - starts[i];
            const auto n = static_cast<size_t>(std::min<uint64_t>(length - done, run.size() - inside));
            for (size_t copied = 0; copied < n;) {
                const auto at = static_cast<size_t>((inside + copied) % run.text.size());
                const size_t take = std::min(n - copied, run.text.size() - at);
                std::memcpy(out + done + copied, run.text.data() + at, take);
                copied += take;
            }
            done += n;
        }
    });
}

// A cube followed by millions of parameter records that no entity uses.
std::shared_ptr<GeneratedStream> flooded(uint64_t junkRecords) {
    Igs f;
    f.cube();
    const auto b = f.build();
    const std::string junk = std::format("{:<64}{:>8}P{:>7}\n", "junk;", 1, 9'999'999);
    const std::string tail = std::format("S{:>7}G{:>7}D{:>7}P{:>7}{:40}T{:>7}\n", b.sCount, b.gCount, b.dCount, b.pCount + junkRecords, "", 1);
    return assembled({IgsRun{b.s + b.g + b.d + b.p}, IgsRun{junk, junkRecords}, IgsRun{tail}});
}

EVE_TEST(toolpath_iges_probe) {
    if (!available(".igs")) return;
    Igs f;
    f.cube();
    const auto text = f.text();
    CHECK(accepted(".igs", text));
    CHECK(accepted(".iges", text));
    CHECK(accepted(".igs", withEol(text, "\r\n")));
    CHECK(accepted(".igs", withEol(text, "\r")));
    CHECK(accepted(".igs", f.text("")));                   // 80-byte records without line breaks
    CHECK(accepted(".igs", text.substr(0, 40)));           // cut inside the first record
    CHECK(accepted(".igs", text.substr(0, 73)));           // cut right after the section letter
    CHECK(accepted(".igs", text.substr(0, 81)));

    CHECK(!accepted(".igs", " " + text));                  // the section letter sits in column 74
    auto letters = text;
    letters.replace(75, 3, "abc");                         // letters where the sequence number belongs
    CHECK(!accepted(".igs", letters));
    CHECK(!accepted(".igs", "HELLO WORLD\n" + text));      // a first line shorter than a record
    CHECK(!accepted(".igs", std::string(200, 'x')));
    CHECK(!accepted(".igs", std::string(100, '\0')));
    CHECK(!accepted(".igs", std::string_view("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16)));
    CHECK(!accepted(".igs", "ISO-10303-21;\nHEADER;\nFILE_SCHEMA(('AUTOMOTIVE_DESIGN'));\nENDSEC;\nDATA;\n"));
    CHECK(!accepted(".igs", "  0\nSECTION\n  2\nHEADER\n  9\n$ACADVER\n  1\nAC1027\n"));
    CHECK(!accepted(".igs", "G28\nG1 X10 Y10 E1\nM104 S200\n"));
}

EVE_TEST(toolpath_iges_cube_facts_and_render) {
    if (!available(".igs")) return;
    Igs f;
    f.cube();
    const auto text = f.text();
    const auto doc = openEnglish(".igs", bytes(text));
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"IGES version"), L"5.3");
    CHECK_TEXT(detail(p, L"Model name"), L"TESTPRT");
    CHECK_TEXT(detail(p, L"Model extents"), L"10 \u00d7 10 \u00d7 10 mm");
    CHECK_TEXT(detail(p, L"Model units"), L"mm");
    CHECK_TEXT(detail(p, L"Model author"), L"Tester");
    CHECK_TEXT(detail(p, L"Model organization"), L"Example");
    CHECK_TEXT(detail(p, L"Model created"), L"2024-03-16 11:11:11");
    CHECK_TEXT(detail(p, L"Authoring system"), L"MKIGES 1.0");
    CHECK_TEXT(detail(p, L"Preprocessor"), L"Py Tools");
    CHECK_TEXT(detail(p, L"Model description"), L"Test part for the IGES reader");
    CHECK_TEXT(detail(p, L"IGES entities"), L"12");
    CHECK_TEXT(detail(p, L"Entity types"), L"LINE 12");
    CHECK(!hasDetail(p, L"Model scale") && !hasDetail(p, L"Note"));
    CHECK_TEXT(p.comment, L"IGES version: 5.3 | Model name: TESTPRT | Model extents: 10 \u00d7 10 \u00d7 10 mm");
    CHECK(p.bytes == text.size());

    // height is colour: red top face, blue base face, green uprights; z points up in the picture
    const auto image = thumb(doc, 256);
    const std::array<size_t, 3> shades{dominant(image, 0, 30), dominant(image, 1, 30), dominant(image, 2, 30)};
    if (shades[0] < 20 || shades[1] < 20 || shades[2] < 20)
        throw std::runtime_error(std::format("red, green and blue pixels: {} {} {}", shades[0], shades[1], shades[2]));
    CHECK(centroidY(image, 0, 30) < centroidY(image, 2, 30));
    const auto drawn = coloured(image, 0, 0, 150, 256);
    CHECK(drawn.count > 150);
    CHECK(drawn.bottomY - drawn.topY > 80);
    CHECK(colors(preview(doc, 512)) > 12);

    // the other extension reads the same file (its badge differs, so only the facts are compared)
    const auto iges = openEnglish(".iges", bytes(text));
    CHECK(props(iges).details == p.details);
    CHECK(colors(thumb(iges, 256)) > 12);
}

EVE_TEST(toolpath_iges_global_section_fields) {
    if (!available(".igs")) return;
    const auto with = [](const std::function<void(Igs&)>& tweak) {
        Igs f;
        f.cube();
        tweak(f);
        return propsOf(f);
    };

    const std::array<std::pair<int, std::wstring_view>, 10> units{{{1, L"in"}, {2, L"mm"}, {4, L"ft"}, {5, L"mi"}, {6, L"m"}, {7, L"km"}, {8, L"mil"},
                                                                    {9, L"\u00b5m"}, {10, L"cm"}, {11, L"\u00b5in"}}};
    for (const auto& unit : units) {
        const int flag = unit.first;
        const auto p = with([&](Igs& f) { f.raw(14, std::to_string(flag)); });
        CHECK_TEXT(detail(p, L"Model units"), unit.second);
        CHECK_TEXT(detail(p, L"Model extents"), std::format(L"10 \u00d7 10 \u00d7 10 {}", unit.second));
    }
    const auto named = with([](Igs& f) { f.raw(14, "3"); f.set(15, "FURLONG"); });
    CHECK_TEXT(detail(named, L"Model units"), L"FURLONG");
    CHECK_TEXT(detail(named, L"Model extents"), L"10 \u00d7 10 \u00d7 10 FURLONG");
    const auto unitless = with([](Igs& f) { f.raw(14, ""); f.raw(15, ""); });
    CHECK(!hasDetail(unitless, L"Model units"));
    CHECK_TEXT(detail(unitless, L"Model extents"), L"10 \u00d7 10 \u00d7 10");

    const std::array<std::pair<int, std::wstring_view>, 11> versions{{{1, L"1.0"}, {2, L"ANSI Y14.26M-1981"}, {3, L"2.0"}, {4, L"3.0"},
                                                                       {5, L"ANSI Y14.26M-1987"}, {6, L"4.0"}, {7, L"ANSI Y14.26M-1989"},
                                                                       {8, L"5.0"}, {9, L"5.1"}, {10, L"5.2"}, {11, L"5.3"}}};
    for (const auto& version : versions) {
        const int flag = version.first;
        CHECK_TEXT(detail(with([&](Igs& f) { f.raw(23, std::to_string(flag)); }), L"IGES version"), version.second);
    }
    for (const char* unknown : {"0", "12", "99", "", "abc"})
        CHECK(!hasDetail(with([&](Igs& f) { f.raw(23, unknown); }), L"IGES version"));

    CHECK_TEXT(detail(with([](Igs& f) { f.raw(13, "2.5"); }), L"Model scale"), L"2.5");
    CHECK_TEXT(detail(with([](Igs& f) { f.raw(13, "0.001"); }), L"Model scale"), L"0.001");
    for (const char* hidden : {"1.0", "1", "0", "-2", "abc", ""})
        CHECK(!hasDetail(with([&](Igs& f) { f.raw(13, hidden); }), L"Model scale"));

    // the product name, else the file name without its folder
    CHECK_TEXT(detail(with([](Igs& f) { f.raw(3, ""); }), L"Model name"), L"TESTPRT.IGES");
    CHECK_TEXT(detail(with([](Igs& f) { f.raw(3, ""); f.set(4, "c:\\models\\part.igs"); }), L"Model name"), L"part.igs");
    CHECK_TEXT(detail(with([](Igs& f) { f.raw(3, ""); f.set(4, "/home/x/b.igs"); }), L"Model name"), L"b.igs");
    CHECK(!hasDetail(with([](Igs& f) { f.raw(3, ""); f.raw(4, ""); }), L"Model name"));

    // dates: yymmdd.hhmmss and yyyymmdd.hhmmss become readable, anything else is kept as written
    CHECK_TEXT(detail(with([](Igs& f) { f.set(25, "240316.111111"); }), L"Model created"), L"2024-03-16 11:11:11");
    CHECK_TEXT(detail(with([](Igs& f) { f.set(25, "990102.030405"); }), L"Model created"), L"1999-01-02 03:04:05");
    CHECK_TEXT(detail(with([](Igs& f) { f.set(25, "not a date"); }), L"Model created"), L"not a date");
    CHECK_TEXT(detail(with([](Igs& f) { f.set(25, "20240316.1111"); }), L"Model created"), L"20240316.1111");
    CHECK_TEXT(detail(with([](Igs& f) { f.raw(25, ""); }), L"Model created"), L"2024-03-15 10:15:30");
    CHECK(!hasDetail(with([](Igs& f) { f.raw(25, ""); f.raw(18, ""); }), L"Model created"));

    // Hollerith strings whose declared length is wrong end at the next delimiter
    CHECK_TEXT(detail(with([](Igs& f) { f.raw(21, "3HWRONG"); }), L"Model author"), L"WRONG");
    CHECK_TEXT(detail(with([](Igs& f) { f.raw(21, "12HShort"); }), L"Model author"), L"Short");
    for (const char* nobody : {"none", "Unknown", "N/A", "NONE", "unspecified"})
        CHECK(!hasDetail(with([&](Igs& f) { f.set(21, nobody); }), L"Model author"));

    // the start section is free text in the ANSI code page; several lines are joined
    CHECK_TEXT(detail(with([](Igs& f) { f.notes = {"Caf\xE9 part"}; }), L"Model description"), L"Caf\u00e9 part");
    CHECK_TEXT(detail(with([](Igs& f) { f.notes = {"First line", "second line"}; }), L"Model description"), L"First line second line");
    CHECK(!hasDetail(with([](Igs& f) { f.notes = {""}; }), L"Model description"));

    CHECK(!hasDetail(with([](Igs& f) { f.set(6, "MKIGES 1.0"); }), L"Preprocessor"));
    const auto anonymous = with([](Igs& f) { f.raw(5, ""); });
    CHECK(!hasDetail(anonymous, L"Authoring system"));
    CHECK_TEXT(detail(anonymous, L"Preprocessor"), L"Py Tools");

    // delimiters other than ",;" and records cut at column 64 or 72 give the same file
    Igs plain;
    plain.cube();
    const auto reference = propsOf(plain);
    const auto reading = thumbOf(plain, 128);
    for (const auto& [d, t] : std::array<std::pair<char, char>, 3>{{{'|', '!'}, {'/', '$'}, {';', ','}}}) {
        Igs f;
        f.delimiter = d;
        f.terminator = t;
        f.cube();
        if (propsOf(f).details != reference.details) throw std::runtime_error(std::format("delimiters '{}' and '{}': the properties differ", d, t));
        if (!same(thumbOf(f, 128), reading)) throw std::runtime_error(std::format("delimiters '{}' and '{}': the picture differs", d, t));
    }
    Igs cut;
    cut.packed = false;
    cut.cube();
    CHECK(propsOf(cut).details == reference.details);
}

struct Shape {
    const char* name;
    std::function<void(Igs&)> build;
    std::wstring extents;
};

EVE_TEST(toolpath_iges_shapes_are_drawn_where_they_belong) {
    if (!available(".igs")) return;
    const std::vector<Shape> shapes{
        {"line", [](Igs& f) { f.line({0, 0, 0}, {25, 10, 10}); }, dims(25, 10, 10)},
        {"full circle", [](Igs& f) { f.arc({0, 0}, {10, 0}, {10, 0}); }, dims(20, 20, 0)},
        {"upper half circle", [](Igs& f) { f.arc({0, 0}, {10, 0}, {-10, 0}); f.line({0, 20, 0}, {0, 21, 0}); }, dims(20, 21, 0)},
        {"lower half circle", [](Igs& f) { f.arc({0, 0}, {-10, 0}, {10, 0}); f.line({0, 20, 0}, {0, 21, 0}); }, dims(20, 31, 0)},
        {"quarter circle", [](Igs& f) { f.arc({0, 0}, {10, 0}, {0, 10}); }, dims(10, 10, 0)},
        {"arc at ZT=7", [](Igs& f) { f.arc({0, 0}, {6, 0}, {0, 6}, 7); f.point({0, 0, 0}); }, dims(6, 6, 7)},
        {"ellipse", [](Igs& f) { f.add(104, "0.01,0,0.04,0,0,-1,0,10,0,10,0", {.form = 1}); }, dims(20, 10, 0)},
        {"parabola as a chord", [](Igs& f) { f.add(104, "0,0,0,0,0,0,0,0,0,10,5", {.form = 3}); }, dims(10, 5, 0)},
        {"hyperbola as a chord", [](Igs& f) { f.add(104, "0,0,0,0,0,0,0,0,0,10,5", {.form = 2}); }, dims(10, 5, 0)},
        {"3D polyline (106 form 12)", [](Igs& f) { f.add(106, "2,3,0,0,0,10,10,0,10,10,5", {.form = 12}); }, dims(10, 10, 5)},
        {"2D polyline (106 form 11)", [](Igs& f) { f.add(106, "1,3,0,0,0,10,0,10,5", {.form = 11}); }, dims(10, 5, 0)},
        {"closed planar curve (106 form 63)", [](Igs& f) { f.add(106, "1,5,0,0,0,4,0,4,3,0,3,0,0", {.form = 63}); }, dims(4, 3, 0)},
        {"copious points (106 form 2)", [](Igs& f) { f.add(106, "2,3,0,0,0,10,10,10,5,5,5", {.form = 2}); }, dims(10, 10, 10)},
        {"sextuples (106 form 13)", [](Igs& f) { f.add(106, "3,2,0,0,0,0,0,1,5,5,0,0,0,1", {.form = 13}); }, dims(5, 5, 0)},
        {"points", [](Igs& f) { f.point({0, 0, 0}); f.point({5, 3, 3}); f.point({2, 1, 0}); }, dims(5, 3, 3)},
        {"parametric spline with two segments",
         [](Igs& f) { f.add(112, "3,1,3,2,0,1,2,0,5,0,0,0,3,0,0,0,0,0,0,5,5,0,0,3,-3,0,0,0,0,0,0"); }, dims(10, 3, 0)},
        {"bilinear surface patch",
         [](Igs& f) { f.add(128, "1,1,1,1,0,0,1,0,0,0,0,1,1,0,0,1,1,1,1,1,1,0,0,0,10,0,0,0,10,0,10,10,5,0,1,0,1"); }, dims(10, 10, 5)},
        {"composite curve",
         [](Igs& f) {
             const int a = f.line({0, 0, 0}, {10, 0, 0});
             const int b = f.line({10, 0, 0}, {10, 5, 0});
             f.composite({a, b});
         },
         dims(10, 5, 0)},
    };
    for (const auto& shape : shapes) {
        Igs f;
        shape.build(f);
        const auto text = f.text();
        const auto doc = openText(text);
        const auto found = detail(props(doc), L"Model extents");
        if (found != shape.extents)
            throw std::runtime_error(std::format("{}: extents \"{}\" instead of \"{}\"", shape.name, narrow(found), narrow(shape.extents)));
        (void)thumb(doc, 96);
    }

    // a quadratic B-spline bulges towards its middle control point, more so when that point is heavier
    const auto bezier = [](const char* weights) {
        Igs f;
        f.add(126, std::format("2,2,1,0,0,0,0,0,0,1,1,1,{},0,0,0,5,10,0,10,0,0,0,1,0,0,1", weights));
        return sizeOf(extentsOf(f));
    };
    const auto plain = bezier("1,1,1");
    CHECK(plain[0] > 9.99 && plain[0] < 10.01);
    CHECK(plain[1] > 4.9 && plain[1] <= 5.0);
    CHECK(plain[2] == 0);
    const auto pulled = bezier("1,3,1");
    CHECK(pulled[1] > 7.3 && pulled[1] <= 7.5);
}

EVE_TEST(toolpath_iges_transformation_matrices) {
    if (!available(".igs")) return;
    const std::array<double, 9> turn{0, -1, 0, 1, 0, 0, 0, 0, 1}, same_{1, 0, 0, 0, 1, 0, 0, 0, 1};
    {
        Igs f;
        const int m = f.matrix(turn, {50, 0, 0});
        f.line({0, 0, 0}, {10, 0, 0}, {.matrix = m});
        f.line({0, 0, 0}, {1, 0, 0});
        CHECK_TEXT(extentsOf(f), dims(50, 10, 0));
    }
    {
        // the matrix of a matrix is applied after it: the point goes to (5,0,0), is turned to (0,5,0), then lifted by 10
        Igs f;
        const int outer = f.matrix(turn, {0, 10, 0});
        const int inner = f.matrix(same_, {5, 0, 0}, {.matrix = outer});
        f.point({0, 0, 0}, {.matrix = inner});
        f.point({0, 0, 0});
        CHECK_TEXT(extentsOf(f), dims(0, 15, 0));
    }
    // a damaged matrix counts as no matrix at all (a half-applied turn would stand the line up)
    for (const char* damaged : {"0,-1,0,abc,1,0,0,0,0,0,1,0", "0,-1,0,0,1,0,0,1E999,0,0,1,0", "0,-1,0,0,1,0,0,0,0,0,1", "0,-1,0,0,1,0,0,0,0,0,1,nan", "0,-1,0"}) {
        Igs f;
        const int m = f.add(124, damaged);
        f.line({0, 0, 0}, {10, 0, 0}, {.matrix = m});
        if (extentsOf(f) != dims(10, 0, 0)) throw std::runtime_error(std::format("matrix \"{}\" was applied", damaged));
    }
    // pointers that name no matrix
    for (const int pointer : {9999, -5, 3}) {
        Igs f;
        f.line({0, 0, 0}, {0, 5, 0});
        f.line({0, 0, 0}, {10, 0, 0}, {.matrix = pointer});
        CHECK_TEXT(extentsOf(f), dims(10, 5, 0));
    }
    // matrices that point at themselves or at each other
    {
        Igs f;
        const int self = f.next();
        f.add(124, "0,-1,0,5,1,0,0,0,0,0,1,0", {.matrix = self});
        f.line({0, 0, 0}, {10, 0, 0}, {.matrix = self});
        const auto doc = openText(f.text());
        CHECK(hasDetail(props(doc), L"Model extents"));
        (void)thumb(doc, 128);
    }
    {
        Igs f;
        const int first = f.next(), second = first + 2;
        f.add(124, "0,-1,0,5,1,0,0,0,0,0,1,0", {.matrix = second});
        f.add(124, "1,0,0,0,0,1,0,7,0,0,1,0", {.matrix = first});
        f.line({0, 0, 0}, {10, 0, 0}, {.matrix = first});
        const auto doc = openText(f.text());
        CHECK(hasDetail(props(doc), L"Model extents"));
        (void)thumb(doc, 128);
    }
}

EVE_TEST(toolpath_iges_composites_and_subfigures) {
    if (!available(".igs")) return;
    {
        // members are drawn through their owner only, with its transformation: nothing is left at the origin
        Igs f;
        const int shift = f.matrix({1, 0, 0, 0, 1, 0, 0, 0, 1}, {100, 0, 0});
        const int a = f.line({0, 0, 0}, {10, 0, 0});
        const int b = f.line({10, 0, 0}, {10, 5, 0});
        f.composite({a, b}, {.matrix = shift});
        CHECK_TEXT(extentsOf(f), dims(10, 5, 0));
        f.line({0, 0, 0}, {1, 0, 0});
        CHECK_TEXT(extentsOf(f), dims(110, 5, 0));
    }
    {
        // a definition is not part of the model until an instance places it
        Igs f;
        const int a = f.line({0, 0, 0}, {10, 0, 0});
        f.definition({a});
        CHECK_TEXT(detail(propsOf(f), L"Note"), L"Nothing drawable was found in the file");
        CHECK_TEXT(detail(propsOf(f), L"IGES entities"), L"2");
        CHECK_TEXT(detail(propsOf(f), L"Entity types"), L"LINE 1, SUBFIGURE_DEFINITION 1");
    }
    {
        Igs f;
        const int a = f.line({0, 0, 0}, {10, 0, 0});
        const int def = f.definition({a});
        f.instance(def);
        f.instance(def, {0, 20, 0}, 2);
        CHECK_TEXT(extentsOf(f), dims(20, 20, 0));
    }
    {
        // an instance of a definition that holds an instance of another definition
        Igs f;
        const int a = f.line({0, 0, 0}, {10, 0, 0});
        const int inner = f.definition({a});
        const int placed = f.instance(inner);
        const int outer = f.definition({placed});
        f.instance(outer, {0, 30, 0}, 1);
        CHECK_TEXT(extentsOf(f), dims(10, 0, 0));
        f.line({0, 0, 0}, {0, 1, 0});
        CHECK_TEXT(extentsOf(f), dims(10, 30, 0));
    }
}

EVE_TEST(toolpath_iges_status_flags_and_colours) {
    if (!available(".igs")) return;
    // hidden entities (blank status), definitions (use 2) and parametric-space curves (use 5) are not part of the picture
    const std::vector<std::pair<const char*, bool>> statuses{{"00000000", true}, {"00000100", true}, {"00000300", true}, {"00000400", true},
                                                             {"00010000", true}, {"00000001", true}, {"01000000", false}, {"00000200", false},
                                                             {"00000500", false}};
    for (const auto& [status, shown] : statuses) {
        Igs f;
        f.line({0, 0, 0}, {10, 0, 0});
        f.line({0, 100, 0}, {10, 100, 0}, {.status = status});
        if (extentsOf(f) != (shown ? dims(10, 100, 0) : dims(10, 0, 0))) throw std::runtime_error(std::format("status {}", status));
    }

    // standard colours 2, 3 and 4 are red, green and blue; explicit colours are flat
    const std::array<std::pair<int, size_t>, 3> standard{{{2, 0}, {3, 1}, {4, 2}}};
    for (const auto& [color, channel] : standard) {
        Igs f;
        f.rect(10, 10, {.color = color});
        const auto image = thumbOf(f);
        if (dominant(image, channel, 60) <= 20) throw std::runtime_error(std::format("colour {} is not drawn", color));
        for (size_t other = 0; other < 3; ++other)
            if (other != channel && dominant(image, other, 60) != 0) throw std::runtime_error(std::format("colour {} leaks into channel {}", color, other));
    }
    {
        // percentages of a colour definition: 100 %, 50 % and 0 % are orange
        Igs f;
        const int orange = f.add(314, "100.0,50.0,0.0," + hollerith("ORANGE"));
        f.rect(10, 10, {.color = -orange});
        const auto image = thumbOf(f);
        CHECK(dominant(image, 0, 30) > 30);
        CHECK(dominant(image, 1, 30) == 0 && dominant(image, 2, 30) == 0);
    }
    {
        // a colour pointer that does not lead to a colour definition leaves the default
        Igs f;
        const int other = f.line({0, 0, 0}, {1, 1, 0});
        f.rect(10, 10, {.color = -other});
        const auto image = thumbOf(f);
        CHECK(dominant(image, 1, 30) > 20);
        CHECK(dominant(image, 0, 30) == 0);
    }
    {
        // a member without colour takes the colour of its composite; a member with its own colour keeps it
        Igs f;
        const int a = f.line({0, 0, 0}, {10, 0, 0});
        const int b = f.line({0, 5, 0}, {10, 5, 0}, {.color = 3});
        f.composite({a, b}, {.color = 2});
        const auto image = thumbOf(f);
        CHECK(dominant(image, 0, 60) > 10);
        CHECK(dominant(image, 1, 60) > 10);
        CHECK(dominant(image, 2, 60) == 0);
    }
}

EVE_TEST(toolpath_iges_record_layouts_read_alike) {
    if (!available(".igs")) return;
    Igs f;
    f.cube();
    f.arc({0, 0}, {5, 0}, {0, 5});
    f.add(126, "2,2,1,0,0,0,0,0,0,1,1,1,1,1,1,0,0,0,5,10,0,10,0,0,0,1,0,0,1");
    const auto text = f.text();
    const auto reference = openEnglish(".igs", bytes(text));
    const auto expected = props(reference).details;
    const auto picture = thumb(reference, 200);
    CHECK_TEXT(detail(props(reference), L"IGES entities"), L"14");

    Igs unterminated = f;
    unterminated.terminate = false;
    Igs cut = f;
    cut.packed = false;
    const std::vector<std::pair<std::string, std::string>> variants{
        {"CRLF", withEol(text, "\r\n")},
        {"CR", withEol(text, "\r")},
        {"80-byte records", f.text("")},
        {"no final line break", text.substr(0, text.size() - 1)},
        {"no terminate record", unterminated.text()},
        {"blank lines between the records", withEol(text, "\n\n")},
        {"blanks after the records", withEol(text, "   \n")},
        {"tokens cut at column 64", cut.text()},
    };
    for (const auto& [name, data] : variants) {
        const auto doc = openEnglish(".igs", bytes(data));
        if (props(doc).details != expected) throw std::runtime_error(name + ": the properties differ");
        if (!same(thumb(doc, 200), picture)) throw std::runtime_error(name + ": the picture differs");
    }
}

EVE_TEST(toolpath_iges_damaged_records_are_tolerated) {
    if (!available(".igs")) return;
    const auto base = [] {
        Igs f;
        f.line({0, 0, 0}, {10, 0, 0});
        return f;
    };
    const auto expect = [](const char* what, const Igs& f, const std::wstring& expected) {
        const auto found = extentsOf(f);
        if (found != expected) throw std::runtime_error(std::format("{}: extents \"{}\" instead of \"{}\"", what, narrow(found), narrow(expected)));
    };
    const auto flat = dims(10, 0, 0);
    {
        auto f = base();
        f.line({0, 0, 5}, {10, 0, 5}, {.parameterType = 100});
        expect("parameter record of another type", f, flat);
    }
    {
        auto f = base();
        f.line({0, 0, 5}, {10, 0, 5}, {.pointer = 9999});
        expect("parameter pointer past the last record", f, flat);
    }
    {
        auto f = base();
        f.line({0, 0, 5}, {10, 0, 5}, {.pointer = 0});
        expect("parameter pointer 0", f, flat);
    }
    {
        auto f = base();
        f.add(110, "");
        expect("line without numbers", f, flat);
    }
    {
        auto f = base();
        f.add(110, "0,0,5,10,0");
        expect("line with five numbers", f, flat);
    }
    {
        auto f = base();
        f.add(9999, "1,2,3");
        expect("unknown entity type", f, flat);
        CHECK_TEXT(detail(propsOf(f), L"Entity types"), L"LINE 1, ENTITY_9999 1");
    }
    {
        auto f = base();
        f.line({0, 0, 5}, {10, 0, 5});
        f.dropLastDirectory = true;
        expect("directory entry without its second record", f, flat);
        CHECK_TEXT(detail(propsOf(f), L"IGES entities"), L"1");
    }
    {
        auto f = base();
        f.line({0, 0, 5}, {10, 0, 5});
        f.scrambled = true;
        expect("back pointers are not needed", f, dims(10, 0, 5));
    }
    {
        auto f = base();
        f.add(110, "0,0,5,10,0,5,99,98");
        expect("extra numbers are ignored", f, dims(10, 0, 5));
    }
    {
        auto text = base().text();
        text.insert(text.size() - 81, std::format("{:<72}Z{:>7}\n", "a record of an unknown section", 1));
        CHECK_TEXT(extentsOfText(text), flat);
    }
    {
        // no global section at all: the default delimiters apply and no unit is known
        const auto text = base().text();
        std::string without;
        for (size_t at = 0; at + 81 <= text.size(); at += 81)
            if (text[at + 72] != 'G') without.append(text, at, 81);
        const auto p = propsOfText(without);
        CHECK_TEXT(detail(p, L"Model extents"), L"10 \u00d7 0 \u00d7 0");
        CHECK(!hasDetail(p, L"Model name") && !hasDetail(p, L"Model units"));
    }
}

EVE_TEST(toolpath_iges_absurd_values_stay_bounded) {
    if (!available(".igs")) return;
    // next to a good line, every kind of absurd entity must leave the picture of the good line alone
    const auto check = [](const char* what, const std::function<void(Igs&)>& damage) {
        Igs f;
        f.line({0, 0, 0}, {10, 0, 0});
        damage(f);
        const auto start = std::chrono::steady_clock::now();
        const auto found = extentsOf(f);
        if (found != dims(10, 0, 0)) throw std::runtime_error(std::format("{}: extents \"{}\"", what, narrow(found)));
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    };
    check("composite announcing a billion members", [](Igs& f) { f.add(102, "1000000000,1"); });
    check("copious data announcing a billion points", [](Igs& f) { f.add(106, "2,1000000000,0,0,0,10,0,0", {.form = 12}); });
    check("spline with two billion knots", [](Igs& f) { f.add(126, "2000000000,2,1,0,0,0,0,0,0,1,1,1,1,1,1,0,0,0,5,10,0,10,0,0"); });
    check("surface with a billion control points", [](Igs& f) { f.add(128, "999999999,999999999,1,1,0,0,1,0,0"); });
    check("parametric spline with a billion segments", [](Igs& f) { f.add(112, "3,1,3,1000000000,0,1"); });
    check("subfigure definition announcing a billion members", [](Igs& f) {
        const int member = f.line({0, 0, 0}, {1, 0, 0});
        f.add(308, "0,4HPART,1000000000," + std::to_string(member));
    });
    check("instance placed and scaled by 1E300", [](Igs& f) {
        const int member = f.line({0, 0, 0}, {1, 0, 0});
        const int def = f.definition({member});
        f.add(408, std::format("{},1E300,1E300,1E300,1E300", def));
    });
    check("numbers that are no numbers", [](Igs& f) {
        f.add(110, "nan,0,0,inf,0,0");
        f.add(110, "1E999,0,0,-1E999,0,0");
        f.add(110, "0,0,0,NaN,0,0");
        f.add(110, "abc,0,0,0,0,0");
    });
    check("arc at a height of 1E300", [](Igs& f) { f.add(100, "1E300,0,0,10,0,10,0"); });
    check("ellipse with overflowing coefficients", [](Igs& f) { f.add(104, "1E300,0,1E300,0,0,-1,0,0,0,10,0", {.form = 1}); });
    check("transformation with 1E200 on the diagonal", [](Igs& f) {
        const int m = f.add(124, "1E200,0,0,0,0,1E200,0,0,0,0,1E200,0");
        f.line({0, 0, 0}, {1, 0, 0}, {.matrix = m});
    });

    // a terminate record that announces absurd counts is only believed when the directory is skipped
    Igs f;
    f.line({0, 0, 0}, {10, 0, 0});
    auto text = f.text();
    text.replace(text.size() - 81, 81, std::format("S{:>7}G{:>7}D{:>7}P{:>7}{:40}T{:>7}\n", 9999999, 9999999, 9999999, 9999999, "", 1));
    const auto p = propsOfText(text);
    CHECK_TEXT(detail(p, L"Model extents"), L"10 \u00d7 0 \u00d7 0 mm");
    CHECK_TEXT(detail(p, L"IGES entities"), L"1");
    CHECK(!hasDetail(p, L"Note"));
}

EVE_TEST(toolpath_iges_self_referencing_composites_end_in_time) {
    if (!available(".igs")) return;
    Igs f;
    f.line({0, 0, 0}, {10, 0, 0});
    const int self = f.next();
    std::string list = "20000";
    for (int i = 0; i < 20000; ++i) list += "," + std::to_string(self);
    f.add(102, list);                      // lists itself 20000 times
    f.instance(f.definition({self}));     // the only way to reach it: through an instance
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openText(f.text());
    const auto p = props(doc);
    (void)thumb(doc, 128);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(20));
    CHECK_TEXT(detail(p, L"Model extents"), L"10 \u00d7 0 \u00d7 0 mm");
    CHECK_TEXT(detail(p, L"Note"), L"Only part of the file was read");
    CHECK(detail(p, L"IGES entities").ends_with(L"+"));
}

EVE_TEST(toolpath_iges_many_entities_stay_fast) {
    if (!available(".igs")) return;
    Igs f;
    for (int i = 0; i < 4000; ++i) {
        const auto x = static_cast<double>(i % 64), y = static_cast<double>(i / 64);
        f.line({x, y, 0}, {x + 0.8, y, 0});
    }
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openText(f.text());
    const auto p = props(doc);
    const auto image = thumb(doc, 256);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
    CHECK(detail(p, L"IGES entities").starts_with(L"4000"));
    CHECK(hasDetail(p, L"Model extents"));
    CHECK(colors(image) > 12);
    (void)preview(doc, 400);
}

EVE_TEST(toolpath_iges_huge_file_is_read_within_budget) {
    if (!available(".igs")) return;
    const auto stream = flooded(3'000'000);              // about 240 MB of parameter records behind the real ones
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openStream(".igs", stream);
    const auto p = props(doc);
    const auto image = thumb(doc, 128);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
    CHECK(stream->requested < (60ull << 20));            // the byte budget (one cached parse), never the whole file
    CHECK(stream->requested > (1ull << 20));
    CHECK_TEXT(detail(p, L"Note"), L"Only part of the file was read");
    CHECK_TEXT(detail(p, L"Model extents"), L"10 \u00d7 10 \u00d7 10 mm");
    CHECK(p.bytes == stream->total);
    CHECK(colors(image) > 12);
    (void)preview(doc, 300);
}

// A directory of hundreds of thousands of entries: after a third of the byte budget the reader jumps to the parameter
// section using the counts of the terminate record. The scan is bounded by time too, so on a slow machine it may end
// before it gets there; those runs prove nothing and are not judged.
EVE_TEST(toolpath_iges_huge_directory_is_skipped) {
    if (!available(".igs")) return;
    constexpr uint64_t chunk = 2ull << 20, share = 8 * chunk;
    constexpr uint64_t pairs = 300'000;
    for (const std::string_view eol : {std::string_view(), std::string_view("\n"), std::string_view("\r\n")}) {
        const size_t stride = 80 + eol.size();
        Igs f;
        f.cube();
        const auto b = f.build(eol);
        // pad the start section so that the last real directory record ends right at the end of the directory's share
        const uint64_t padding = share / stride - 1 - b.gCount - b.dCount;
        const std::string blankStart = std::format("{:<72}S{:>7}", "", 1) + std::string(eol);
        std::string junk;
        for (int half = 0; half < 2; ++half) junk += std::format("{:>8}{:>8}{:>8}{:>8}{:>8}{:>8}{:>8}{:>8}{:8}D{:>7}", 0, 0, 0, 0, 0, 0, 0, 0, "00000000", 9'999'999) + std::string(eol);
        const std::string tail = std::format("S{:>7}G{:>7}D{:>7}P{:>7}{:40}T{:>7}", 1 + padding, b.gCount, b.dCount + 2 * pairs, b.pCount, "", 1) + std::string(eol);
        for (int attempt = 0; attempt < 3; ++attempt) {
            const auto stream = assembled({IgsRun{b.s}, IgsRun{blankStart, padding}, IgsRun{b.g + b.d}, IgsRun{junk, pairs}, IgsRun{b.p}, IgsRun{tail}});
            const auto start = std::chrono::steady_clock::now();
            const auto doc = openStream(".igs", stream);
            const auto p = props(doc);
            const auto took = std::chrono::steady_clock::now() - start;
            if (stream->requested < share) continue;     // the time budget ended the scan first
            CHECK(stream->requested < (17ull << 20));    // the rest of the directory was never read
            if (took > std::chrono::milliseconds(300)) continue;
            CHECK_TEXT(detail(p, L"Note"), L"Only part of the file was read");
            CHECK(detail(p, L"IGES entities").ends_with(L"+"));
            CHECK_TEXT(detail(p, L"Model extents"), L"10 \u00d7 10 \u00d7 10 mm");
            CHECK(colors(thumb(doc, 128)) > 12);
            break;
        }
    }
}

EVE_TEST(toolpath_iges_truncation_garbage_and_empty_files) {
    if (!available(".igs")) return;
    Igs f;
    f.cube();
    f.arc({0, 0}, {5, 0}, {0, 5});
    f.add(126, "2,2,1,0,0,0,0,0,0,1,1,1,1,1,1,0,0,0,5,10,0,10,0,0,0,1,0,0,1");
    f.add(128, "1,1,1,1,0,0,1,0,0,0,0,1,1,0,0,1,1,1,1,1,1,0,0,0,10,0,0,0,10,0,10,10,5,0,1,0,1");
    sweep(".igs", f.text(), 211);
    sweep(".igs", f.text(""), 211);

    // random bytes behind a first record: the start section survives, nothing is drawn
    std::mt19937 rng(99);
    std::string junk;
    for (size_t i = 0; i < (1u << 16); ++i) junk += static_cast<char>(rng());
    const auto noisy = std::format("{:<72}S{:>7}\n", "A damaged file", 1) + junk;
    const auto doc = openEnglish(".igs", bytes(noisy));
    const auto p = props(doc);
    CHECK(detail(p, L"Model description").starts_with(L"A damaged file"));
    CHECK_TEXT(detail(p, L"Note"), L"Nothing drawable was found in the file");
    (void)thumb(doc, 96);
    (void)preview(doc, 200);

    // a file with records but no entities
    Igs bare;
    const auto empty = propsOf(bare);
    CHECK_TEXT(detail(empty, L"Note"), L"Nothing drawable was found in the file");
    CHECK_TEXT(detail(empty, L"Model name"), L"TESTPRT");
    CHECK(!hasDetail(empty, L"IGES entities"));

    // an empty file is a card that says so
    auto nothing = openStream(".igs", std::make_shared<GeneratedStream>(0, [](uint64_t, char*, size_t) {}));
    const auto ep = props(nothing);
    CHECK_TEXT(detail(ep, L"Note"), L"The file is empty");
    CHECK(ep.bytes == 0);
    (void)thumb(nothing, 96);
    (void)preview(nothing, 200);
}

EVE_TEST(toolpath_iges_entity_types_are_ranked) {
    if (!available(".igs")) return;
    {
        Igs f;
        for (int i = 0; i < 3; ++i) f.line({0, 0, static_cast<double>(i)}, {1, 0, 0});
        f.arc({0, 0}, {1, 0}, {0, 1});
        f.arc({0, 0}, {2, 0}, {0, 2});
        f.add(104, "0,0,0,0,0,-1,0,0,0,1,0", {.form = 2});
        f.add(106, "1,1,0,0,0", {.form = 11});
        f.point({0, 0, 0});
        f.matrix({1, 0, 0, 0, 1, 0, 0, 0, 1}, {0, 0, 0});
        f.add(9999, "1");
        const auto p = propsOf(f);
        CHECK_TEXT(detail(p, L"Entity types"), L"LINE 3, CIRCULAR_ARC 2, CONIC_ARC 1, COPIOUS_DATA 1, POINT 1, \u2026");
        CHECK_TEXT(detail(p, L"IGES entities"), L"10");
    }
    {
        Igs f;
        f.line({0, 0, 0}, {1, 0, 0});
        f.line({0, 1, 0}, {1, 1, 0});
        f.matrix({1, 0, 0, 0, 1, 0, 0, 0, 1}, {0, 0, 0});
        f.add(9999, "1");
        CHECK_TEXT(detail(propsOf(f), L"Entity types"), L"LINE 2, TRANSFORMATION_MATRIX 1, ENTITY_9999 1");
    }
}

EVE_TEST(toolpath_iges_french) {
    if (!available(".igs")) return;
    Igs f;
    f.line({0, 0, 0}, {10.5, 5, 0});
    f.raw(13, "2.5");
    const auto text = f.text();
    const auto doc = openFrench(".igs", bytes(text));
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"Version IGES"), L"5.3");
    CHECK_TEXT(detail(p, L"Nom du mod\u00e8le"), L"TESTPRT");
    CHECK_TEXT(detail(p, L"Dimensions du mod\u00e8le"), L"10,5 \u00d7 5 \u00d7 0 mm");
    CHECK_TEXT(detail(p, L"Unit\u00e9s du mod\u00e8le"), L"mm");
    CHECK_TEXT(detail(p, L"\u00c9chelle du mod\u00e8le"), L"2,5");
    CHECK_TEXT(detail(p, L"Auteur du mod\u00e8le"), L"Tester");
    CHECK_TEXT(detail(p, L"Organisation"), L"Example");
    CHECK_TEXT(detail(p, L"Mod\u00e8le cr\u00e9\u00e9 le"), L"2024-03-16 11:11:11");
    CHECK_TEXT(detail(p, L"Syst\u00e8me de cr\u00e9ation"), L"MKIGES 1.0");
    CHECK_TEXT(detail(p, L"Pr\u00e9processeur"), L"Py Tools");
    CHECK_TEXT(detail(p, L"Description du mod\u00e8le"), L"Test part for the IGES reader");
    CHECK_TEXT(detail(p, L"Entit\u00e9s IGES"), L"1");
    CHECK_TEXT(detail(p, L"Types d\u2019entit\u00e9s"), L"LINE 1");
    CHECK(!hasDetail(p, L"IGES version") && !hasDetail(p, L"Model extents"));
    CHECK_TEXT(p.comment, L"Version IGES: 5.3 | Nom du mod\u00e8le: TESTPRT | Dimensions du mod\u00e8le: 10,5 \u00d7 5 \u00d7 0 mm");
    (void)thumb(doc, 128);
    (void)preview(doc, 256);

    const Igs bare;
    const auto bareText = bare.text();
    CHECK_TEXT(detail(props(openFrench(".iges", bytes(bareText))), L"Remarque"), L"Aucun \u00e9l\u00e9ment dessinable trouv\u00e9 dans le fichier");
    auto nothing = openStream(".igs", std::make_shared<GeneratedStream>(0, [](uint64_t, char*, size_t) {}), true);
    CHECK_TEXT(detail(props(nothing), L"Remarque"), L"Le fichier est vide");
    const auto partial = props(openStream(".igs", flooded(3'000'000), true));
    CHECK_TEXT(detail(partial, L"Remarque"), L"Seule une partie du fichier a \u00e9t\u00e9 lue");
}

EVE_TEST(toolpath_iges_fuzz) {
    if (!available(".igs")) return;
    Igs f;
    f.cube();
    f.arc({0, 0}, {5, 0}, {0, 5});
    f.add(126, "2,2,1,0,0,0,0,0,0,1,1,1,1,1,1,0,0,0,5,10,0,10,0,0,0,1,0,0,1");
    f.add(128, "1,1,1,1,0,0,1,0,0,0,0,1,1,0,0,1,1,1,1,1,1,0,0,0,10,0,0,0,10,0,10,10,5,0,1,0,1");
    const int m = f.matrix({0, -1, 0, 1, 0, 0, 0, 0, 1}, {5, 0, 0});
    const int a = f.line({0, 0, 0}, {10, 0, 0}, {.matrix = m});
    const int b = f.line({0, 5, 0}, {10, 5, 0}, {.color = 3});
    const int c = f.composite({a, b}, {.color = 2});
    f.instance(f.definition({c}), {1, 2, 3}, 2);
    fuzz(".igs", bytes(f.text()), 96);
    fuzz(".igs", bytes(f.text("\r\n")), 96, 11);
    fuzz(".iges", bytes(f.text("")), 96, 13);
}
}
