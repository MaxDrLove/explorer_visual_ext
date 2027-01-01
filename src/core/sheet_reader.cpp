#include "sheet_reader.h"
#include "doc_common.h"
#include "sheet_format.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace eve::sheet {
namespace {
using doc::Node;
// Milliseconds after which the parts of a workbook stop delivering data. Thumbnails and properties are asked for in
// bulk, so they give up sooner than a preview does.
constexpr ULONGLONG timeLimit(Depth depth) noexcept {
    return depth == Depth::properties ? 2500 : depth == Depth::thumbnail ? 4000 : 6000;
}

// ---- numbers and cell references ---------------------------------------------------------------------------------
template<class Char> std::optional<uint32_t> whole(std::basic_string_view<Char> s) noexcept {
    if (s.empty() || s.size() > 9) return std::nullopt;
    uint32_t value = 0;
    for (const Char c : s) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + static_cast<uint32_t>(c - '0');
    }
    return value;
}
float real(std::string_view s, float fallback) noexcept {
    float value{};
    const auto result = std::from_chars(s.data(), s.data() + s.size(), value);
    return result.ec == std::errc{} && std::isfinite(value) ? value : fallback;
}
std::string ascii(std::wstring_view s) {
    std::string out;
    out.reserve(s.size());
    for (const wchar_t c : s) out.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    return out;
}
bool truthy(std::wstring_view s) noexcept { return s == L"1" || s == L"true"; }
bool truthy(std::string_view s) noexcept { return s == "1" || s == "true"; }
std::optional<double> numberOf(std::wstring_view text) {
    while (!text.empty() && text.front() <= L' ') text.remove_prefix(1);
    while (!text.empty() && text.back() <= L' ') text.remove_suffix(1);
    if (!text.empty() && text.front() == L'+') text.remove_prefix(1);
    if (text.empty() || text.size() > 40) return std::nullopt;
    const std::string s = ascii(text);
    double value{};
    const auto result = std::from_chars(s.data(), s.data() + s.size(), value);
    if (result.ec != std::errc{} || result.ptr != s.data() + s.size() || !std::isfinite(value)) return std::nullopt;
    return value;
}
bool cellRef(std::wstring_view s, uint32_t& column, uint32_t& row) noexcept {
    size_t i = 0;
    uint32_t c = 0, r = 0, letters = 0, digits = 0;
    while (i < s.size() && s[i] == L'$') ++i;
    for (; i < s.size() && (s[i] | 0x20) >= L'a' && (s[i] | 0x20) <= L'z'; ++i, ++letters) {
        if (letters >= 3) return false;
        c = c * 26 + static_cast<uint32_t>((s[i] | 0x20) - L'a' + 1);
    }
    while (i < s.size() && s[i] == L'$') ++i;
    for (; i < s.size() && s[i] >= L'0' && s[i] <= L'9'; ++i, ++digits) {
        if (digits >= 7) return false;
        r = r * 10 + static_cast<uint32_t>(s[i] - L'0');
    }
    if (!letters || !digits || i != s.size() || c > maxSheetColumn || r < 1 || r > maxSheetRow) return false;
    column = c;
    row = r;
    return true;
}
bool rangeOf(std::wstring_view text, Range& out) noexcept {
    const auto colon = text.find(L':');
    uint32_t c1{}, r1{}, c2{}, r2{};
    if (!cellRef(text.substr(0, colon), c1, r1)) return false;
    if (colon == std::wstring_view::npos) c2 = c1, r2 = r1;
    else if (!cellRef(text.substr(colon + 1), c2, r2)) return false;
    out = {std::min(r1, r2), std::min(c1, c2), std::max(r1, r2), std::max(c1, c2)};
    return true;
}

// ---- streaming XML -----------------------------------------------------------------------------------------------
// Pull reader over xmllite that reports an end for every start (xmllite reports none for an empty element) and
// copies names and values, which xmllite invalidates on the next call. Nothing it hands out is longer than a worksheet
// needs: xmllite's GetValue copies a whole text node (about 60 bytes of memory per character, whatever the node holds),
// so text is read in pieces and cut off, and elements keep only their first few attributes.
class Cursor {
    static constexpr size_t maxAttributes = 32, maxName = 64, maxAttributeChars = 1024, maxTextChars = maxCellChars + 64;
    wil::com_ptr<IXmlReader> reader_;
    bool closing_{};
    std::wstring clipped(const WCHAR* p, UINT n, size_t limit) const {
        return p ? std::wstring(p, std::min<size_t>(n, limit)) : std::wstring();
    }
    std::wstring local() const {
        const WCHAR* p = nullptr;
        UINT n = 0;
        return SUCCEEDED(reader_->GetLocalName(&p, &n)) ? clipped(p, n, maxName) : std::wstring();
    }
    std::wstring prefix() const {
        const WCHAR* p = nullptr;
        UINT n = 0;
        return SUCCEEDED(reader_->GetPrefix(&p, &n)) ? clipped(p, n, maxName) : std::wstring();
    }
    std::wstring attributeValue() const {
        const WCHAR* p = nullptr;
        UINT n = 0;
        return SUCCEEDED(reader_->GetValue(&p, &n)) ? clipped(p, n, maxAttributeChars) : std::wstring();
    }
    std::wstring textValue() const {
        std::wstring out;
        WCHAR piece[1024];
        while (out.size() < maxTextChars) {
            UINT got = 0;
            const auto wanted = static_cast<UINT>(std::min(std::size(piece), maxTextChars - out.size()));
            if (FAILED(reader_->ReadValueChunk(piece, wanted, &got)) || !got) break;
            out.append(piece, got);
        }
        return out;
    }
public:
    enum class Event : uint8_t { open, close, text, done };
    std::wstring name, text;
    std::vector<std::pair<std::wstring, std::wstring>> attributes;   // of the last opened element, by local name

