#include "rich_rtf_build.h"
#include <cmath>
#include <cstdlib>

namespace eve::rich::rtf {
namespace {
constexpr size_t kNodeLimit = kMaxNodes - 16;   // room for the wrappers the reader adds around the content
constexpr size_t kMaxBoxes = 8;                 // text boxes inside text boxes
constexpr size_t kMaxCells = 64;                // per row
constexpr size_t kMaxRows = 20'000;             // per table
constexpr size_t kMaxEdges = 128;               // distinct column edges of one table
constexpr int kSnap = 30;                       // twips: cell edges this close are one column edge
constexpr int kDefaultSize = 24;                // \fs of text that names none
constexpr double kBaseHalfPoints = 19.5;        // the renderer's body text (13 px) in half-points: the unit of exact line heights
constexpr wchar_t kNbsp = 0x00A0;
constexpr const wchar_t* kRule = L"#808080";    // the colour of "automatic" borders

int px(int twips) noexcept { return (twips + (twips >= 0 ? 7 : -7)) / 15; }
std::wstring pixels(int value) { return std::to_wstring(value) + L"px"; }
std::wstring hex(uint32_t rgb) { return std::format(L"#{:06x}", rgb & 0xFFFFFF); }

std::wstring number(double value) {
    auto text = std::format(L"{:.2f}", value);
    while (text.back() == L'0') text.pop_back();
    if (text.back() == L'.') text.pop_back();
    return text;
}

void put(std::wstring& css, std::wstring_view name, std::wstring_view value) {
    if (!css.empty()) css += L';';
    css += name;
    css += L':';
    css += value;
}

void putBorder(std::wstring& css, std::wstring_view side, const Border& border) {
    if (!border.on) return;
    const int width = std::clamp(px(border.width), 1, 4);
    put(css, std::format(L"border-{}", side), std::format(L"{}px solid {}", width, border.color ? hex(border.color) : kRule));
}

size_t nearest(const std::vector<int>& edges, int value) noexcept {
    const auto it = std::ranges::lower_bound(edges, value);
    if (it == edges.begin()) return 0;
    if (it == edges.end()) return edges.size() - 1;
    const auto before = it - 1;
    return value - *before <= *it - value ? static_cast<size_t>(before - edges.begin()) : static_cast<size_t>(it - edges.begin());
}

void addEdge(std::vector<int>& edges, int value) {
    if (!edges.empty()) {
        const size_t at = nearest(edges, value);
        if (std::abs(edges[at] - value) <= kSnap) return;
    }
    edges.insert(std::ranges::lower_bound(edges, value), value);
}

struct Indent {
    int left{};
    int first{};
    int marker{};   // width of the list label, 0 when there is none
};
Indent indentOf(const ParaFormat& format, int markerEstimate) noexcept {
    Indent indent{px(format.left), px(format.first), 0};
    if (markerEstimate > 0) {
        if (const int hang = indent.first < 0 ? -indent.first : 0; hang > 0) {
            indent.marker = std::max(hang, markerEstimate);
        } else {
            // no hanging indent to hold the label: give it a column of its own in front of the text
            indent.marker = std::max(24, markerEstimate);
            indent.left += indent.marker;
            indent.first -= indent.marker;
        }
    }
    if (indent.left + indent.first < 0) indent.left = -indent.first;
    return indent;
}
}

Builder::Builder(const Resources& resources, bool counting, int bodySize)
    : resources_(resources), counting_(counting), body_(std::clamp(bodySize, 1, 1000)) {
    rtf_ = makeElement("div", {{"class", L"rtf"}});
    Frame root;
    root.container = rtf_.get();
    frames_.push_back(std::move(root));
}

bool Builder::reserve(size_t nodes) {
    if (nodes_ + nodes > kNodeLimit) {
        full_ = true;
        return false;
    }
    nodes_ += nodes;
    return true;
}

int Builder::dominantSize() const noexcept {
    size_t best = 0;
    int size = kDefaultSize;
    for (size_t i = 1; i < histogram_.size(); ++i)
        if (histogram_[i] > best) {
            best = histogram_[i];
            size = static_cast<int>(i);
        }
    return size;
}

void Builder::count(std::wstring_view text, const CharFormat& format) {
    int size = format.rtl ? format.complexSize : format.size;
    if (size <= 0) size = kDefaultSize;
    const auto letters = static_cast<size_t>(std::ranges::count_if(text, [](wchar_t c) { return c != L' '; }));
    histogram_[static_cast<size_t>(std::min(size, 1000))] += letters;
    seen_ += letters;
}

Builder::Style Builder::styleOf(const CharFormat& format, std::wstring_view text) const {
    Style style;
    style.font = format.rtl ? format.complexFont : format.font;
    if (style.font < 0) style.font = resources_.defaultFont;
    style.size = format.rtl ? format.complexSize : format.size;
    if (style.size <= 0) style.size = kDefaultSize;
    style.color = format.color;
    style.back = format.back;
    style.spacing = format.spacing;
    style.bold = format.bold;
    style.italic = format.italic;
    style.underline = format.underline;
    style.strike = format.strike;
    style.caps = format.caps;
    style.smallCaps = format.smallCaps;
    style.rtl = format.rtl;
    style.script = format.script;
    if (const Font* font = resources_.font(style.font); font && font->symbol != SymbolFont::none)
        style.symbol = std::ranges::any_of(text, [](wchar_t c) { return c >= 0xF000 && c <= 0xF0FF; });
    return style;
}

std::wstring Builder::runStyle(const Style& style) const {
    std::wstring css;
    // The face of a symbol font is only wanted for the glyphs that have no Unicode character of their own.
    if (const Font* font = resources_.font(style.font);
        font && !font->name.empty() && (font->symbol == SymbolFont::none || style.symbol))
        put(css, L"font-family", L"'" + font->name + L"', " + font->generic);
    if (style.size != body_) {
        if (const double em = std::clamp(static_cast<double>(style.size) / body_, 0.3, 10.0); std::abs(em - 1.0) >= 0.005)
            put(css, L"font-size", number(em) + L"em");
    }
    if (style.color) put(css, L"color", hex(style.color));
    if (style.back) put(css, L"background-color", hex(style.back));
    if (style.spacing) put(css, L"letter-spacing", number(std::clamp(style.spacing / 15.0, -20.0, 50.0)) + L"px");
    if (style.caps) put(css, L"text-transform", L"uppercase");
    if (style.smallCaps) put(css, L"font-variant", L"small-caps");
    return css;
}

Node* Builder::host(Frame& f) {
    if (f.rowOpen) {
        if (f.cellDiscard || f.rowDiscard) return nullptr;
        if (!f.cell) {
            if (f.row.cells.size() >= kMaxCells) {
                f.cellDiscard = true;
                clipped_ = true;
                return nullptr;
            }
            if (!reserve(1)) return nullptr;
            f.cell = makeElement("td");
        }
        return f.cell.get();
    }
    flushTable(f);
    return f.container;
}

Node* Builder::openLine(Frame& f) {
    if (!f.p) {
        Node* parent = host(f);
        if (!parent || !reserve(1)) return nullptr;
        f.p = &parent->add(makeElement("p"));
        f.line = f.p;
        f.lastText = nullptr;
        f.afterBreak = false;
    }
    if (!f.link.empty() && f.line == f.p) openLink(f);
    return f.line;
}

void Builder::openLink(Frame& f) {
    if (!reserve(1)) return;
    f.line = &f.p->add(makeElement("a", {{"href", f.link}}));
    f.lastText = nullptr;
}

void Builder::resetParagraph(Frame& f) {
    f.p = nullptr;
    f.line = nullptr;
    f.lastText = nullptr;
    f.space = true;
    f.visible = false;
    f.marked = false;
    f.markerText.clear();
}

void Builder::place(Frame& f, NodePtr node) {
    f.afterBreak = false;
    f.container->add(std::move(node));
}

void Builder::text(std::wstring_view text, const CharFormat& format) {
    if (text.empty() || full_) return;
    if (counting_) return count(text, format);
    Frame& f = frame();
    Node* line = openLine(f);
    if (!line) return;
    const Style style = styleOf(format, text);

    std::wstring out;
    out.reserve(text.size());
    bool space = f.space;
    bool visible = false;
    for (const wchar_t c : text) {
        if (c == L' ') {
            // A blank after a blank, or at the start of a line, would vanish when the renderer collapses white space.
            out.push_back(space ? kNbsp : L' ');
            space = !space;
        } else {
            out.push_back(c);
            space = false;
            visible = true;
        }
    }
    f.space = space;
    if (visible) {
        f.visible = true;
        ++seen_;
    }

    if (f.lastText && f.lastStyle == style) {
        f.lastText->text += out;
        return;
    }
    const std::wstring css = runStyle(style);
    const bool wrapped = !css.empty() || style.rtl;
    if (!reserve(1 + (wrapped ? 1 : 0) + style.bold + style.italic + style.underline + style.strike + (style.script ? 1 : 0)))
        return;
    Node* at = line;
    const auto wrap = [&](const char* tag, std::vector<Attribute> attributes = {}) {
        at = &at->add(makeElement(tag, std::move(attributes)));
    };
    if (wrapped) {
        std::vector<Attribute> attributes;
        if (!css.empty()) attributes.push_back({"style", css});
        if (style.rtl) attributes.push_back({"dir", L"rtl"});
        wrap("span", std::move(attributes));
    }
    if (style.bold) wrap("b");
    if (style.italic) wrap("i");
    if (style.underline) wrap("u");
    if (style.strike) wrap("s");
    if (style.script) wrap(style.script > 0 ? "sup" : "sub");
    f.lastText = &at->add(makeText(std::move(out)));
    f.lastStyle = style;
}

void Builder::tab() {
    if (counting_ || full_) return;
    Frame& f = frame();
    Node* line = openLine(f);
    if (!line || !reserve(2)) return;
    Node& span = line->add(makeElement("span", {{"style", L"display:inline-block;width:32px"}}));
    span.add(makeText(std::wstring(1, kNbsp)));
    f.lastText = nullptr;
    f.space = false;
    f.visible = true;
}

void Builder::lineBreak() {
    if (counting_ || full_) return;
    Frame& f = frame();
    Node* line = openLine(f);
    if (!line || !reserve(1)) return;
    line->add(makeElement("br"));
    f.lastText = nullptr;
    f.space = true;
    f.visible = true;
}

void Builder::picture(Image image) {
    if (full_) return;
    ++seen_;
    if (counting_) return;
    Frame& f = frame();
    Node* line = openLine(f);
    if (!line || !reserve(1)) return;
    Node& img = line->add(makeElement("img"));
    img.attributes.push_back({"src", std::move(image.source)});
    img.attributes.push_back({"width", std::to_wstring(image.width)});
    img.attributes.push_back({"height", std::to_wstring(image.height)});
    img.attributes.push_back({"style", L"max-width:100%;height:auto"});
    f.lastText = nullptr;
    f.space = false;
    f.visible = true;
}

void Builder::missingPicture() {
    if (full_) return;
    ++seen_;
    if (counting_) return;
    Frame& f = frame();
    Node* line = openLine(f);
    if (!line || !reserve(2)) return;
    Node& span = line->add(makeElement("span", {{"style", L"color:#8c959f"}}));
    span.add(makeText(L"[image]"));
    f.lastText = nullptr;
    f.space = false;
    f.visible = true;
}

void Builder::anchor(const std::wstring& name) {
    if (counting_ || full_ || name.empty()) return;
    Frame& f = frame();
    if (!openLine(f) || !reserve(1)) return;
    f.p->add(makeElement("a", {{"id", name}}));
    f.lastText = nullptr;
}

void Builder::beginLink(std::wstring href) {
    if (counting_ || full_) return;
    Frame& f = frame();
    if (!f.link.empty() || href.empty()) return;
    f.link = std::move(href);
    f.lastText = nullptr;
}

void Builder::endLink() {
    if (counting_) return;
    Frame& f = frame();
    f.link.clear();
    f.lastText = nullptr;
    if (f.p) f.line = f.p;
}

void Builder::marker(std::wstring text, const CharFormat& format) {
    if (counting_ || full_ || text.empty()) return;
    Frame& f = frame();
    std::ranges::replace(text, L' ', kNbsp);
    f.marked = true;
    f.markerText = std::move(text);
    f.markerStyle = styleOf(format, {});
    f.visible = true;
}

void Builder::styleParagraph(Node& p, const ParaFormat& format, int markerWidth) {
    const Indent indent = indentOf(format, markerWidth);
    std::wstring css;
    put(css, L"margin-top", pixels(std::max(0, px(format.before))));
    put(css, L"margin-bottom", pixels(std::max(0, px(format.after))));
    if (indent.left) put(css, L"margin-left", pixels(indent.left));
    if (const int right = px(format.right); right > 0) put(css, L"margin-right", pixels(right));
    if (indent.first) put(css, L"text-indent", pixels(indent.first));
    if (format.align || format.rtl) {
        static constexpr const wchar_t* kAlign[] = {L"left", L"center", L"right", L"justify"};
        put(css, L"text-align", kAlign[std::min<int>(format.align, 3)]);
    }
    if (format.lineValue > 0 && format.lineMultiple == 1) {
        // Word's "1.15 lines" is the renderer's own spacing; anything looser is scaled to the renderer's taller lines.
        if (const double lines = format.lineValue / 240.0; lines > 1.2)
            put(css, L"line-height", number(std::min(lines * 1.3, 3.0)));
    } else if (format.lineValue < 0) {
        const double exact = -static_cast<double>(format.lineValue) / 15.0 * (kBaseHalfPoints / body_);
        put(css, L"line-height", number(std::clamp(exact, 6.0, 300.0)) + L"px");
    }
    static constexpr const wchar_t* kSide[] = {L"top", L"left", L"bottom", L"right"};
    bool boxed = false;
    for (size_t i = 0; i < 4; ++i) {
        putBorder(css, kSide[i], format.border[i]);
        boxed |= format.border[i].on;
    }
    const uint32_t fill = fillColor(format.shade);
    if (boxed || fill) put(css, L"padding", L"2px 4px");
    if (fill) put(css, L"background-color", hex(fill));
    p.attributes.push_back({"style", std::move(css)});
    if (format.rtl) p.attributes.push_back({"dir", L"rtl"});
}

void Builder::closeParagraph(Frame& f, const ParaFormat& format) {
    if (!f.p) {
        if (f.afterBreak && !f.marked) {
            // what is left of the paragraph that held a page break is not a line of its own
            f.afterBreak = false;
            resetParagraph(f);
            return;
        }
        // the paragraph mark that ends a row after its last cell is not a line of its own either
        if (f.rowOpen && !f.marked && f.cellIndex >= f.def.cells.size()) return resetParagraph(f);
        Node* parent = host(f);
        if (!parent || !reserve(1)) return resetParagraph(f);
        f.p = &parent->add(makeElement("p"));
        f.afterBreak = false;
    }
    if (!f.visible && reserve(1)) f.p->add(makeElement("br"));   // keeps the height of an empty paragraph
    int estimate = 0;
    if (f.marked && reserve(2)) {
        estimate = std::max(12, 6 * static_cast<int>(f.markerText.size()) + 4);
        std::wstring css = L"display:inline-block;width:" + pixels(indentOf(format, estimate).marker) + L";text-indent:0;text-align:left";
        if (f.markerStyle.bold) css += L";font-weight:bold";
        if (f.markerStyle.italic) css += L";font-style:italic";
        if (f.markerStyle.color) css += L";color:" + hex(f.markerStyle.color);
        auto span = makeElement("span", {{"style", std::move(css)}});
        span->add(makeText(std::move(f.markerText)));
        f.p->children.insert(f.p->children.begin(), std::move(span));
    }
    styleParagraph(*f.p, format, estimate);
    Node* parent = f.rowOpen ? f.cell.get() : f.container;
    for (auto& box : f.deferred)
        if (parent) parent->add(std::move(box));
    f.deferred.clear();
    resetParagraph(f);
}

void Builder::endParagraph(const ParaFormat& format) {
    if (counting_ || full_) return;
    closeParagraph(frame(), format);
}

void Builder::pageBreak(const ParaFormat& format, bool section) {
    if (counting_ || full_) return;
    Frame& f = frame();
    if (f.rowOpen || frames_.size() > 1) {   // in a cell or a text box a break only ends the paragraph
        if (f.p) closeParagraph(f, format);
        return;
    }
    if (f.p || f.marked) closeParagraph(f, format);
    flushTable(f);
    f.afterBreak = true;
    const auto& kids = f.container->children;
    if (kids.empty()) return;
    if (kids.back()->tag == "hr") {
        f.sectionBreak = nullptr;
        return;
    }
    if (!reserve(1)) return;
    Node& rule = f.container->add(makeElement("hr"));
    f.sectionBreak = section ? &rule : nullptr;
}

void Builder::continuousSection() {
    if (counting_ || frames_.size() != 1) return;
    Frame& f = frame();
    auto& kids = f.container->children;
    if (f.sectionBreak && !kids.empty() && kids.back().get() == f.sectionBreak) {
        kids.pop_back();
        --nodes_;
    }
    f.sectionBreak = nullptr;
}

bool Builder::inRow() const noexcept { return !counting_ && frames_.back().rowOpen; }

void Builder::beginRow(const RowDef& def, const ParaFormat& format) {
    if (counting_ || full_) return;
    Frame& f = frame();
    if (f.rowOpen || def.cells.empty()) return;
    if (f.p || f.marked) closeParagraph(f, format);
    f.rowOpen = true;
    f.row = Row{};
    f.row.header = def.header;
    f.row.left = def.left;
    f.row.gap = def.gap;
    std::ranges::copy(def.border, f.row.border);
    f.def = def;
    f.cellIndex = 0;
    f.cell.reset();
    f.cellDiscard = false;
    f.rowDiscard = f.rows.size() >= kMaxRows;
    if (f.rowDiscard) clipped_ = true;
}

void Builder::finishCell(Frame& f) {
    const size_t index = f.cellIndex++;
    if (f.cell && !f.rowDiscard) {
        Cell cell;
        cell.node = std::move(f.cell);
        const bool defined = index < f.def.cells.size();
        if (defined) cell.def = f.def.cells[index];
        cell.left = f.row.cells.empty() ? f.def.left : f.row.cells.back().right;
        cell.right = std::max(defined ? cell.def.right : cell.left + 1440, cell.left + 1);
        f.row.cells.push_back(std::move(cell));
    }
    f.cell.reset();
    f.cellDiscard = false;
}

void Builder::endCell(const ParaFormat& format) {
    if (counting_ || full_) return;
    Frame& f = frame();
    if (!f.rowOpen) return closeParagraph(f, format);
    const bool hasParagraphs = f.cell && !f.cell->children.empty();
    if (f.p || f.marked || (!hasParagraphs && !f.cellDiscard)) closeParagraph(f, format);   // an empty cell keeps one line
    finishCell(f);
}

void Builder::endRow(const ParaFormat& format) {
    if (counting_ || full_) return;
    Frame& f = frame();
    if (!f.rowOpen) return;
    if (f.p || f.marked || (f.cell && !f.cell->children.empty())) endCell(format);   // text after the last \cell is a cell too
    f.rowOpen = false;
    f.cell.reset();
    Row row = std::move(f.row);
    f.row = Row{};
    if (f.rowDiscard || row.cells.empty()) return;

    // cells merged horizontally become one wide cell
    std::vector<Cell> cells;
    for (auto& cell : row.cells) {
        if (cell.def.hmerge == 2 && !cells.empty() && cells.back().def.hmerge == 1) {
            cells.back().right = cell.right;
            continue;
        }
        cells.push_back(std::move(cell));
    }
    row.cells = std::move(cells);

    std::vector<int> edges = f.edges;
    const auto add = [&](std::vector<int>& into) {
        addEdge(into, row.cells.front().left);
        for (const auto& cell : row.cells) addEdge(into, cell.right);
    };
    add(edges);
    if (edges.size() > kMaxEdges) {
        flushTable(f);
        edges.clear();
        add(edges);
    }
    if (!reserve(f.rows.empty() ? 4 : 1)) return;
    f.edges = std::move(edges);
    f.rows.push_back(std::move(row));
}

void Builder::flushTable(Frame& f) {
    if (f.rows.empty()) return;
    const size_t columns = f.edges.size() > 1 ? f.edges.size() - 1 : 1;
    NodePtr table = makeElement("table");
    std::wstring css = L"border-collapse:collapse";
    const Row& lead = f.rows.front();
    if (const int indent = px(lead.left + lead.gap); indent >= 8) css += L";margin-left:" + pixels(indent);
    table->attributes.push_back({"style", std::move(css)});

    struct Anchor {
        Node* cell;
        int rows;
        size_t from;
        size_t to;
    };
    std::vector<Anchor> anchors;
    std::vector<int> anchored(columns, -1);   // per grid column: the cell above that a vertical merge continues
    Node* head = nullptr;
    Node* body = nullptr;
    bool inHead = true;
    for (size_t r = 0; r < f.rows.size(); ++r) {
        Row& row = f.rows[r];
        const bool header = inHead && row.header;
        if (!header) inHead = false;
        Node*& group = header ? head : body;
        if (!group) group = &table->add(makeElement(header ? "thead" : "tbody"));
        Node& tr = group->add(makeElement("tr"));
        for (size_t c = 0; c < row.cells.size(); ++c) {
            Cell& cell = row.cells[c];
            const size_t from = std::min(nearest(f.edges, cell.left), columns - 1);
            const size_t to = std::clamp(nearest(f.edges, cell.right), from + 1, columns);
            if (cell.def.vmerge == 2 && anchored[from] >= 0 && anchors[static_cast<size_t>(anchored[from])].from == from &&
                anchors[static_cast<size_t>(anchored[from])].to == to) {
                ++anchors[static_cast<size_t>(anchored[from])].rows;
                continue;
            }
            Node& td = *cell.node;
            if (header) td.tag = "th";
            if (to - from > 1) td.attributes.push_back({"colspan", std::to_wstring(to - from)});

            std::wstring style;
            if (header) style = L"font-weight:normal;text-align:left";
            put(style, L"width", pixels(std::max(1, px(cell.right - cell.left))));
            const auto pick = [](const Border& own, const Border& fallback) { return own.on ? own : fallback; };
            const bool lastRow = r + 1 == f.rows.size();
            putBorder(style, L"top", pick(cell.def.border[0], row.border[r == 0 ? 0 : 4]));
            putBorder(style, L"left", pick(cell.def.border[1], row.border[c == 0 ? 1 : 5]));
            putBorder(style, L"bottom", pick(cell.def.border[2], row.border[lastRow ? 2 : 4]));
            putBorder(style, L"right", pick(cell.def.border[3], row.border[c + 1 == row.cells.size() ? 3 : 5]));
            if (const uint32_t fill = fillColor(cell.def.shade)) put(style, L"background-color", hex(fill));
            if (cell.def.valign == 1) put(style, L"vertical-align", L"middle");
            else if (cell.def.valign == 2) put(style, L"vertical-align", L"bottom");
            put(style, L"padding", L"2px 6px");
            td.attributes.push_back({"style", std::move(style)});

            if (cell.def.vmerge == 1) anchors.push_back({&td, 1, from, to});
            for (size_t column = from; column < to; ++column)
                anchored[column] = cell.def.vmerge == 1 ? static_cast<int>(anchors.size()) - 1 : -1;
            tr.add(std::move(cell.node));
        }
    }
    for (const auto& anchor : anchors)
        if (anchor.rows > 1) anchor.cell->attributes.push_back({"rowspan", std::to_wstring(anchor.rows)});
    f.rows.clear();
    f.edges.clear();
    place(f, std::move(table));
}

bool Builder::beginBox() {
    if (depth_ >= kMaxBoxes) return false;
    if (counting_) {
        ++depth_;
        return true;
    }
    if (full_ || !reserve(1)) return false;
    Frame box;
    box.box = makeElement("div", {{"style", L"border:1px solid #8c959f;padding:4px"}});
    box.container = box.box.get();
    frames_.push_back(std::move(box));
    ++depth_;
    return true;
}

void Builder::finishFrame(Frame& f, const ParaFormat& format) {
    if (f.rowOpen) endRow(format);
    else if (f.p || f.marked) closeParagraph(f, format);
    flushTable(f);
}

void Builder::endBox(const ParaFormat& format) {
    if (depth_ == 0) return;
    --depth_;
    if (counting_ || frames_.size() < 2) return;
    finishFrame(frame(), format);
    NodePtr box = std::move(frame().box);
    frames_.pop_back();
    if (box->children.empty()) return;
    Frame& parent = frame();
    if (parent.p) {
        parent.deferred.push_back(std::move(box));
    } else if (Node* into = host(parent)) {
        parent.afterBreak = false;
        into->add(std::move(box));
    }
}

void Builder::finish(const ParaFormat& format) {
    if (counting_) return;
    while (frames_.size() > 1) endBox(format);
    finishFrame(frame(), format);
    auto& kids = frame().container->children;
    while (!kids.empty() && kids.back()->tag == "hr") {
        kids.pop_back();
        --nodes_;
    }
}

Tree Builder::take() {
    Tree tree;
    tree.root = makeElement("#document");
    tree.root->add(std::move(rtf_));
    tree.truncated = full_ || clipped_;
    return tree;
}
}
