#include "chm_file.h"
#include "chm_toc.h"
#include "struct_common.h"
#include <algorithm>
#include <cmath>
#include <format>

// Compiled HTML Help books (.chm): the preview is the book's table of contents, the thumbnail a card with its title and
// first entries. The file is only parsed (chm_file.h, chm_toc.h); nothing in it is executed or opened.
namespace eve {
namespace {
using structured::Align;
using structured::Painter;
using namespace std::string_view_literals;

constexpr auto kBudget = std::chrono::milliseconds(800);   // the most opening one book may cost
constexpr size_t kSystemLimit = 64 * 1024;

template<class Body>
auto guarded(Body&& body) -> decltype(body()) try {
    return body();
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the help file", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while drawing", E_OUTOFMEMORY);
}

// ---- the book --------------------------------------------------------------------------------------------------
struct Book {
    std::wstring title;   // empty when the book has none
    uint32_t lcid{};
    size_t topics{}, files{}, folders{};
    uint64_t bytes{};     // the files of the book, uncompressed
    int64_t built{};
    std::wstring compiler, start;
    std::vector<chm::Node> toc;
    bool fromFiles{};     // `toc` lists the topic files: the book has no (readable) table of contents
    bool fromIndex{};     // `toc` lists the entries of its index instead
    bool unreadable{};    // nothing that describes the book could be read
    bool damaged{};       // the directory is cut, inconsistent or larger than the limits
    bool tooMany{};       // more entries than the limits allow
    bool cut{};           // a file of the book was read only in part
    bool scanLimit{};     // ... because the time ran out
    bool packed{};
    unsigned windowBits{};
    uint64_t searchBytes{};   // the full-text index
};

enum class Kind { file, folder, internal };

std::string_view bare(std::string_view name) noexcept {
    if (!name.empty() && name.front() == '/') name.remove_prefix(1);
    return name;
}

// Objects of the compiler ("::DataSpace/...", "#SYSTEM", "$FIftiMain") are not files of the book.
Kind kindOf(std::string_view name) noexcept {
    if (name.starts_with("::")) return Kind::internal;
    name = bare(name);
    if (name.empty() || name.front() == '#' || name.front() == '$') return Kind::internal;
    return name.back() == '/' ? Kind::folder : Kind::file;
}

bool isTopic(std::string_view name) noexcept {
    const size_t dot = name.rfind('.');
    if (dot == name.npos) return false;
    const auto extension = name.substr(dot + 1);
    return std::ranges::any_of(std::array{"htm"sv, "html"sv, "xhtml"sv, "shtml"sv, "xht"sv},
                               [&](std::string_view known) { return chm::iequals(extension, known); });
}

// Compilers write "/#SYSTEM"; a few tools leave the slash out.
const chm::Entry* locate(const chm::File& file, std::string_view name) {
    if (const auto* entry = file.find("/" + std::string(name))) return entry;
    return file.find(name);
}

const chm::Entry* firstWith(const chm::File& file, std::string_view extension) {
    for (const auto& entry : file.entries()) {
        const auto name = std::string_view(entry.name);
        if (kindOf(name) == Kind::file && name.size() > extension.size() &&
            chm::iequals(name.substr(name.size() - extension.size()), extension))
            return &entry;
    }
    return nullptr;
}

bool sameName(std::wstring_view a, std::wstring_view b) noexcept {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

// The topic files as a tree of folders, for books without a table of contents.
std::vector<chm::Node> fileTree(const chm::File& file, bool& tooMany) {
    struct Topic {
        std::wstring key;
        const chm::Entry* entry;
    };
    std::vector<Topic> topics;
    for (const auto& entry : file.entries()) {
        if (kindOf(entry.name) != Kind::file || !isTopic(entry.name)) continue;
        if (topics.size() >= chm::kMaxNodes) {
            tooMany = true;
            break;
        }
        topics.push_back({widen(bare(entry.name)), &entry});
    }
    std::ranges::stable_sort(topics, [](const Topic& a, const Topic& b) { return naturalLess(a.key, b.key); });

    std::vector<chm::Node> nodes;
    std::vector<std::wstring> open;   // the folders above the previous topic
    for (const auto& topic : topics) {
        std::vector<std::wstring_view> parts;
        for (size_t start = 0; start <= topic.key.size();) {
            const size_t end = std::min(topic.key.find(L'/', start), topic.key.size());
            if (end > start) parts.emplace_back(std::wstring_view(topic.key).substr(start, end - start));
            start = end + 1;
        }
        if (parts.empty()) continue;
        size_t same = 0;
        while (same < open.size() && same + 1 < parts.size() && sameName(open[same], parts[same])) ++same;
        open.resize(same);
        const auto depth = [](size_t level) { return static_cast<uint16_t>(std::min<size_t>(level, chm::kMaxDepth)); };
        for (size_t level = same; level + 1 < parts.size(); ++level) {
            open.emplace_back(parts[level]);
            if (nodes.size() < chm::kMaxNodes) nodes.push_back({structured::clip(structured::tidy(parts[level]), 256), {}, depth(level), true});
        }
        if (nodes.size() >= chm::kMaxNodes) {
            tooMany = true;
            break;
        }
        nodes.push_back({structured::clip(structured::tidy(parts.back()), 256), std::string(bare(topic.entry->name)),
                         depth(parts.size() - 1), false});
    }
    for (size_t i = 0; i + 1 < nodes.size(); ++i) nodes[i].folder = nodes[i + 1].depth > nodes[i].depth;
    return nodes;
}

std::wstring withoutSuffix(std::wstring text, std::wstring_view suffix) {
    if (text.size() > suffix.size() && sameName(std::wstring_view(text).substr(text.size() - suffix.size()), suffix))
        text.resize(text.size() - suffix.size());
    return text;
}

Result<Book> load(const Document& doc) {
    const auto deadline = chm::Clock::now() + kBudget;
    auto opened = chm::File::open(*doc.stream, deadline);
    if (!opened) return std::unexpected(opened.error());
    chm::File& file = *opened;
    Book book;
    book.damaged = file.damaged();
    book.tooMany = file.entries().size() >= chm::kMaxEntries;
    for (const auto& entry : file.entries()) {
        switch (kindOf(entry.name)) {
        case Kind::folder: ++book.folders; break;
        case Kind::file:
            ++book.files;
            book.bytes += std::min<uint64_t>(entry.length, uint64_t(1) << 40);
            if (isTopic(entry.name)) ++book.topics;
            break;
        case Kind::internal: break;
        }
    }
    const auto& packing = file.packing();
    book.packed = packing.present;
    book.windowBits = packing.usable ? packing.windowBits : 0;
    if (const auto* search = locate(file, "$FIftiMain")) book.searchBytes = search->length;

    unsigned attempts = 0, failures = 0;
    const auto read = [&](const chm::Entry& entry, size_t limit) -> std::optional<chm::Content> {
        ++attempts;
        auto content = file.read(entry, limit);
        if (!content || content->data.empty()) {
            ++failures;
            return std::nullopt;
        }
        if (!content->complete) {
            book.cut = true;
            book.scanLimit = chm::Clock::now() >= deadline;
        }
        return std::move(*content);
    };

    chm::System system;
    if (const auto* entry = locate(file, "#SYSTEM"))
        if (const auto content = read(*entry, kSystemLimit)) system = chm::parseSystem(content->data);
    book.lcid = system.lcid ? system.lcid : file.language();
    const unsigned codePage = chm::codePageOf(book.lcid);
    book.title = chm::decodeText(system.title, codePage);
    if (book.title.empty()) book.title = withoutSuffix(chm::decodeText(system.compiled, CP_UTF8), L".chm");
    book.compiler = chm::decodeText(system.compiler, codePage, 64);
    book.built = system.built;
    book.start = widen(system.topic);

    const auto list = [&](const chm::Entry* entry) {
        if (!entry) return;
        const auto content = read(*entry, chm::kMaxSitemap);
        if (!content) return;
        auto map = chm::parseSitemap(content->data, codePage);
        if (map.nodes.empty()) return;
        book.toc = std::move(map.nodes);
        book.tooMany |= map.truncated;
    };
    const chm::Entry* contents = system.contents.empty() ? nullptr : file.find("/" + system.contents);
    list(contents ? contents : firstWith(file, ".hhc"));
    if (book.toc.empty()) {
        const chm::Entry* index = system.index.empty() ? nullptr : file.find("/" + system.index);
        list(index ? index : firstWith(file, ".hhk"));
        book.fromIndex = !book.toc.empty();
    }
    if (book.toc.empty()) {
        book.toc = fileTree(file, book.tooMany);
        book.fromFiles = true;
    }
    book.unreadable = attempts && failures == attempts;
    return book;
}

Result<std::shared_ptr<const Book>> bookOf(const Document& doc) {
    if (doc.cache) return std::static_pointer_cast<const Book>(doc.cache);
    auto built = load(doc);
    if (!built) return std::unexpected(built.error());
    auto shared = std::make_shared<Book>(std::move(*built));
    doc.cache = shared;
    return shared;
}

// ---- drawing ---------------------------------------------------------------------------------------------------
struct Colors {
    UINT page, panel, rule, text, muted, faint, accent, band, danger, warning, chip;
};
Colors colorsFor(bool light) noexcept {
    return light ? Colors{0xffffff, 0xf6f8fa, 0xd0d7de, 0x24292f, 0x57606a, 0x8c959f, 0x0969da, 0x0969da, 0xcf222e, 0x9a6700, 0xeaeef2}
                 : Colors{0x0d1117, 0x161b22, 0x30363d, 0xe6edf3, 0x8b949e, 0x6e7681, 0x58a6ff, 0x1f6feb, 0xf85149, 0xd29922, 0x21262d};
}

std::wstring titleOf(const Book& book, Language language) {
    return book.title.empty() ? std::wstring(language.text(L"Help file")) : book.title;
}

// "HHA Version 4.74.8702" -> "HHA 4.74"
std::wstring shortCompiler(std::wstring text) {
    constexpr std::wstring_view word = L" Version ";
    if (const size_t at = text.find(word); at != text.npos) text.replace(at, word.size(), L" ");
    const size_t space = text.rfind(L' ');
    const size_t first = text.find(L'.', space == text.npos ? 0 : space);
    if (first == text.npos) return text;
    const size_t second = text.find(L'.', first + 1);
    const bool numeric = std::ranges::all_of(text.begin() + static_cast<std::ptrdiff_t>(space == text.npos ? 0 : space + 1), text.end(),
                                             [](wchar_t c) { return (c >= L'0' && c <= L'9') || c == L'.'; });
    if (second != text.npos && numeric) text.resize(second);
    return text;
}

// The chips of the header card, most useful first.
std::vector<std::wstring> facts(const Book& book, Language language) {
    std::vector<std::wstring> out;
    if (book.topics) out.push_back(structured::countNoun(book.topics, language, L"help topic", L"help topics"));
    if (book.files) out.push_back(structured::countNoun(book.files, language, L"file", L"files"));
    if (auto name = chm::languageName(book.lcid, language.french()); !name.empty()) out.push_back(std::move(name));
    if (!book.compiler.empty()) out.push_back(shortCompiler(book.compiler));
    if (auto date = chm::dateText(book.built); !date.empty()) out.push_back(std::move(date));
    return out;
}

struct Note {
    std::wstring text;
    UINT color;
};
std::vector<Note> notesOf(const Book& book, Language language, const Colors& c) {
    std::vector<Note> out;
    if (book.unreadable) out.push_back({std::wstring(language.text(L"The contents of this help file cannot be read")), c.danger});
    else if (book.fromFiles)
        out.push_back({std::wstring(language.text(L"The table of contents is missing; the topics are listed by file name")), c.muted});
    if (book.tooMany) out.push_back({std::wstring(language.text(L"Partial listing: too many entries")), c.warning});
    else if (book.scanLimit) out.push_back({std::wstring(language.text(L"Partial listing: scan limit reached")), c.warning});
    else if (book.damaged || book.cut) out.push_back({std::wstring(language.text(L"Partial listing: damaged or truncated")), c.warning});
    return out;
}

// The page of a preview: a fixed header card, then the rows of the table of contents that scroll.
struct Frame {
    float width{}, height{}, scale{}, font{}, fine{}, step{}, margin{}, indent{};
    float cardTop{}, cardBottom{}, notesTop{}, headingTop{}, rowsTop{}, rowsBottom{};
    size_t capacity{};
    unsigned maxDepth{};
    bool compact{}, target{};
};

Frame frameFor(const Viewport& page, size_t notes) {
    Frame f;
    f.width = static_cast<float>(page.width);
    f.height = static_cast<float>(page.height);
    f.scale = static_cast<float>(std::clamp(page.dpi, 96u, 384u)) / 96.f;
    f.font = std::clamp(f.width / f.scale / 60.f, 11.f, 13.5f) * f.scale;
    f.fine = f.font * .86f;
    f.step = std::round(f.font * 1.62f);
    f.margin = std::round(f.font * 1.5f);
    f.indent = std::round(f.font * 1.4f);
    f.compact = f.height < f.font * 24.f;
    f.cardTop = std::round(f.font);
    f.cardBottom = f.cardTop + std::round(f.font * (f.compact ? 3.4f : 5.65f));
    f.notesTop = f.cardBottom + std::round(f.font * .5f);
    float y = notes ? f.notesTop + f.step * static_cast<float>(notes) : f.cardBottom;
    if (!f.compact) {
        f.headingTop = y + std::round(f.font * .7f);
        y = f.headingTop + f.step;
    }
    f.rowsTop = y + std::round(f.font * .3f);
    f.rowsBottom = f.height - std::round(f.font * .6f);
    f.capacity = static_cast<size_t>(std::max(1.f, std::floor((f.rowsBottom - f.rowsTop) / f.step)));
    f.maxDepth = static_cast<unsigned>(std::max(0.f, std::floor((f.width - f.margin * 2) * .4f / f.indent)));
    f.target = f.width / f.scale >= 520.f;
    return f;
}

std::wstring targetName(const std::string& target) {
    std::string_view name = target;
    name = name.substr(0, name.find('#'));
    name = name.substr(name.rfind('/') == name.npos ? 0 : name.rfind('/') + 1);
    return structured::clip(structured::tidy(widen(name)), 80);
}

// A closed book: the cover, its spine and a label.
void bookGlyph(Painter& p, const Colors& c, float x, float y, float w, float h, bool mark) {
    const float radius = std::max(1.f, h * .12f);
    p.rounded(x, y, x + w, y + h, radius, c.accent);
    p.rounded(x, y, x + w * .24f, y + h, radius, structured::blend(c.accent, 0x000000, .3));
    if (mark) {
        p.text(L"?", x + w * .2f, y + (h - h * .62f * 1.36f) / 2, w * .8f, h, 0xffffff, Align::center, h * .62f, true, false);
    } else {
        p.fill(x + w * .42f, y + h * .24f, x + w * .82f, y + h * .4f, 0xffffff, .9f);
        p.fill(x + w * .42f, y + h * .52f, x + w * .74f, y + h * .62f, 0xffffff, .55f);
    }
}

// A sheet of paper with two lines of text.
void pageGlyph(Painter& p, const Colors& c, float x, float y, float w, float h) {
    p.rounded(x + w * .08f, y + h * .02f, x + w * .92f, y + h * .98f, 1.5f, c.faint);
    p.rounded(x + w * .08f + 1, y + h * .02f + 1, x + w * .92f - 1, y + h * .98f - 1, 1.f, c.page);
    p.fill(x + w * .26f, y + h * .32f, x + w * .74f, y + h * .32f + 1.f, c.faint);
    p.fill(x + w * .26f, y + h * .58f, x + w * .6f, y + h * .58f + 1.f, c.faint);
}

void header(Painter& p, const Colors& c, const Frame& f, const Book& book, const Document& doc) {
    const float x0 = f.margin, x1 = f.width - f.margin, top = f.cardTop, height = f.cardBottom - f.cardTop;
    const float radius = f.font * .6f;
    p.rounded(x0, top, x1, f.cardBottom, radius, c.rule);
    p.rounded(x0 + 1, top + 1, x1 - 1, f.cardBottom - 1, radius - 1, c.panel);
    const float glyphHeight = std::round(height * (f.compact ? .58f : .54f)), glyphWidth = std::round(glyphHeight * .8f);
    const float gx = x0 + f.font * 1.1f, gy = top + (height - glyphHeight) / 2;
    bookGlyph(p, c, gx, gy, glyphWidth, glyphHeight, true);
    const float tx = gx + glyphWidth + f.font * 1.1f, tw = x1 - tx - f.font;
    const float titleSize = f.font * 1.4f, titleBox = titleSize * 1.36f;
    const float ty = f.compact ? top + (height - titleBox) / 2 : top + std::round(f.font * .85f);
    p.text(titleOf(book, doc.language), tx, ty, tw, titleBox + 2, c.text, Align::left, titleSize, true);
    if (f.compact) return;
    const float chipHeight = std::round(f.font * 1.55f), chipSize = f.font * .86f, chipY = ty + titleBox + std::round(f.font * .5f);
    float x = tx;
    for (const auto& fact : facts(book, doc.language)) {
        const float w = Painter::proportional(fact, chipSize, true) + chipSize * 1.2f;
        if (x + w > x1 - f.font) break;
        x += p.chip(fact, x, chipY, chipHeight, c.chip, c.muted, chipSize) + f.font * .5f;
    }
}

void notes(Painter& p, const Frame& f, const std::vector<Note>& list) {
    float y = f.notesTop;
    for (const auto& note : list) {
        const float dot = std::round(f.font * .5f);
        p.rounded(f.margin + 1, y + (f.step - dot) / 2, f.margin + 1 + dot, y + (f.step + dot) / 2, dot / 2, note.color);
        p.text(note.text, f.margin + dot + f.font * .7f, y + (f.step - f.fine * 1.36f) / 2, f.width - f.margin * 2 - dot - f.font * .7f,
               f.step, note.color, Align::left, f.fine, false);
        y += f.step;
    }
}

void heading(Painter& p, const Colors& c, const Frame& f, const Document& doc, const Book& book, size_t rows) {
    if (f.compact) return;
    const float y = f.headingTop + (f.step - f.fine * 1.36f) / 2;
    const auto count = structured::countText(rows, doc.language);
    const float countWidth = Painter::proportional(count, f.fine) + 2;
    p.text(doc.language.text(book.fromIndex ? L"Index entries" : L"Table of contents"), f.margin, y,
           f.width - f.margin * 2 - countWidth - f.font, f.step, c.muted, Align::left, f.fine, true);
    if (rows) p.text(count, f.width - f.margin - countWidth, y, countWidth, f.step, c.faint, Align::right, f.fine, false, false);
    p.line(f.margin, f.headingTop + f.step - .5f, f.width - f.margin, f.headingTop + f.step - .5f, c.rule);
}

void row(Painter& p, const Colors& c, const Frame& f, const Book& book, const chm::Node& node, float y) {
    const float glyph = std::round(f.font * 1.05f), textSize = f.font;
    const unsigned depth = std::min<unsigned>(node.depth, f.maxDepth);
    for (unsigned level = 0; level < depth; ++level) {
        const float x = f.margin + static_cast<float>(level) * f.indent + glyph / 2;
        p.line(x, y, x, y + f.step, c.rule, 1.f, .9f);
    }
    const float x = f.margin + static_cast<float>(depth) * f.indent, gy = y + (f.step - glyph) / 2;
    if (node.folder) bookGlyph(p, c, x + glyph * .1f, gy, glyph * .8f, glyph, false);
    else pageGlyph(p, c, x, gy, glyph, glyph);
    const float tx = x + glyph + f.font * .6f, right = f.width - f.margin, ty = y + (f.step - textSize * 1.36f) / 2;
    float textRight = right;
    if (f.target && !book.fromFiles && !node.target.empty()) {
        const auto name = targetName(node.target);
        const float w = std::min(Painter::proportional(name, f.fine) * 1.1f + f.fine, (right - tx) * .34f);
        if (!name.empty() && right - w - f.font * 1.2f - tx > (right - tx) * .4f) {
            p.text(name, right - w, y + (f.step - f.fine * 1.36f) / 2, w, f.step, c.faint, Align::right, f.fine, false);
            textRight = right - w - f.font * 1.2f;
        }
    }
    p.text(node.title, tx, ty, textRight - tx, f.step, c.text, Align::left, textSize, node.folder && node.depth == 0);
}

void scrollThumb(Painter& p, const Colors& c, const Frame& f, size_t first, size_t visible, size_t total) {
    if (!total || visible >= total) return;
    const float top = f.rowsTop, height = f.rowsBottom - top;
    const float thumb = std::max(18.f * f.scale, height * static_cast<float>(visible) / static_cast<float>(total));
    const float at = top + (height - thumb) * static_cast<float>(first) / static_cast<float>(total - visible);
    const float x = f.width - 6.f * f.scale;
    p.rounded(x, at, x + 3.f * f.scale, at + thumb, 1.5f * f.scale, c.faint, .55f);
}

Result<PreviewPage> page(const Document& doc, const Book& book, UINT side, size_t first) {
    const auto size = pageSize(doc, side);
    const bool light = lightTheme();
    const Colors c = colorsFor(light);
    const auto list = notesOf(book, doc.language, c);
    const Frame f = frameFor(size, list.size());
    const size_t rows = book.toc.size();
    const size_t base = std::min(first, rows > f.capacity ? rows - f.capacity : 0);
    const size_t visible = std::min(f.capacity, rows - base);
    Canvas canvas(size.width, size.height);
    Painter p(canvas, f.font, light, doc.language);
    p.fill(0, 0, f.width, f.height, c.page);
    header(p, c, f, book, doc);
    notes(p, f, list);
    heading(p, c, f, doc, book, rows);
    p.clipTo(0, f.rowsTop, f.width, f.height);
    for (size_t k = 0; k < visible; ++k) row(p, c, f, book, book.toc[base + k], f.rowsTop + static_cast<float>(k) * f.step);
    p.unclip();
    if (!rows)
        p.text(doc.language.text(L"Empty"), f.margin, f.rowsTop + f.step * .2f, f.width - f.margin * 2, f.step, c.faint, Align::left, f.font, false);
    scrollThumb(p, c, f, base, visible, rows);
    return PreviewPage{canvas.finish(), base, visible, rows > visible ? rows : 0};
}

Bitmap card(const Document& doc, const Book& book, UINT side) {
    Canvas canvas(side);
    const float S = static_cast<float>(side);
    const bool light = lightTheme();
    const Colors c = colorsFor(light);
    Painter p(canvas, std::max(8.f, S * .05f), light, doc.language);
    p.fill(0, 0, S, S, c.page);
    const float band = std::round(S * .2f), m = S * .06f;
    p.fill(0, 0, S, band, c.band);
    if (S >= 96) {
        const auto title = titleOf(book, doc.language);
        const float avail = S - m * 2;
        float size = S * .078f;
        if (const float need = Painter::proportional(title, size, true); need > avail) size = std::max(size * .7f, size * avail / need);
        p.text(title, m, (band - size * 1.36f) / 2, avail, band, 0xffffff, Align::left, size, true);
    } else {
        p.fill(m, band * .38f, S * .6f, band * .62f, 0xffffff, .9f);
    }
    const float top = band + m * .9f, bottom = S * .8f, step = S * .082f, corner = S * .6f;   // the badge covers the lower right corner
    const size_t rows = std::min(book.toc.size(), static_cast<size_t>(std::max(0.f, std::floor((bottom - top) / step))));
    for (size_t k = 0; k < rows; ++k) {
        const auto& node = book.toc[k];
        const float y = top + static_cast<float>(k) * step, glyph = S * .05f, x = m + static_cast<float>(std::min<unsigned>(node.depth, 3)) * S * .045f;
        const float right = y + step > S * .62f ? corner : S - m;
        if (S >= 160) {
            if (node.folder) bookGlyph(p, c, x + glyph * .1f, y + (step - glyph) / 2, glyph * .8f, glyph, false);
            else pageGlyph(p, c, x, y + (step - glyph) / 2, glyph, glyph);
            p.text(node.title, x + glyph + S * .02f, y + (step - S * .05f * 1.36f) / 2, right - (x + glyph + S * .02f), step, c.text, Align::left,
                   S * .05f, false);
        } else {
            const float width = std::min(right - x, S * (.28f + .5f * std::min(1.f, static_cast<float>(node.title.size()) / 32.f)));
            p.rounded(x, y + step * .3f, x + width, y + step * .3f + std::max(2.f, step * .36f), 1.5f, node.folder ? c.accent : c.rule);
        }
    }
    if (S >= 96) {
        const float chipHeight = S * .075f, chipSize = S * .045f, reach = S * .62f;
        float x = m;
        const float y = S * .84f;
        for (const auto& fact : facts(book, doc.language)) {
            const float w = Painter::proportional(fact, chipSize, true) + chipSize * 1.2f;
            if (x + w > reach) break;
            x += p.chip(fact, x, y, chipHeight, c.chip, c.muted, chipSize) + m * .4f;
            if (S < 160) break;
        }
    }
    auto bitmap = canvas.finish();
    stampBadge(bitmap, doc);
    return bitmap;
}

// ---- the handler -----------------------------------------------------------------------------------------------
class HelpFileHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "HelpFileHandler"; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".chm"};
        return list;
    }
    bool range_read() const noexcept override { return true; }
    bool probe(std::string_view ext, Bytes prefix) const override { return ext == ".chm"sv && chm::looksLikeChm(prefix); }

    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        return guarded([&]() -> Result<Bitmap> {
            auto book = bookOf(doc);
            if (!book) return std::unexpected(book.error());
            return card(doc, **book, side);
        });
    }
    Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override {
        return guarded([&]() -> Result<PreviewPage> {
            auto book = bookOf(doc);
            if (!book) return std::unexpected(book.error());
            return page(doc, **book, side, first);
        });
    }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        auto drawn = render_preview_page(doc, side, 0);
        if (!drawn) return std::unexpected(drawn.error());
        return std::move(drawn->bitmap);
    }
    Result<Properties> read_properties(const Document& doc) const override {
        return guarded([&]() -> Result<Properties> {
            auto loaded = bookOf(doc);
            if (!loaded) return std::unexpected(loaded.error());
            const Book& book = **loaded;
            const Language lang = doc.language;
            Properties out;
            out.comment = titleOf(book, lang);
            out.files = book.files;
            out.folders = book.folders;
            out.bytes = book.bytes;
            const auto add = [&](std::wstring_view key, std::wstring value) {
                if (!value.empty()) out.details.emplace_back(std::wstring(lang.text(key)), std::move(value));
            };
            add(L"Title", book.title);
            if (book.topics) add(L"Help topics", structured::countText(book.topics, lang));
            add(L"Language", chm::languageName(book.lcid, lang.french()));
            add(L"Default topic", book.start);
            add(L"Compiled with", book.compiler);
            add(L"Created", chm::dateText(book.built));
            if (book.packed)
                add(L"Compression", book.windowBits ? std::format(L"LZX, {}", sizeText(uint64_t(1) << book.windowBits, lang)) : std::wstring(L"LZX"));
            if (book.searchBytes) add(L"Full-text index", sizeText(book.searchBytes, lang));
            return out;
        });
    }
};
}
const IFormatHandler& helpFile() {
    static HelpFileHandler handler;
    return handler;
}
}