    explicit Cursor(wil::com_ptr<IXmlReader> reader) : reader_(std::move(reader)) {}
    Event next() {
        if (closing_) {
            closing_ = false;
            return Event::close;
        }
        for (;;) {
            XmlNodeType type{};
            if (reader_->Read(&type) != S_OK) return Event::done;
            switch (type) {
            case XmlNodeType_Element: {
                name = local();
                attributes.clear();
                const bool empty = reader_->IsEmptyElement() != FALSE;
                if (reader_->MoveToFirstAttribute() == S_OK) {
                    do {
                        auto attribute = local();
                        if (attribute != L"xmlns" && prefix() != L"xmlns")
                            attributes.emplace_back(std::move(attribute), attributeValue());
                    } while (attributes.size() < maxAttributes && reader_->MoveToNextAttribute() == S_OK);
                    reader_->MoveToElement();
                }
                closing_ = empty;
                return Event::open;
            }
            case XmlNodeType_EndElement:
                name = local();
                return Event::close;
            case XmlNodeType_Text:
            case XmlNodeType_CDATA:
            case XmlNodeType_Whitespace:
                text = textValue();
                return Event::text;
            default: break;
            }
        }
    }
    [[nodiscard]] std::wstring_view attribute(std::wstring_view key) const noexcept {
        for (const auto& [k, v] : attributes)
            if (k == key) return v;
        return {};
    }
    // Consumes the element just opened, whatever it holds.
    void skip() {
        if (closing_) {
            closing_ = false;
            return;
        }
        for (int depth = 1; depth > 0;) {
            XmlNodeType type{};
            if (reader_->Read(&type) != S_OK) return;
            if (type == XmlNodeType_Element) depth += reader_->IsEmptyElement() ? 0 : 1;
            else if (type == XmlNodeType_EndElement) --depth;
        }
    }
    // Consumes the element just opened and returns its text. `rich` is a shared-string item or an inline string: only
    // <t> counts, and phonetic guides (<rPh>) are left out. Text beyond `limit` is dropped.
    std::wstring collect(bool rich, size_t limit) {
        std::wstring out;
        int depth = 1, phonetic = 0;
        bool inText = !rich;
        for (;;) {
            const auto event = next();
            if (event == Event::done) return out;
            if (event == Event::open) {
                ++depth;
                if (!phonetic && name == L"rPh") phonetic = depth;
                else if (!phonetic && name == L"t") inText = true;
            } else if (event == Event::close) {
                if (rich && name == L"t") inText = false;
                if (phonetic == depth) phonetic = 0;
                if (--depth == 0) return out;
            } else if (inText && !phonetic && out.size() < limit) {
                out.append(text, 0, limit - out.size());
            }
        }
    }
};

// ---- colours -----------------------------------------------------------------------------------------------------
constexpr uint32_t indexedDefault[64]{
    0x000000, 0xffffff, 0xff0000, 0x00ff00, 0x0000ff, 0xffff00, 0xff00ff, 0x00ffff, 0x000000, 0xffffff, 0xff0000,
    0x00ff00, 0x0000ff, 0xffff00, 0xff00ff, 0x00ffff, 0x800000, 0x008000, 0x000080, 0x808000, 0x800080, 0x008080,
    0xc0c0c0, 0x808080, 0x9999ff, 0x993366, 0xffffcc, 0xccffff, 0x660066, 0xff8080, 0x0066cc, 0xccccff, 0x000080,
    0xff00ff, 0xffff00, 0x00ffff, 0x800080, 0x800000, 0x008080, 0x0000ff, 0x00ccff, 0xccffff, 0xccffcc, 0xffff99,
    0x99ccff, 0xff99cc, 0xcc99ff, 0xffcc99, 0x3366ff, 0x33cccc, 0x99cc00, 0xffcc00, 0xff9900, 0xff6600, 0x666699,
    0x969696, 0x003366, 0x339966, 0x003300, 0x333300, 0x993300, 0x993366, 0x333399, 0x333333};

struct Colors {
    // In the order the theme attribute of a colour counts them: lt1, dk1, lt2, dk2, accent1-6, hlink, folHlink.
    std::array<uint32_t, 12> theme{0xffffff, 0x000000, 0xe7e6e6, 0x44546a, 0x4472c4, 0xed7d31,
                                   0xa5a5a5, 0xffc000, 0x5b9bd5, 0x70ad47, 0x0563c1, 0x954f72};
    std::vector<uint32_t> indexed;
};
std::optional<uint32_t> hexColor(std::string_view text) noexcept {
    uint32_t value{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    if (text.empty() || text.size() > 8 || result.ec != std::errc{} || result.ptr != text.data() + text.size())
        return std::nullopt;
    return value & 0xffffff;
}
uint32_t tinted(uint32_t rgb, double tint) noexcept {
    const double r = ((rgb >> 16) & 255) / 255.0, g = ((rgb >> 8) & 255) / 255.0, b = (rgb & 255) / 255.0;
    const double high = std::max({r, g, b}), low = std::min({r, g, b}), delta = high - low;
    double l = (high + low) / 2, h = 0, s = 0;
    if (delta > 0) {
        s = l > .5 ? delta / (2 - high - low) : delta / (high + low);
        h = high == r ? (g - b) / delta + (g < b ? 6 : 0) : high == g ? (b - r) / delta + 2 : (r - g) / delta + 4;
        h /= 6;
    }
    l = std::clamp(tint < 0 ? l * (1 + tint) : l * (1 - tint) + tint, 0.0, 1.0);
    const auto channel = [&](double t) {
        t = t < 0 ? t + 1 : t > 1 ? t - 1 : t;
        const double q = l < .5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
        return t < 1.0 / 6 ? p + (q - p) * 6 * t : t < .5 ? q : t < 2.0 / 3 ? p + (q - p) * (2.0 / 3 - t) * 6 : p;
    };
    const auto byte = [](double v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255)); };
    if (s == 0) return byte(l) << 16 | byte(l) << 8 | byte(l);
    return byte(channel(h + 1.0 / 3)) << 16 | byte(channel(h)) << 8 | byte(channel(h - 1.0 / 3));
}
uint32_t blend(uint32_t from, uint32_t to, double amount) noexcept {
    uint32_t out = 0;
    for (const int shift : {16, 8, 0}) {
        const double a = (from >> shift) & 255, b = (to >> shift) & 255;
        out |= static_cast<uint32_t>(std::lround(a + (b - a) * amount)) << shift;
    }
    return out;
}
std::optional<uint32_t> colorOf(const Node* node, const Colors& colors) {
    if (!node) return std::nullopt;
    std::optional<uint32_t> value;
    if (const auto rgb = node->attr("rgb"); !rgb.empty()) {
        value = hexColor(rgb);
    } else if (const auto theme = whole(node->attr("theme")); theme) {
        if (*theme < colors.theme.size()) value = colors.theme[*theme];
    } else if (const auto indexed = whole(node->attr("indexed")); indexed) {
        if (*indexed < colors.indexed.size()) value = colors.indexed[*indexed];
        else if (*indexed < std::size(indexedDefault)) value = indexedDefault[*indexed];
        else if (*indexed == 64) value = 0x000000;
        else if (*indexed == 65) value = 0xffffff;
    }
    if (!value) return std::nullopt;
    const float tint = real(node->attr("tint"), 0.f);
    return tint != 0.f ? tinted(*value, tint) : value;
}

void readTheme(const Node& root, Colors& colors) {
    const Node* scheme = root.find("clrScheme");
    if (!scheme) return;
    static constexpr std::pair<std::string_view, size_t> slots[]{
        {"lt1", 0}, {"dk1", 1}, {"lt2", 2}, {"dk2", 3}, {"accent1", 4}, {"accent2", 5},
        {"accent3", 6}, {"accent4", 7}, {"accent5", 8}, {"accent6", 9}, {"hlink", 10}, {"folHlink", 11}};
    for (const auto& [name, slot] : slots) {
        const Node* entry = scheme->child(name);
        if (!entry || entry->children.empty()) continue;
        const Node& color = entry->children.front();
        if (const auto value = hexColor(color.is("sysClr") ? color.attr("lastClr") : color.attr("val"))) colors.theme[slot] = *value;
    }
}

// ---- styles ------------------------------------------------------------------------------------------------------
bool enabled(const Node* node) noexcept {
    if (!node) return false;
    const auto value = node->attr("val");
    return value != "0" && value != "false" && value != "none";
}
Font fontOf(const Node& node, const Colors& colors) {
    Font font;
    if (const Node* size = node.child("sz")) font.size = std::clamp(real(size->attr("val"), 11.f), 4.f, 72.f);
    if (const Node* name = node.child("name")) font.name = doc::tidy(name->attr("val"), 64);
    font.bold = enabled(node.child("b"));
    font.italic = enabled(node.child("i"));
    font.underline = enabled(node.child("u"));
    font.strike = enabled(node.child("strike"));
    font.color = colorOf(node.child("color"), colors);
    return font;
}
std::optional<uint32_t> fillOf(const Node& node, const Colors& colors) {
    if (const Node* pattern = node.child("patternFill")) {
        const auto type = pattern->attr("patternType");
        if (type.empty() || type == "none" || type == "gray125") return std::nullopt;
        const auto ink = colorOf(pattern->child("fgColor"), colors);
        if (type == "solid" || !ink) return ink;
        // Hatches and dots: the ink blended into the background by the pattern's density.
        const double density = type == "gray0625" ? .06 : type == "mediumGray" ? .5 : type.starts_with("light") ? .25
                             : type.starts_with("dark") ? .6 : .4;
        return blend(colorOf(pattern->child("bgColor"), colors).value_or(0xffffff), *ink, density);
    }
    if (const Node* gradient = node.child("gradientFill"))
        if (const Node* stop = gradient->find("color")) return colorOf(stop, colors);
    return std::nullopt;
}
Edge edgeOf(const Node* node, const Colors& colors) {
    Edge edge;
    if (!node) return edge;
    const auto style = node->attr("style");
    if (style.empty() || style == "none") return edge;
    const bool heavy = style == "medium" || style == "thick" || style == "double" || style.starts_with("medium") ||
                       style == "slantDashDot";
    edge.weight = heavy ? 2 : 1;
    edge.color = colorOf(node->child("color"), colors);
    return edge;
}
void readStyles(const Node& root, Workbook& book, Colors& colors) {
    if (const Node* palette = root.child("colors"))
        if (const Node* list = palette->child("indexedColors"))
            for (const Node& entry : list->children)
                if (colors.indexed.size() < 256)
                    colors.indexed.push_back(hexColor(entry.attr("rgb")).value_or(0));
    if (const Node* formats = root.child("numFmts"))
        for (const Node& entry : formats->children)
            if (const auto id = whole(entry.attr("numFmtId")); id && book.numFmts.size() < maxStyles)
                book.numFmts[*id] = doc::tidy(entry.attr("formatCode"), 240);
    if (const Node* fonts = root.child("fonts"))
        for (const Node& entry : fonts->children)
            if (book.fonts.size() < maxStyles) book.fonts.push_back(fontOf(entry, colors));
    if (const Node* fills = root.child("fills"))
        for (const Node& entry : fills->children)
            if (book.fills.size() < maxStyles) book.fills.push_back(fillOf(entry, colors));
    if (const Node* borders = root.child("borders"))
        for (const Node& entry : borders->children)
            if (book.borders.size() < maxStyles)
                book.borders.push_back({edgeOf(entry.child("left"), colors), edgeOf(entry.child("right"), colors),
                                        edgeOf(entry.child("top"), colors), edgeOf(entry.child("bottom"), colors)});
    if (const Node* xfs = root.child("cellXfs")) {
        for (const Node& entry : xfs->children) {
            if (book.formats.size() >= maxStyles) break;
            Format format;
            format.numFmt = whole(entry.attr("numFmtId")).value_or(0);
            format.font = whole(entry.attr("fontId")).value_or(0);
            format.fill = whole(entry.attr("fillId")).value_or(0);
            format.border = whole(entry.attr("borderId")).value_or(0);
            if (const Node* alignment = entry.child("alignment")) {
                const auto h = alignment->attr("horizontal"), v = alignment->attr("vertical");
                format.horizontal = h == "left" || h == "justify" || h == "fill" ? Horizontal::left
                                  : h == "center" || h == "centerContinuous" || h == "distributed" ? Horizontal::center
                                  : h == "right" ? Horizontal::right : Horizontal::general;
                format.vertical = v == "top" || v == "justify" ? Vertical::top
                                : v == "center" || v == "distributed" ? Vertical::center : Vertical::bottom;
                format.wrap = truthy(alignment->attr("wrapText"));
                format.indent = static_cast<uint8_t>(std::min(whole(alignment->attr("indent")).value_or(0), 15u));
            }
            const bool filled = format.fill < book.fills.size() && book.fills[format.fill];
            bool bordered = false;
            if (format.border < book.borders.size()) {
                const Border& b = book.borders[format.border];
                bordered = b.left.weight || b.right.weight || b.top.weight || b.bottom.weight;
            }
            format.visible = filled || bordered;
            book.formats.push_back(format);
        }
    }
}

// ---- package -----------------------------------------------------------------------------------------------------
std::optional<Node> readDom(const Zip& zip, std::string_view path, Budget& budget) {
    const Member* member = zip.find(path);
    if (!member) return std::nullopt;
    auto bytes = zip.read(*member, maxSmallPart, budget);
    if (!bytes) return std::nullopt;
    return doc::parseXml(doc::utf8Text(*bytes));
}

struct Relationship {
    std::string type, target;
};
using Relationships = std::unordered_map<std::string, Relationship>;
std::string relationshipsPart(std::string_view part) {
    const auto slash = part.rfind('/');
    const auto folder = slash == std::string_view::npos ? std::string_view{} : part.substr(0, slash + 1);
    const auto file = slash == std::string_view::npos ? part : part.substr(slash + 1);
    return std::string(folder) + "_rels/" + std::string(file) + ".rels";
}
Relationships relationshipsOf(const Zip& zip, std::string_view part, Budget& budget) {
    Relationships out;
    const auto dom = readDom(zip, relationshipsPart(part), budget);
    const Node* root = dom ? dom->child("Relationships") : nullptr;
    if (!root) return out;
    for (const Node& entry : root->children) {
        if (!entry.is("Relationship") || out.size() >= 4096 || doc::iequals(entry.attr("TargetMode"), "External"))
            continue;
        out.emplace(std::string(entry.attr("Id")),
                    Relationship{std::string(entry.attr("Type")), std::string(entry.attr("Target"))});
    }
    return out;
}
// The part a relationship of `type` (matched by its last path segment) points to, relative to `part`.
std::optional<std::string> targetOfType(const Relationships& rels, std::string_view type, std::string_view part) {
    for (const auto& [id, rel] : rels) {
        const auto slash = rel.type.rfind('/');
        if (slash == std::string::npos || std::string_view(rel.type).substr(slash + 1) != type) continue;
        if (auto path = doc::joinPath(part, rel.target)) return path;
    }
    return std::nullopt;
}

// ---- worksheets --------------------------------------------------------------------------------------------------
struct SheetLimit {
    size_t rows = maxRows;                                   // rows kept
    uint32_t columns = static_cast<uint32_t>(maxColumns);    // columns kept
    bool skipRest = true;        // keep scanning after the last row kept, to find the merged cells that follow the data
    bool dimensionOnly = false;  // stop at <sheetData> when the file declares its dimension
};
// What the sheets read so far hold, which the limits count across the whole workbook.
struct Kept {
    size_t cells{}, chars{};   // cells, and characters of the text they carry
};

class SheetParser {
    // Past the rows that are kept, the sheet is still scanned for the merged cells that follow it, but no further than
    // this, so that one huge sheet leaves time for the others.
    static constexpr size_t maxSkippedRows = 200'000;
    static constexpr uint64_t maxSkipBytes = 16 * MiB;
    Cursor& cur_;
    const Workbook& book_;
    Sheet& sheet_;
    SheetLimit limit_;
    Budget& budget_;
    int64_t& maxShared_;
    Kept& kept_;
    size_t parsed_{}, skipped_{};
    uint64_t skipUntil_{};   // Budget::inflated at which the scan past the rows kept ends
    uint32_t nextRow_ = 1, lastColumn_{};
    bool skipping_{}, stopped_{};

    void track(uint32_t row, uint32_t column) noexcept {
        Range& used = sheet_.used;
        if (used.empty()) {
            used = {row, column, row, column};
            return;
        }
        used.row1 = std::min(used.row1, row);
        used.row2 = std::max(used.row2, row);
        used.column1 = std::min(used.column1, column);
        used.column2 = std::max(used.column2, column);
    }
    uint32_t keep(std::wstring text) {
        if (text.size() > maxCellChars) text.resize(maxCellChars);
        kept_.chars += text.size();
        sheet_.texts.push_back(std::move(text));
        return static_cast<uint32_t>(sheet_.texts.size() - 1);
    }
    void readColumn() {
        if (sheet_.columns.size() >= maxColumnSpans) return;
        const auto first = whole(cur_.attribute(L"min")), last = whole(cur_.attribute(L"max"));
        if (!first || *first < 1 || *first > maxSheetColumn) return;
        ColumnSpan span;
        span.first = *first;
        span.last = std::clamp(last.value_or(*first), *first, maxSheetColumn);
        const auto width = cur_.attribute(L"width");
        span.width = width.empty() ? -1.f : std::clamp(real(ascii(width), -1.f), -1.f, 255.f);
        span.hidden = truthy(cur_.attribute(L"hidden"));
        sheet_.columns.push_back(span);
    }
    void readMerge() {
        Range range;
        if (sheet_.merges.size() < maxMerges && rangeOf(cur_.attribute(L"ref"), range) &&
            (range.row2 > range.row1 || range.column2 > range.column1))
            sheet_.merges.push_back({range.row1, range.column1, range.row2, range.column2});
    }
    void readCell(Row& row) {
        const auto ref = cur_.attribute(L"r");
        uint32_t column = 0, ignored = 0;
        bool valid = true;
        if (ref.empty()) {
            column = lastColumn_ + 1;
            valid = column <= maxSheetColumn;
        } else {
            valid = cellRef(ref, column, ignored);
        }
        if (valid) lastColumn_ = column;
        const uint32_t style = whole(cur_.attribute(L"s")).value_or(0);
        const std::wstring type(cur_.attribute(L"t"));
        std::wstring value, inlineText;
        bool hasValue = false, hasInline = false;
        for (int depth = 1; depth > 0;) {
            const auto event = cur_.next();
            if (event == Cursor::Event::done) {
                stopped_ = true;
                break;
            }
            if (event == Cursor::Event::close) {
                --depth;
            } else if (event == Cursor::Event::open) {
                if (depth == 1 && cur_.name == L"v") {
                    value = cur_.collect(false, maxCellChars + 64);
                    hasValue = true;
                } else if (depth == 1 && cur_.name == L"is") {
                    inlineText = cur_.collect(true, maxCellChars);
                    hasInline = true;
                } else if (depth == 1 && cur_.name == L"f") {
                    cur_.skip();
                } else {
                    ++depth;
                }
            }
        }
        if (stopped_ || !valid) return;   // a cell cut short by the end of the data is not shown
        if (++parsed_ > maxCells) {
            sheet_.truncated = true;
            stopped_ = true;
            return;
        }
        Cell cell;
        cell.column = column;
        cell.style = style;
        // Text is stored only for a cell that will be kept.
        const bool room = column <= limit_.columns && kept_.cells < maxKeptCells && kept_.chars < maxKeptChars;
        const auto store = [&](const std::wstring& text) { return room ? keep(text) : 0u; };
        const auto asNumber = [&](const std::wstring& text) {
            if (const auto n = numberOf(text)) {
                cell.kind = Kind::number;
                cell.number = *n;
            } else if (!text.empty()) {
                cell.kind = Kind::text;
                cell.text = store(text);
            }
        };
        if (type == L"s") {
            const auto index = whole(std::wstring_view(value));
            if (hasValue && index && *index < maxStrings) {
                cell.kind = Kind::shared;
                cell.text = *index;
                maxShared_ = std::max<int64_t>(maxShared_, *index);
            }
        } else if (type == L"str" || type == L"inlineStr") {
            if (hasInline || hasValue) {
                cell.kind = Kind::text;
                cell.text = store(hasInline ? inlineText : value);
            }
        } else if (type == L"b") {
            if (hasValue) {
                cell.kind = Kind::boolean;
                cell.number = numberOf(value).value_or(0) != 0 ? 1 : 0;
            }
        } else if (type == L"e") {
            if (hasValue) {
                cell.kind = Kind::error;
                cell.text = store(value);
            }
        } else if (type == L"d") {
            if (const auto serial = hasValue ? serialOf(ascii(value), book_.date1904) : std::nullopt) {
                cell.kind = Kind::number;
                cell.number = *serial;
            } else if (hasValue) {
                asNumber(value);
            }
        } else if (hasValue) {
            asNumber(value);
        } else if (hasInline) {
            cell.kind = Kind::text;
            cell.text = store(inlineText);
        }
        if (cell.kind == Kind::blank && !book_.format(style).visible) return;
        track(row.number, column);
        if (column > limit_.columns) return;
        if (!room) {
            sheet_.truncated = true;
            stopped_ = true;
            return;
        }
        ++kept_.cells;
        row.cells.push_back(cell);
    }
    void readRow() {
        const auto given = whole(cur_.attribute(L"r"));
        const uint32_t number = given ? *given : nextRow_;
        nextRow_ = number + 1;
        Row entry;
        entry.number = number;
        entry.height = std::clamp(real(ascii(cur_.attribute(L"ht")), 0.f), 0.f, 1000.f);
        entry.hidden = truthy(cur_.attribute(L"hidden"));
        if (skipping_) {
            if (++skipped_ > maxSkippedRows || budget_.inflated > skipUntil_) stopped_ = true;
            cur_.skip();
            return;
        }
        if (number < 1 || number > maxSheetRow) {
            cur_.skip();
            return;
        }
        if (sheet_.rows.size() >= limit_.rows || budget_.spent()) {
            sheet_.truncated = true;
            if (!limit_.skipRest || budget_.spent()) {
                stopped_ = true;
                return;
            }
            skipping_ = true;
            skipUntil_ = budget_.inflated + maxSkipBytes;
            cur_.skip();
            return;
        }
        lastColumn_ = 0;
        for (int depth = 1; depth > 0;) {
            const auto event = cur_.next();
            if (event == Cursor::Event::done) {
                stopped_ = true;
                break;
            }
            if (event == Cursor::Event::close) {
                --depth;
            } else if (event == Cursor::Event::open) {
                if (depth == 1 && cur_.name == L"c") {
                    readCell(entry);
                    if (stopped_) break;
                } else {
                    ++depth;
                }
            }
        }
        if (!entry.cells.empty() || entry.hidden || entry.height > 0) sheet_.rows.push_back(std::move(entry));
    }
    void readData() {
        for (;;) {
            const auto event = cur_.next();
            if (event == Cursor::Event::done) {
                stopped_ = true;
                return;
            }
            if (event == Cursor::Event::close && cur_.name == L"sheetData") return;
            if (event != Cursor::Event::open || cur_.name != L"row") continue;
            readRow();
            if (stopped_) return;
        }
    }
    // Rows and cells may come in any order and repeat; the last duplicate wins.
    void normalize() {
        auto& rows = sheet_.rows;
        const auto byNumber = [](const Row& a, const Row& b) { return a.number < b.number; };
        if (!std::ranges::is_sorted(rows, byNumber)) std::ranges::stable_sort(rows, byNumber);
        size_t out = 0;
        for (size_t i = 0; i < rows.size(); ++i) {
            if (out > 0 && rows[out - 1].number == rows[i].number) {
                Row& into = rows[out - 1];
                into.cells.insert(into.cells.end(), rows[i].cells.begin(), rows[i].cells.end());
                into.hidden = into.hidden || rows[i].hidden;
                if (rows[i].height > 0) into.height = rows[i].height;
            } else {
                if (out != i) rows[out] = std::move(rows[i]);
                ++out;
            }
        }
        rows.resize(out);
        const auto byColumn = [](const Cell& a, const Cell& b) { return a.column < b.column; };
        for (Row& row : rows) {
            auto& cells = row.cells;
            if (!std::ranges::is_sorted(cells, byColumn)) std::ranges::stable_sort(cells, byColumn);
            size_t kept = 0;
            for (size_t i = 0; i < cells.size(); ++i) {
                if (kept > 0 && cells[kept - 1].column == cells[i].column) cells[kept - 1] = cells[i];
                else cells[kept++] = cells[i];
            }
            cells.resize(kept);
        }
    }
public:
    SheetParser(Cursor& cursor, const Workbook& book, Sheet& sheet, const SheetLimit& limit, Budget& budget,
                int64_t& maxShared, Kept& kept)
        : cur_(cursor), book_(book), sheet_(sheet), limit_(limit), budget_(budget), maxShared_(maxShared),
          kept_(kept) {}
    void run() {
        bool viewSeen = false;
        for (;;) {
            const auto event = cur_.next();
            if (event == Cursor::Event::done) break;
            if (event != Cursor::Event::open) continue;
            const std::wstring& name = cur_.name;
            if (name == L"dimension") {
                Range range;
                if (rangeOf(cur_.attribute(L"ref"), range)) sheet_.declared = range;
            } else if (name == L"sheetView" && !viewSeen) {
                viewSeen = true;
                const auto grid = cur_.attribute(L"showGridLines");
                if (grid == L"0" || grid == L"false") sheet_.gridlines = false;
            } else if (name == L"sheetFormatPr") {
                const float width = real(ascii(cur_.attribute(L"defaultColWidth")), -1.f);
                const float height = real(ascii(cur_.attribute(L"defaultRowHeight")), 0.f);
                if (width > 0) sheet_.defaultColumn = std::min(width, 255.f);
                if (height > 0) sheet_.defaultRow = std::min(height, 409.f);
            } else if (name == L"col") {
                readColumn();
            } else if (name == L"sheetData") {
                if (limit_.dimensionOnly && !sheet_.declared.empty()) break;
                readData();
                if (stopped_) break;
            } else if (name == L"mergeCell") {
                readMerge();
            }
        }
        if (stopped_ && budget_.spent()) sheet_.truncated = true;
        normalize();
    }
};

void loadSheet(const Zip& zip, Budget& budget, const Workbook& book, Sheet& sheet, const std::string& path,
               const SheetLimit& limit, int64_t& maxShared, Kept& kept) {
    const Member* member = path.empty() ? nullptr : zip.find(path);
    if (!member) {
        sheet.failed = true;
        return;
    }
    sheet.loaded = true;
    if (budget.spent()) {
        sheet.truncated = true;
        return;
    }
    auto xml = zip.xml(*member, maxPart, budget);
    if (!xml) {
        sheet.failed = true;
        sheet.loaded = false;
        return;
    }
    Cursor cursor(std::move(*xml));
    SheetParser(cursor, book, sheet, limit, budget, maxShared, kept).run();
}

void readSharedStrings(const Zip& zip, Budget& budget, Workbook& book, const std::string& path, int64_t maxIndex) {
    const Member* member = zip.find(path);
    if (!member) return;
    auto xml = zip.xml(*member, maxPart, budget);
    if (!xml) return;
    Cursor cursor(std::move(*xml));
    size_t chars = 0;
    while (static_cast<int64_t>(book.strings.size()) <= maxIndex) {
        const auto event = cursor.next();
        if (event == Cursor::Event::done) break;
        if (event != Cursor::Event::open || cursor.name != L"si") continue;
        std::wstring text = cursor.collect(true, maxCellChars);
        chars += text.size();
        book.strings.push_back(std::move(text));
        if (chars > maxStringChars || book.strings.size() >= maxStrings) break;
    }
}

std::string clipped(std::string text) {
    if (text.size() > 2000) text.resize(2000);
    return text;
}
void readDocumentProperties(const Zip& zip, Budget& budget, Workbook& book) {
    if (const auto core = readDom(zip, "docProps/core.xml", budget)) {
        const auto text = [&](std::string_view name) {
            const Node* node = core->find(name);
            return node ? clipped(node->content()) : std::string();
        };
        book.title = text("title");
        book.creator = text("creator");
        book.modifiedBy = text("lastModifiedBy");
        book.created = text("created");
        book.modified = text("modified");
    }
    if (const auto app = readDom(zip, "docProps/app.xml", budget))
        if (const Node* node = app->find("Application")) book.application = clipped(node->content());
}

// ---- password-protected workbooks --------------------------------------------------------------------------------
// An encrypted workbook is an OLE compound file holding an "EncryptedPackage" stream. Looks for that name in the
// directory, following its sector chain for at most 64 sectors.
bool holdsEncryptedPackage(const IByteStream& stream) noexcept try {
    constexpr unsigned char magic[8]{0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1};
    auto header = stream.read(0, 512);
    if (!header || header->size() < 512) return false;
    const Bytes h = *header;
    for (size_t i = 0; i < 8; ++i)
        if (octet(h, i) != magic[i]) return false;
    const auto le16 = [](Bytes b, size_t i) { return octet(b, i) | octet(b, i + 1) << 8; };
    const auto le32 = [&](Bytes b, size_t i) { return static_cast<uint32_t>(le16(b, i)) | static_cast<uint32_t>(le16(b, i + 2)) << 16; };
    const unsigned shift = le16(h, 0x1e);
    if (shift != 9 && shift != 12) return false;
    const size_t sector = size_t{1} << shift;
    const auto nextSector = [&](uint32_t current) -> std::optional<uint32_t> {
        const size_t perSector = sector / 4, which = current / perSector;
        if (which >= 109) return std::nullopt;
        const uint32_t fat = le32(h, 0x4c + 4 * which);
        if (fat >= 0xfffffffa) return std::nullopt;
        auto entry = stream.read((uint64_t{fat} + 1) * sector + (current % perSector) * 4, 4);
        if (!entry || entry->size() < 4) return std::nullopt;
        return le32(*entry, 0);
    };
    constexpr std::u16string_view wanted = u"EncryptedPackage";
    uint32_t current = le32(h, 0x30);
    for (int step = 0; step < 64 && current < 0xfffffffa; ++step) {
        auto data = stream.read((uint64_t{current} + 1) * sector, sector);
        if (!data) return false;
        const Bytes d = *data;
        for (size_t at = 0; at + 128 <= d.size(); at += 128) {
            if (le16(d, at + 64) != (wanted.size() + 1) * 2) continue;
            bool same = true;
            for (size_t i = 0; i < wanted.size() && same; ++i)
                same = le16(d, at + 2 * i) == static_cast<unsigned>(wanted[i]);
            if (same) return true;
        }
        const auto next = nextSector(current);
        if (!next) return false;
        current = *next;
    }
    return false;
} catch (...) {
    return false;
}
}

Result<std::shared_ptr<const Workbook>> readWorkbook(const Document& doc, Depth depth) try {
    if (!doc.stream) return fail("Missing stream", E_POINTER);
    auto book = std::make_shared<Workbook>();
    auto zip = Zip::open(doc.stream);
    if (!zip) {
        if (!holdsEncryptedPackage(*doc.stream)) return std::unexpected(zip.error());
        book->encrypted = true;
        return std::shared_ptr<const Workbook>(std::move(book));
    }
    Budget budget;
    budget.deadline = GetTickCount64() + timeLimit(depth);

    const auto packageRels = relationshipsOf(*zip, {}, budget);
    const std::string mainPart =
        targetOfType(packageRels, "officeDocument", "[Content_Types].xml").value_or("xl/workbook.xml");
    const auto workbookDom = readDom(*zip, mainPart, budget);
    const Node* workbook = workbookDom ? workbookDom->child("workbook") : nullptr;
    if (!workbook) return fail("Not an Open XML workbook");
    const auto rels = relationshipsOf(*zip, mainPart, budget);
    if (const Node* properties = workbook->child("workbookPr")) book->date1904 = truthy(properties->attr("date1904"));
    if (const Node* protection = workbook->child("workbookProtection"))
        book->locked = truthy(protection->attr("lockStructure"));
    book->macros = zip->find("xl/vbaProject.bin") != nullptr;
    readDocumentProperties(*zip, budget, *book);

    if (depth != Depth::properties) {
        Colors colors;
        if (const auto path = targetOfType(rels, "theme", mainPart))
            if (const auto theme = readDom(*zip, *path, budget)) readTheme(*theme, colors);
        const auto stylesPath = targetOfType(rels, "styles", mainPart).value_or("xl/styles.xml");
        if (const auto styles = readDom(*zip, stylesPath, budget))
            if (const Node* root = styles->child("styleSheet")) readStyles(*root, *book, colors);
    }

    std::vector<std::string> paths;
    if (const Node* list = workbook->child("sheets")) {
        for (const Node& entry : list->children) {
            if (!entry.is("sheet") || book->sheets.size() >= maxSheets) continue;
            Sheet sheet;
            sheet.name = doc::tidy(entry.attr("name"), 80);
            if (sheet.name.empty()) sheet.name = L"Sheet" + std::to_wstring(book->sheets.size() + 1);
            const auto state = entry.attr("state");
            sheet.hidden = state == "hidden" || state == "veryHidden";
            std::string path = "xl/worksheets/sheet" + std::to_string(book->sheets.size() + 1) + ".xml";
            if (const auto found = rels.find(std::string(entry.attr("id"))); found != rels.end()) {
                const std::string_view type = found->second.type;
                const auto kind = type.substr(type.rfind('/') + 1);
                sheet.part = kind == "chartsheet" ? Part::chart : kind == "dialogsheet" ? Part::dialog
                           : kind == "macrosheet" ? Part::macro : Part::worksheet;
                path = doc::joinPath(mainPart, found->second.target).value_or(std::string());
            }
            paths.push_back(std::move(path));
            book->sheets.push_back(std::move(sheet));
        }
    }

    int64_t maxShared = -1;
    Kept kept;
    bool first = true;
    for (size_t i = 0; i < book->sheets.size(); ++i) {
        Sheet& sheet = book->sheets[i];
        if (sheet.part != Part::worksheet || sheet.hidden) continue;
        if (depth == Depth::thumbnail && !first) break;
        first = false;
        SheetLimit limit;
        if (depth == Depth::thumbnail) limit = {40, 12, false, false};
        else if (depth == Depth::properties) limit = {1000, static_cast<uint32_t>(maxColumns), false, true};
        loadSheet(*zip, budget, *book, sheet, paths[i], limit, maxShared, kept);
    }
    if (maxShared >= 0 && depth != Depth::properties) {
        // The strings are read last, after the sheets that use them: they get a moment of their own even when the
        // sheets used up the time or the inflation budget.
        Budget own;
        own.deadline = std::max(budget.deadline, GetTickCount64() + 1500);
        readSharedStrings(*zip, own, *book, targetOfType(rels, "sharedStrings", mainPart).value_or("xl/sharedStrings.xml"), maxShared);
    }
    return std::shared_ptr<const Workbook>(std::move(book));
} catch (const std::bad_alloc&) {
    return fail("Out of memory while reading the workbook", E_OUTOFMEMORY);
} catch (const wil::ResultException& e) {
    return fail("Corrupt or unsupported workbook", e.GetErrorCode());
} catch (const std::exception&) {
    return fail("Corrupt or unsupported workbook", E_FAIL);
}

Result<wil::com_ptr<IWICBitmapSource>> embeddedThumbnail(const Document& doc) try {
    if (!doc.stream) return fail("Missing stream", E_POINTER);
    auto zip = Zip::open(doc.stream);
    if (!zip) return std::unexpected(zip.error());
    Budget budget;
    budget.deadline = GetTickCount64() + timeLimit(Depth::thumbnail);
    std::vector<std::string> names;
    const auto rels = relationshipsOf(*zip, {}, budget);
    if (const auto path = targetOfType(rels, "thumbnail", "[Content_Types].xml")) names.push_back(*path);
    for (const char* name : {"docProps/thumbnail.jpeg", "docProps/thumbnail.jpg", "docProps/thumbnail.png"}) names.emplace_back(name);
    for (const auto& name : names) {
        const Member* member = zip->find(name);
        if (!member || !isImageName(name)) continue;
        auto bytes = zip->read(*member, 8 * MiB, budget);
        if (!bytes) continue;
        if (auto image = decodeImage(*bytes)) return image;
    }
    return fail("The workbook has no thumbnail", WINCODEC_ERR_COMPONENTNOTFOUND);
} catch (const std::bad_alloc&) {
    return fail("Out of memory while reading the workbook", E_OUTOFMEMORY);
} catch (const wil::ResultException& e) {
    return fail("Corrupt or unsupported workbook", e.GetErrorCode());
}
}
