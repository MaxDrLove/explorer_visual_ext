#include "rich_box.h"
#include "graphics.h"
#include "struct_flow.h"
#include "tools.h"
#include <algorithm>
#include <cmath>

// Box tree builder: DOM + computed styles -> boxes. Inline content (text, inline elements, images, inline-blocks) of a
// block container is gathered into anonymous paragraphs; blocks found inside inline elements split the paragraph.
namespace eve::rich {
namespace {
constexpr size_t kMaxBoxes = 60'000, kMaxTableCells = 20'000, kMaxParagraphChars = 100'000;
constexpr size_t kMaxParagraphCost = 240'000, kMaxCodeLineCost = 4000, kMaxMarks = 8;
constexpr size_t kMaxCodeLines = 60'000, kMaxCodeLine = 2000;
constexpr size_t kMaxImageBytes = 8 * MiB, kMaxImagePixels = 1'500'000, kMaxImageCount = 48, kMaxImageMemory = 64 * MiB;
constexpr int kMaxNesting = 64;
constexpr size_t npos = std::wstring::npos;
constexpr wchar_t kObject = 0xFFFC, kZeroWidth = 0x200B;

using css::equalsNoCase;
using css::startsWithNoCase;
using css::trim;

std::wstring_view attr(const Node& node, std::string_view name) noexcept {
    const auto* value = node.attribute(name);
    return value ? std::wstring_view(*value) : std::wstring_view{};
}
bool has(const Node& node, std::string_view name) noexcept { return node.attribute(name) != nullptr; }
int countAttr(const Node& node, std::string_view name, int fallback) {
    size_t used{};
    const auto number = css::scanNumber(trim(attr(node, name)), used);
    return number ? static_cast<int>(std::clamp(*number, -1000000.f, 1000000.f)) : fallback;
}
bool hasClass(const Node& node, std::wstring_view name) {
    for (const auto token : css::splitSpace(attr(node, "class"), 64))
        if (token == name) return true;
    return false;
}
bool blockLevel(Display display) noexcept {
    switch (display) {
    case Display::none: case Display::contents: case Display::inlined: case Display::inlineBlock: case Display::inlineTable:
    case Display::inlineFlex: return false;
    default: return true;
    }
}
float pxOf(const Len& length) noexcept { return length.set ? length.px : 0.f; }
bool drawsBorder(const Style& style, int side) noexcept { return style.borderStyle[side] != LineStyle::none && style.borderWidth[side] > 0; }

[[nodiscard]] bool isCombining(wchar_t c) noexcept {
    if (c < 0x300 || (c >= 0x2000 && c < 0x20D0) || (c >= 0x2100 && c < 0xFE00) || c >= 0xFE30) return false;
    WORD type{};
    return GetStringTypeW(CT_CTYPE3, &c, 1, &type) && (type & (C3_NONSPACING | C3_DIACRITIC | C3_VOWELMARK)) != 0;
}
// Roughly how much longer DirectWrite needs for a UTF-16 unit than for a Latin letter (measured: emoji and other astral
// text ~40 times, Indic scripts ~12, combining marks far more). Bounding the sum per paragraph or code line keeps one
// hostile run from stalling the layout, which cannot be interrupted once the shaper is running.
[[nodiscard]] size_t shapingCost(wchar_t c) noexcept {
    if (c < 0x300) return 1;
    if (c >= 0xD800 && c < 0xE000) return 40;
    if (c >= 0x900 && c < 0xE00) return 12;
    return isCombining(c) ? 16 : 2;
}
// Marks beyond a few per base letter never change the picture, but one endless cluster makes shaping run away.
struct Clusters {
    size_t marks{};
    [[nodiscard]] bool keep(wchar_t c) noexcept {
        if (!isCombining(c)) { marks = 0; return true; }
        return ++marks <= kMaxMarks;
    }
    [[nodiscard]] static Clusters endingWith(std::wstring_view text) noexcept {
        Clusters clusters;
        for (size_t i = text.size(); i > 0 && clusters.marks < kMaxMarks && isCombining(text[i - 1]); --i) ++clusters.marks;
        return clusters;
    }
};

std::wstring collapsed(std::wstring_view text, size_t limit) {
    std::wstring out;
    bool space = false;
    for (const wchar_t c : text) {
        if (c == L' ' || c == L'\t' || c == L'\n' || c == L'\r' || c == L'\f') { space = !out.empty(); continue; }
        if (space) out.push_back(L' ');
        space = false;
        out.push_back(c);
        if (out.size() >= limit) { out.push_back(L'…'); break; }
    }
    return out;
}
std::wstring fileNameOf(std::wstring_view source) {
    if (startsWithNoCase(source, "data:")) return {};
    if (const auto end = source.find_first_of(L"?#"); end != npos) source = source.substr(0, end);
    if (const auto slash = source.find_last_of(L"/\\"); slash != npos) source = source.substr(slash + 1);
    return collapsed(source, 48);
}

std::wstring alphaMarker(int n, bool upper) {
    std::wstring out;
    for (; n > 0; n /= 26) {
        --n;
        out.insert(out.begin(), static_cast<wchar_t>((upper ? L'A' : L'a') + n % 26));
    }
    return out;
}
std::wstring romanMarker(int n, bool upper) {
    static constexpr std::pair<int, std::wstring_view> table[]{{1000, L"m"}, {900, L"cm"}, {500, L"d"}, {400, L"cd"}, {100, L"c"},
        {90, L"xc"}, {50, L"l"}, {40, L"xl"}, {10, L"x"}, {9, L"ix"}, {5, L"v"}, {4, L"iv"}, {1, L"i"}};
    std::wstring out;
    for (const auto& [value, text] : table)
        while (n >= value) { out += text; n -= value; }
    if (upper) for (auto& c : out) c = static_cast<wchar_t>(c - L'a' + L'A');
    return out;
}
std::wstring markerText(ListType type, int n) {
    std::wstring body;
    switch (type) {
    case ListType::decimal: body = std::to_wstring(n); break;
    case ListType::decimalZero: body = (n >= 0 && n < 10 ? L"0" : L"") + std::to_wstring(n); break;
    case ListType::lowerAlpha: if (n > 0) body = alphaMarker(n, false); break;
    case ListType::upperAlpha: if (n > 0) body = alphaMarker(n, true); break;
    case ListType::lowerRoman: if (n > 0 && n < 4000) body = romanMarker(n, false); break;
    case ListType::upperRoman: if (n > 0 && n < 4000) body = romanMarker(n, true); break;
    case ListType::lowerGreek:
        if (n > 0 && n <= 24) body = std::wstring(1, static_cast<wchar_t>(n <= 17 ? 0x3B1 + n - 1 : 0x3B1 + n));   // skips the final sigma
        break;
    default: return {};
    }
    if (body.empty()) body = std::to_wstring(n);
    return body + L'.';
}

// Unicode super/subscripts for the short values <sup>/<sub> usually hold; false when a character has none.
bool scripted(std::wstring_view text, bool super, std::wstring& out) {
    static constexpr std::wstring_view supers = L"⁰¹²³⁴⁵⁶⁷⁸⁹⁺⁻⁼⁽⁾ⁿⁱ", subs = L"₀₁₂₃₄₅₆₇₈₉₊₋₌₍₎";
    static constexpr std::wstring_view source = L"0123456789+-=()ni";
    out.clear();
    for (const wchar_t c : text) {
        const auto at = source.find(c);
        if (at == npos || (!super && at >= subs.size())) return false;
        out.push_back(super ? supers[at] : subs[at]);
    }
    return !out.empty();
}

void inheritInto(Style& style, const Style& parent) {
    style.color = parent.color;
    style.family = parent.family;
    style.fontSize = parent.fontSize;
    style.weight = parent.weight;
    style.italic = parent.italic;
    style.underline = parent.underline;
    style.strike = parent.strike;
    style.lineHeight = parent.lineHeight;
    style.lineHeightNumber = parent.lineHeightNumber;
    style.letterSpacing = parent.letterSpacing;
    style.align = parent.align;
    style.alignBlocks = parent.alignBlocks;
    style.transform = parent.transform;
    style.space = parent.space;
    style.breakAll = parent.breakAll;
    style.breakWord = parent.breakWord;
    style.listType = parent.listType;
    style.hidden = parent.hidden;
    style.rtl = parent.rtl;
    style.collapse = parent.collapse;
    style.spacingX = parent.spacingX;
    style.spacingY = parent.spacingY;
    style.vars = parent.vars;
}

// Decodes a base64 data: image into premultiplied BGRA, at most kMaxImagePixels large. Null when it is not usable.
ImagePtr decodeDataImage(std::wstring_view uri, size_t& memory, size_t& count) {
    if (!startsWithNoCase(uri, "data:") || count >= kMaxImageCount) return nullptr;
    const auto comma = uri.find(L',');
    if (comma == npos) return nullptr;
    const auto header = css::lower(uri.substr(5, comma - 5));
    if (header.find(L"svg") != npos || header.find(L"base64") == npos) return nullptr;
    const auto payload = uri.substr(comma + 1);
    if (payload.size() > kMaxImageBytes / 3 * 4 + 16) return nullptr;
    try {
        auto bytes = base64Decode(narrow(payload), kMaxImageBytes);
        if (!bytes || bytes->empty()) return nullptr;
        auto source = decodeImage(*bytes);
        if (!source) return nullptr;
        UINT width{}, height{};
        THROW_IF_FAILED((*source)->GetSize(&width, &height));
        wil::com_ptr<IWICBitmapSource> current = source->get();
        if (static_cast<uint64_t>(width) * height > kMaxImagePixels) {
            const double factor = std::sqrt(static_cast<double>(kMaxImagePixels) / (static_cast<double>(width) * height));
            width = std::max<UINT>(1, static_cast<UINT>(width * factor));
            height = std::max<UINT>(1, static_cast<UINT>(height * factor));
            wil::com_ptr<IWICBitmapScaler> scaler;
            THROW_IF_FAILED(imaging()->CreateBitmapScaler(scaler.put()));
            THROW_IF_FAILED(scaler->Initialize(current.get(), width, height, WICBitmapInterpolationModeFant));
            current = scaler;
        }
        const size_t size = static_cast<size_t>(width) * height * 4;
        if (memory + size > kMaxImageMemory) return nullptr;
        wil::com_ptr<IWICBitmapSource> converted;
        THROW_IF_FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, current.get(), converted.put()));
        auto image = std::make_shared<Image>();
        image->width = width;
        image->height = height;
        image->pixels.resize(size);
        THROW_IF_FAILED(converted->CopyPixels(nullptr, width * 4, static_cast<UINT>(size), image->pixels.data()));
        memory += size;
        ++count;
        return image;
    } catch (...) {
        return nullptr;
    }
}

struct Flow {
    bool started{};
    Paragraph paragraph;
    size_t tailSpace{npos};   // index of the collapsible space that ends the text so far
    bool lineStart{true};
    bool visible{};
    bool brokeLine{};
    uint32_t column{};
    size_t cost{};            // summed shapingCost() of the text so far
};
struct List {
    int next{1}, step{1};
};
struct Frame {
    Box& box;
    const Style& style;
    Flow flow{};
    List* list{};
    uint32_t serial{};   // bumped whenever the paragraph is flushed
};

class Builder {
public:
    Builder(const Node& document, ImageMap& images, const BuildParams& params)
        : document_(document), images_(images), params_(params),
          engine_(document, Environment{params.width / params.scale, params.viewportHeight / params.scale, params.dark, params.markdown}),
          views_(engine_.views()) {}

    Page run() {
        Page page;
        page.scale = params_.scale;
        page.dark = params_.dark;
        page.canvas = engine_.canvasBackground();
        page.authorStyled = engine_.authorStyled();
        page.authorCanvas = (page.canvas >> 24) != 0;
        if (!page.authorCanvas) page.canvas = params_.dark ? 0xFF0D1117 : 0xFFFFFFFF;
        else page.canvas |= 0xFF000000;
        const int32_t html = views_.size() > 1 ? views_[0].firstChild : -1;
        if (html >= 0) {
            const Style style = engine_.compute(html, engine_.initial());
            page.root = newBox(BoxKind::block, style);
            page.root->bfc = true;
            Frame frame{*page.root, style};
            buildChildren(frame, *views_[static_cast<size_t>(html)].node, html, style);
            flush(frame);
        } else {
            page.root = newBox(BoxKind::block, engine_.initial());
        }
        page.cut = cut_;
        return page;
    }

private:
    struct Depth {
        explicit Depth(int& value) : value_(value) { ++value_; }
        ~Depth() { --value_; }
        int& value_;
    };

    [[nodiscard]] float scale() const noexcept { return params_.scale; }
    [[nodiscard]] bool stop() {
        if (cut_) return true;
        if (params_.deadline.expired()) cut_ = true;
        return cut_;
    }
    [[nodiscard]] std::wstring tr(std::wstring_view english) const {
        return std::wstring(params_.language ? params_.language->text(english) : english);
    }
    BoxPtr newBox(BoxKind kind, const Style& style) {
        if (++boxes_ > kMaxBoxes) cut_ = true;
        auto box = std::make_unique<Box>();
        box->kind = kind;
        box->style = std::make_unique<Style>(style);
        box->hidden = style.hidden;
        return box;
    }
    [[nodiscard]] Style anonymous(const Style& parent) const {
        Style style = engine_.initial();
        inheritInto(style, parent);
        style.display = Display::block;
        return style;
    }
    [[nodiscard]] float lineHeightPx(const Style& style) const noexcept {
        if (style.lineHeight < 0) return -1.f;
        return std::max(1.f, style.lineHeightNumber ? style.lineHeight * style.fontSize : style.lineHeight) * scale();
    }

    // ------------------------------------------------------------------------------------------ paragraphs
    void begin(Frame& frame) {
        Flow& flow = frame.flow;
        if (flow.started) return;
        flow.started = true;
        const Style& style = frame.style;
        auto& ifc = flow.paragraph.ifc;
        ifc.family = style.family;
        ifc.size = style.fontSize * scale();
        ifc.weight = style.weight;
        ifc.italic = style.italic;
        ifc.align = style.align;
        ifc.rtl = style.rtl;
        ifc.wrap = style.space != WhiteSpace::nowrap && style.space != WhiteSpace::pre;
        ifc.lineHeight = lineHeightPx(style);
        if (style.indent.set && style.indent.px > 0) addSpacer(frame, style.indent.px * scale(), false, true, style);
    }
    static void extendRun(Flow& flow, const Style& style, uint32_t start, uint32_t length, float scale) {
        auto& runs = flow.paragraph.ifc.runs;
        const Argb color = style.hidden ? 0u : style.color;
        const float size = style.fontSize * scale, spacing = style.letterSpacing * scale;
        if (!runs.empty()) {
            auto& last = runs.back();
            if (last.start + last.length == start && last.family == style.family && last.size == size && last.weight == style.weight &&
                last.italic == style.italic && last.underline == style.underline && last.strike == style.strike &&
                last.spacing == spacing && last.color == color) {
                last.length += length;
                return;
            }
        }
        runs.push_back({start, length, style.family, size, style.weight, style.italic, style.underline, style.strike, spacing, color});
    }
    void addSpacer(Frame& frame, float width, bool keepBefore, bool keepAfter, const Style& style) {
        begin(frame);
        Flow& flow = frame.flow;
        auto& ifc = flow.paragraph.ifc;
        if (ifc.text.size() >= kMaxParagraphChars) { cut_ = true; return; }
        const auto position = static_cast<uint32_t>(ifc.text.size());
        ifc.text.push_back(kObject);
        extendRun(flow, style, position, 1, scale());
        text::Object object;
        object.position = position;
        object.width = width;
        object.keepBefore = keepBefore;
        object.keepAfter = keepAfter;
        ifc.objects.push_back(object);
        flow.paragraph.items.push_back({nullptr, width, VerticalAlign::baseline});
    }
    void addObject(Frame& frame, BoxPtr box, const Style& style) {
        begin(frame);
        Flow& flow = frame.flow;
        auto& ifc = flow.paragraph.ifc;
        if (ifc.text.size() >= kMaxParagraphChars) { cut_ = true; return; }
        const auto position = static_cast<uint32_t>(ifc.text.size());
        ifc.text.push_back(kObject);
        extendRun(flow, style, position, 1, scale());
        text::Object object;
        object.position = position;
        ifc.objects.push_back(object);
        flow.paragraph.items.push_back({std::move(box), 0.f, style.vertical});
        flow.lineStart = false;
        flow.tailSpace = npos;
        flow.visible = true;
        ++flow.column;
    }
    void newline(Frame& frame, const Style& style) {
        begin(frame);
        Flow& flow = frame.flow;
        auto& ifc = flow.paragraph.ifc;
        if (ifc.text.size() >= kMaxParagraphChars) { cut_ = true; return; }
        if (flow.tailSpace != npos) ifc.text[flow.tailSpace] = kZeroWidth;
        flow.tailSpace = npos;
        extendRun(flow, style, static_cast<uint32_t>(ifc.text.size()), 1, scale());
        ifc.text.push_back(L'\n');
        flow.lineStart = true;
        flow.column = 0;
        flow.visible = true;
        flow.brokeLine = true;
    }
    void appendText(Frame& frame, std::wstring_view input, const Style& style) {
        if (cut_ || input.empty() || style.fontSize < 0.5f) return;
        begin(frame);
        Flow& flow = frame.flow;
        auto& ifc = flow.paragraph.ifc;
        const bool preserve = style.space == WhiteSpace::pre || style.space == WhiteSpace::preWrap;
        const bool breaks = preserve || style.space == WhiteSpace::preLine;
        const bool glue = style.space == WhiteSpace::nowrap || style.space == WhiteSpace::pre;
        std::wstring transformed;
        if (style.transform != Transform::none) {
            transformed.assign(input);
            applyTransform(transformed, style.transform, ifc.text.empty() ? L' ' : ifc.text.back());
            input = transformed;
        }
        const auto start = static_cast<uint32_t>(ifc.text.size());
        const auto commit = [&] {
            const auto end = static_cast<uint32_t>(ifc.text.size());
            if (end > start) extendRun(flow, style, start, end - start, scale());
        };
        Clusters clusters = Clusters::endingWith(ifc.text);
        for (size_t i = 0; i < input.size(); ++i) {
            if (ifc.text.size() >= kMaxParagraphChars || flow.cost >= kMaxParagraphCost) { cut_ = true; break; }
            wchar_t c = input[i];
            if (c == L'\r') {
                if (i + 1 < input.size() && input[i + 1] == L'\n') continue;
                c = L'\n';
            }
            if (c == L'\n' && breaks) {
                commit();
                newline(frame, style);
                // newline() may have reset the run bookkeeping; the text added so far is already committed.
                return appendRest(frame, input.substr(i + 1), style);
            }
            if (c == L' ' || c == L'\t' || c == L'\n' || c == L'\f') {
                clusters.marks = 0;
                if (preserve) {
                    const uint32_t width = c == L'\t' ? 4 - flow.column % 4 : 1;
                    for (uint32_t k = 0; k < width; ++k) ifc.text.push_back(glue ? L'\u00A0' : L' ');
                    flow.column += width;
                    flow.lineStart = false;
                    flow.tailSpace = npos;
                    flow.visible = true;
                } else if (!flow.lineStart && flow.tailSpace == npos) {
                    flow.tailSpace = ifc.text.size();
                    ifc.text.push_back(glue ? L'\u00A0' : L' ');
                    if (glue) flow.tailSpace = npos;
                }
                continue;
            }
            if (c < 0x20 || c == 0x7F || (c >= 0x80 && c < 0xA0)) continue;
            if (c == kObject) c = 0xFFFD;
            if (!clusters.keep(c)) continue;
            flow.cost += shapingCost(c);
            ifc.text.push_back(c);
            flow.lineStart = false;
            flow.tailSpace = npos;
            flow.visible = true;
            ++flow.column;
        }
        commit();
    }
    void appendRest(Frame& frame, std::wstring_view rest, const Style& style) {
        if (!rest.empty()) appendText(frame, rest, style);
    }
    static void applyTransform(std::wstring& text, Transform transform, wchar_t previous) {
        if (transform == Transform::upper) {
            CharUpperBuffW(text.data(), static_cast<DWORD>(text.size()));
        } else if (transform == Transform::lower) {
            CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
        } else if (transform == Transform::capitalize) {
            bool wordStart = !IsCharAlphaNumericW(previous);
            for (auto& c : text) {
                if (wordStart && IsCharAlphaW(c)) CharUpperBuffW(&c, 1);
                wordStart = !IsCharAlphaNumericW(c);
            }
        }
    }
    // Closes the open paragraph: trailing space and one trailing line break vanish, empty paragraphs are dropped.
    void flush(Frame& frame) {
        Flow& flow = frame.flow;
        if (!flow.started) return;
        auto& ifc = flow.paragraph.ifc;
        if (flow.tailSpace != npos && flow.tailSpace < ifc.text.size()) ifc.text[flow.tailSpace] = kZeroWidth;
        if (!ifc.text.empty() && ifc.text.back() == L'\n') ifc.text.pop_back();
        if (ifc.text.empty() && flow.brokeLine) {
            ifc.text.push_back(kZeroWidth);
            extendRun(flow, frame.style, 0, 1, scale());
        }
        if (flow.visible && !ifc.text.empty()) {
            if (++boxes_ <= kMaxBoxes) {
                auto box = std::make_unique<Box>();
                box->kind = BoxKind::paragraph;
                box->paragraph = std::make_unique<Paragraph>(std::move(flow.paragraph));
                frame.box.children.push_back(std::move(box));
            } else {
                cut_ = true;
            }
        }
        flow = Flow{};
        ++frame.serial;
    }

    // ------------------------------------------------------------------------------------------ elements
    void buildChildren(Frame& frame, const Node& node, int32_t view, const Style& style) {
        int32_t cursor = views_[static_cast<size_t>(view)].firstChild;
        for (const auto& child : node.children) {
            if (!child) continue;
            if (child->isText()) {
                appendText(frame, child->text, style);
            } else if (cursor >= 0 && views_[static_cast<size_t>(cursor)].node == child.get()) {
                const int32_t index = cursor;
                cursor = views_[static_cast<size_t>(cursor)].next;
                element(frame, *child, index, style);
            }
            if (cut_) return;
        }
    }
    void flattenText(Frame& frame, const Node& root, const Style& style) {
        std::vector<const Node*> stack{&root};
        while (!stack.empty() && !cut_) {
            const Node* node = stack.back();
            stack.pop_back();
            if (node->isText()) {
                appendText(frame, node->text, style);
                continue;
            }
            const auto& tag = node->tag;
            if (tag == "script" || tag == "style" || tag == "template" || tag == "head" || tag == "title" || tag == "noscript") continue;
            for (auto it = node->children.rbegin(); it != node->children.rend(); ++it)
                if (*it) stack.push_back(it->get());
        }
    }
    void element(Frame& frame, const Node& node, int32_t view, const Style& parent) {
        if (&node == skip_ || stop()) return;
        if (nesting_ >= kMaxNesting) { flattenText(frame, node, parent); return; }
        const Depth depth(nesting_);
        const Style style = engine_.compute(view, parent);
        if (style.display == Display::none) return;
        const std::string& tag = node.tag;
        if (tag == "br") { newline(frame, style); return; }
        if (tag == "wbr") {
            begin(frame);
            appendText(frame, L"\u200B", style);
            return;
        }
        BoxPtr special;
        if (makeSpecial(node, view, style, special)) {
            place(frame, std::move(special), style);
            return;
        }
        switch (style.display) {
        case Display::contents: buildChildren(frame, node, view, style); break;
        case Display::inlined: inlineElement(frame, node, view, style); break;
        case Display::inlineBlock: case Display::inlineTable: case Display::inlineFlex:
            place(frame, buildBox(node, view, style, frame.list), style);
            break;
        default:
            flush(frame);
            if (auto box = buildBox(node, view, style, frame.list)) frame.box.children.push_back(std::move(box));
            break;
        }
    }
    void place(Frame& frame, BoxPtr box, const Style& style) {
        if (!box) return;
        if (blockLevel(style.display)) {
            flush(frame);
            frame.box.children.push_back(std::move(box));
        } else {
            addObject(frame, std::move(box), style);
        }
    }
    void inlineElement(Frame& frame, const Node& node, int32_t view, const Style& style) {
        const std::string& tag = node.tag;
        if (tag == "sup" || tag == "sub") {
            std::wstring mapped;
            bool plain = true;
            std::wstring joined;
            for (const auto& child : node.children)
                if (child && child->isText()) joined += child->text; else plain = false;
            if (plain && scripted(trim(joined), tag == "sup", mapped)) {
                Style scripted = style;
                scripted.fontSize = style.fontSize / 0.78f;   // undo the UA's smaller size: the glyphs are already small
                scripted.vertical = VerticalAlign::baseline;
                appendText(frame, mapped, scripted);
                return;
            }
        }
        const float s = scale();
        const bool background = (style.background >> 24) != 0 && !style.hidden;
        float border = 0;
        Argb borderColor = 0;
        for (int i = 0; i < 4; ++i)
            if (drawsBorder(style, i)) {
                border = std::max(border, style.borderWidth[i] * s);
                if (!borderColor) borderColor = style.borderColor[i];
            }
        const bool decorated = (background || border > 0) && !style.hidden;
        const float padLeft = pxOf(style.padding[3]) * s, padRight = pxOf(style.padding[1]) * s;
        const float startEdge = std::max(0.f, padLeft) + (drawsBorder(style, 3) ? style.borderWidth[3] * s : 0.f);
        const float endEdge = std::max(0.f, padRight) + (drawsBorder(style, 1) ? style.borderWidth[1] * s : 0.f);
        const float marginLeft = std::max(0.f, pxOf(style.margin[3]) * s), marginRight = std::max(0.f, pxOf(style.margin[1]) * s);
        if (marginLeft > 0) addSpacer(frame, marginLeft, false, true, style);
        const uint32_t serial = frame.serial;
        begin(frame);
        const auto start = static_cast<uint32_t>(frame.flow.paragraph.ifc.text.size());
        if (startEdge > 0) addSpacer(frame, startEdge, false, true, style);
        if (tag == "q") appendText(frame, L"\u201C", style);
        buildChildren(frame, node, view, style);
        if (tag == "q") appendText(frame, L"\u201D", style);
        if (serial != frame.serial) return;   // a block inside the element closed the paragraph
        if (endEdge > 0) addSpacer(frame, endEdge, true, false, style);
        auto& ifc = frame.flow.paragraph.ifc;
        const auto end = static_cast<uint32_t>(ifc.text.size());
        if (decorated && end > start) {
            text::Decoration decoration;
            decoration.start = start;
            decoration.length = end - start;
            decoration.background = background ? style.background : 0;
            decoration.border = border > 0 ? borderColor : 0;
            decoration.borderWidth = border;
            decoration.radius = style.radiusPct ? 1000.f : style.radius * s;
            decoration.top = std::max(0.f, pxOf(style.padding[0]) * s) + (drawsBorder(style, 0) ? style.borderWidth[0] * s : 0.f);
            decoration.bottom = std::max(0.f, pxOf(style.padding[2]) * s) + (drawsBorder(style, 2) ? style.borderWidth[2] * s : 0.f);
            ifc.decorations.push_back(decoration);
        }
        if (tag == "a" && end > start && !style.hidden) {
            if (const std::wstring* href = node.attribute("href")) {
                std::wstring target(trim(*href));
                if (isOpenableLink(target)) ifc.links.push_back({start, end - start, std::move(target)});
            }
        }
        if (marginRight > 0) addSpacer(frame, marginRight, true, false, style);
    }

    // ------------------------------------------------------------------------------------------ blocks
    BoxPtr buildBox(const Node& node, int32_t view, const Style& style, List* list) {
        switch (style.display) {
        case Display::table: case Display::inlineTable: return buildTable(node, view, style);
        case Display::flex: case Display::inlineFlex: return buildItems(node, view, style, BoxKind::flex);
        case Display::grid: return buildItems(node, view, style, BoxKind::grid);
        default: return buildBlock(node, view, style, list);
        }
    }
    [[nodiscard]] static bool establishesContext(const Style& style) noexcept {
        return style.clip || style.floating != Float::none || style.display == Display::inlineBlock || style.display == Display::cell ||
               style.display == Display::inlineTable || style.display == Display::inlineFlex || style.display == Display::flex ||
               style.display == Display::grid || style.display == Display::table;
    }
    const Node* findTaskBox(const Node& item) const {
        const Node* container = &item;
        for (int level = 0; level < 2; ++level) {
            const Node* next = nullptr;
            for (const auto& child : container->children) {
                if (!child) continue;
                if (child->isText()) {
                    if (child->text.find_first_not_of(L" \t\r\n\f") != npos) return nullptr;
                    continue;
                }
                if (child->tag == "input" && equalsNoCase(attr(*child, "type"), "checkbox")) return child.get();
                if (child->tag == "p" && level == 0) next = child.get();
                break;
            }
            if (!next) return nullptr;
            container = next;
        }
        return nullptr;
    }
    BoxPtr buildBlock(const Node& node, int32_t view, const Style& style, List* list) {
        const std::string& tag = node.tag;
        if (tag == "pre")
            if (auto code = buildCode(node, view, style)) return code;
        auto box = newBox(BoxKind::block, style);
        box->bfc = establishesContext(style);
        List own;
        List* inner = list;
        if (tag == "ol" || tag == "ul" || tag == "menu" || tag == "dir") {
            if (tag == "ol") {
                const int items = static_cast<int>(std::count_if(node.children.begin(), node.children.end(),
                    [](const NodePtr& c) { return c && !c->isText() && c->tag == "li"; }));
                const bool reversed = has(node, "reversed");
                own.step = reversed ? -1 : 1;
                own.next = countAttr(node, "start", reversed ? items : 1);
            }
            inner = &own;
        }
        const Node* previousSkip = skip_;
        if (style.display == Display::listItem) {
            auto marker = std::make_unique<Marker>();
            if (tag == "summary") {
                marker->type = ListType::disclosure;
            } else {
                List fallback;
                List& counter = list ? *list : fallback;
                const int value = countAttr(node, "value", counter.next);
                counter.next = value + counter.step;
                marker->type = style.listType;
                marker->text = markerText(style.listType, value);
                if (const Node* task = findTaskBox(node)) {
                    marker->task = true;
                    marker->checked = has(*task, "checked");
                    marker->type = ListType::none;
                    skip_ = task;
                }
            }
            box->marker = std::move(marker);
        }
        Frame frame{*box, style, {}, inner};
        buildChildren(frame, node, view, style);
        flush(frame);
        skip_ = previousSkip;
        return box;
    }

    // Children of a flex or grid container are its items; loose text becomes anonymous items.
    BoxPtr buildItems(const Node& node, int32_t view, const Style& style, BoxKind kind) {
        auto box = newBox(kind, style);
        box->bfc = true;
        int32_t cursor = views_[static_cast<size_t>(view)].firstChild;
        for (const auto& child : node.children) {
            if (!child || stop()) continue;
            if (child->isText()) {
                if (child->text.find_first_not_of(L" \t\r\n\f") == npos) continue;
                const Style anon = anonymous(style);
                auto item = newBox(BoxKind::block, anon);
                item->bfc = true;
                Frame frame{*item, anon};
                appendText(frame, child->text, anon);
                flush(frame);
                if (!item->children.empty()) box->children.push_back(std::move(item));
                continue;
            }
            if (cursor < 0 || views_[static_cast<size_t>(cursor)].node != child.get()) continue;
            const int32_t index = cursor;
            cursor = views_[static_cast<size_t>(cursor)].next;
            if (child.get() == skip_ || nesting_ >= kMaxNesting) continue;
            const Depth depth(nesting_);
            Style itemStyle = engine_.compute(index, style);
            if (itemStyle.display == Display::none) continue;
            if (!blockLevel(itemStyle.display) && itemStyle.display != Display::contents) itemStyle.display = Display::block;
            BoxPtr item;
            if (BoxPtr special; makeSpecial(*child, index, itemStyle, special)) {
                item = std::move(special);
            } else if (itemStyle.display == Display::contents) {
                auto wrapper = newBox(BoxKind::block, anonymous(itemStyle));
                Frame frame{*wrapper, *wrapper->style};
                buildChildren(frame, *child, index, itemStyle);
                flush(frame);
                item = std::move(wrapper);
            } else {
                item = buildBox(*child, index, itemStyle, nullptr);
            }
            if (!item) continue;
            item->bfc = true;
            if (item->kind == BoxKind::replaced) {
                // A replaced item sits in an anonymous block so the layout treats every item alike.
                auto wrapper = newBox(BoxKind::block, anonymous(itemStyle));
                wrapper->bfc = true;
                wrapper->children.push_back(std::move(item));
                item = std::move(wrapper);
            }
            box->children.push_back(std::move(item));
        }
        return box;
    }

    // ------------------------------------------------------------------------------------------ tables
    BoxPtr buildTable(const Node& node, int32_t view, const Style& style) {
        auto table = newBox(BoxKind::table, style);
        table->bfc = true;
        std::vector<uint32_t> carry;   // rows still occupied by a rowspan, per column
        uint32_t rows = 0, cols = 0;
        size_t cells = 0;
        std::vector<Box*> placed;

        const auto buildRow = [&](const Node& rowNode, int32_t rowView, const Style& rowStyle, Argb groupBackground) {
            if (cells >= kMaxTableCells) { cut_ = true; return; }
            const size_t firstPlaced = placed.size();
            uint32_t col = 0;
            int32_t cursor = views_[static_cast<size_t>(rowView)].firstChild;
            for (const auto& child : rowNode.children) {
                if (!child || child->isText()) continue;
                if (cursor < 0 || views_[static_cast<size_t>(cursor)].node != child.get()) continue;
                const int32_t index = cursor;
                cursor = views_[static_cast<size_t>(cursor)].next;
                if (stop() || cells >= kMaxTableCells || nesting_ >= kMaxNesting) break;
                const Depth depth(nesting_);
                Style cellStyle = engine_.compute(index, rowStyle);
                if (cellStyle.display == Display::none) continue;
                cellStyle.display = Display::cell;
                if ((cellStyle.background >> 24) == 0) cellStyle.background = (rowStyle.background >> 24) != 0 ? rowStyle.background : groupBackground;
                if (rowStyle.height.fixed() && !cellStyle.minHeight.set) cellStyle.minHeight = rowStyle.height;
                auto cell = buildBlock(*child, index, cellStyle, nullptr);
                cell->bfc = true;
                cell->style->display = Display::cell;
                while (col < carry.size() && carry[col] > 0) ++col;
                const auto colSpan = static_cast<uint32_t>(std::clamp(countAttr(*child, "colspan", 1), 1, 256));
                const auto rowSpan = static_cast<uint32_t>(std::clamp(countAttr(*child, "rowspan", 1), 1, 256));
                if (col >= 512) break;
                const uint32_t span = std::min<uint32_t>(colSpan, 512 - col);
                cell->cell = {rows, col, rowSpan, span};
                if (carry.size() < col + span) carry.resize(col + span, 0);
                for (uint32_t c = col; c < col + span; ++c) carry[c] = rowSpan;
                cols = std::max(cols, col + span);
                col += span;
                ++cells;
                placed.push_back(cell.get());
                table->children.push_back(std::move(cell));
            }
            if (style.collapse && placed.size() > firstPlaced) {
                for (size_t i = firstPlaced; i < placed.size(); ++i) {
                    adoptEdge(*placed[i]->style, 0, rowStyle);
                    adoptEdge(*placed[i]->style, 2, rowStyle);
                }
                adoptEdge(*placed[firstPlaced]->style, 3, rowStyle);
                adoptEdge(*placed.back()->style, 1, rowStyle);
            }
            for (auto& c : carry) if (c > 0) --c;
            ++rows;
        };

        int32_t cursor = views_[static_cast<size_t>(view)].firstChild;
        for (const auto& child : node.children) {
            if (!child || child->isText()) continue;
            if (cursor < 0 || views_[static_cast<size_t>(cursor)].node != child.get()) continue;
            const int32_t index = cursor;
            cursor = views_[static_cast<size_t>(cursor)].next;
            if (stop() || nesting_ >= kMaxNesting) break;
            const Depth depth(nesting_);
            const Style childStyle = engine_.compute(index, style);
            switch (childStyle.display) {
            case Display::none: break;
            case Display::caption: {
                auto caption = buildBlock(*child, index, childStyle, nullptr);
                caption->caption = true;
                caption->bfc = true;
                table->children.push_back(std::move(caption));
                break;
            }
            case Display::rowGroup: {
                int32_t inner = views_[static_cast<size_t>(index)].firstChild;
                const size_t firstPlaced = placed.size();
                const uint32_t firstRow = rows;
                for (const auto& row : child->children) {
                    if (!row || row->isText()) continue;
                    if (inner < 0 || views_[static_cast<size_t>(inner)].node != row.get()) continue;
                    const int32_t rowIndex = inner;
                    inner = views_[static_cast<size_t>(inner)].next;
                    const Style rowStyle = engine_.compute(rowIndex, childStyle);
                    if (rowStyle.display == Display::row) buildRow(*row, rowIndex, rowStyle, childStyle.background);
                }
                if (style.collapse && rows > firstRow) {
                    for (size_t i = firstPlaced; i < placed.size(); ++i) {
                        if (placed[i]->cell.row == firstRow) adoptEdge(*placed[i]->style, 0, childStyle);
                        if (placed[i]->cell.row + placed[i]->cell.rowSpan >= rows) adoptEdge(*placed[i]->style, 2, childStyle);
                    }
                }
                break;
            }
            case Display::row: buildRow(*child, index, childStyle, 0); break;
            default: break;
            }
        }
        table->cell = {rows, cols, 1, 1};   // the grid size
        if (style.collapse) collapseBorders(*table, placed, rows, cols);
        return table;
    }
    // A row or row group draws no box of its own: with collapsed borders its edge borders join the cells along that edge.
    static void adoptEdge(Style& target, int side, const Style& source) noexcept {
        if (!drawsBorder(source, side) || source.borderWidth[side] <= target.borderWidth[side]) return;
        target.borderWidth[side] = source.borderWidth[side];
        target.borderStyle[side] = source.borderStyle[side];
        target.borderColor[side] = source.borderColor[side];
    }

    // border-collapse: adjacent cells share one border, the wider wins; the table's own border joins the edge cells.
    static void collapseBorders(Box& table, const std::vector<Box*>& cells, uint32_t rows, uint32_t cols) {
        if (cells.empty() || rows == 0 || cols == 0) return;
        std::vector<Box*> grid(static_cast<size_t>(rows) * cols, nullptr);
        for (Box* cell : cells)
            for (uint32_t r = cell->cell.row; r < std::min(rows, cell->cell.row + cell->cell.rowSpan); ++r)
                for (uint32_t c = cell->cell.col; c < std::min(cols, cell->cell.col + cell->cell.colSpan); ++c)
                    grid[static_cast<size_t>(r) * cols + c] = cell;
        const auto join = [](Style& first, int firstSide, Style& second, int secondSide) {
            // The wider border of a shared edge wins; the other side gives its border up.
            if (second.borderWidth[secondSide] <= first.borderWidth[firstSide]) second.borderWidth[secondSide] = 0;
            else first.borderWidth[firstSide] = 0;
        };
        for (Box* cell : cells) {
            Style& style = *cell->style;
            if (cell->cell.col > 0) {
                Box* left = grid[static_cast<size_t>(cell->cell.row) * cols + cell->cell.col - 1];
                if (left && left != cell) join(*left->style, 1, style, 3);
            }
            if (cell->cell.row > 0) {
                Box* above = grid[static_cast<size_t>(cell->cell.row - 1) * cols + cell->cell.col];
                if (above && above != cell) join(*above->style, 2, style, 0);
            }
        }
        Style& tableStyle = *table.style;
        for (Box* cell : cells) {
            Style& style = *cell->style;
            const bool edge[4]{cell->cell.row == 0, cell->cell.col + cell->cell.colSpan >= cols, cell->cell.row + cell->cell.rowSpan >= rows,
                               cell->cell.col == 0};
            for (int side = 0; side < 4; ++side) {
                if (!edge[side] || tableStyle.borderWidth[side] <= style.borderWidth[side]) continue;
                style.borderWidth[side] = tableStyle.borderWidth[side];
                style.borderStyle[side] = tableStyle.borderStyle[side];
                style.borderColor[side] = tableStyle.borderColor[side];
            }
        }
        for (int side = 0; side < 4; ++side) tableStyle.borderWidth[side] = 0;
    }

    // ------------------------------------------------------------------------------------------ code blocks
    BoxPtr buildCode(const Node& pre, int32_t view, const Style& style) {
        if (style.space != WhiteSpace::pre) return nullptr;
        const Node* codeNode = nullptr;
        int32_t codeView = -1;
        std::wstring raw;
        int32_t cursor = views_[static_cast<size_t>(view)].firstChild;
        bool firstText = true;
        for (const auto& child : pre.children) {
            if (!child) continue;
            if (child->isText()) {
                std::wstring_view text = child->text;
                if (firstText && !text.empty() && text.front() == L'\n') text.remove_prefix(1);
                firstText = false;
                raw.append(text);
                continue;
            }
            firstText = false;
            if (cursor < 0 || views_[static_cast<size_t>(cursor)].node != child.get()) return nullptr;
            const int32_t index = cursor;
            cursor = views_[static_cast<size_t>(cursor)].next;
            if (child->tag != "code" || codeNode) return nullptr;
            for (const auto& inner : child->children)
                if (inner && !inner->isText()) return nullptr;
            codeNode = child.get();
            codeView = index;
            for (const auto& inner : child->children)
                if (inner) raw.append(inner->text);
        }
        const Style codeStyle = codeNode ? engine_.compute(codeView, style) : style;
        if (codeStyle.display == Display::none) return nullptr;

        auto box = newBox(BoxKind::code, style);
        box->bfc = true;
        auto info = std::make_unique<CodeInfo>();
        if (!raw.empty() && raw.back() == L'\n') raw.pop_back();
        if (!raw.empty() && raw.back() == L'\r') raw.pop_back();
        info->starts.push_back(0);
        size_t column = 0, lineLength = 0, lineCost = 0;
        Clusters clusters;
        for (const wchar_t c : raw) {
            if (c == L'\r') continue;
            if (c == L'\n') {
                if (info->starts.size() >= kMaxCodeLines) { cut_ = true; break; }
                info->text.push_back(L'\n');
                info->starts.push_back(static_cast<uint32_t>(info->text.size()));
                column = 0;
                lineLength = 0;
                lineCost = 0;
                clusters.marks = 0;
                continue;
            }
            if (lineLength >= kMaxCodeLine || lineCost >= kMaxCodeLineCost) continue;
            if (c == L'\t') {
                const size_t width = 4 - column % 4;
                info->text.append(width, L' ');
                column += width;
                lineLength += width;
                clusters.marks = 0;
            } else if (c >= 0x20 && c != 0x7F && clusters.keep(c)) {
                lineCost += shapingCost(c);
                info->text.push_back(c);
                ++column;
                ++lineLength;
            }
        }
        info->family = codeStyle.family;
        info->size = codeStyle.fontSize * scale();
        info->weight = codeStyle.weight;
        info->italic = codeStyle.italic;
        info->color = codeStyle.hidden ? 0u : codeStyle.color;
        const auto natural = text::fontMetrics(info->family, info->size, info->weight, info->italic).height();
        info->lineHeight = std::max(1.f, std::round(codeStyle.lineHeight < 0 ? natural
            : (codeStyle.lineHeightNumber ? codeStyle.lineHeight * codeStyle.fontSize : codeStyle.lineHeight) * scale()));
        text::Ifc probe;
        probe.text = std::wstring(16, L'0');
        probe.family = info->family;
        probe.size = info->size;
        probe.weight = info->weight;
        probe.italic = info->italic;
        probe.wrap = false;
        info->charWidth = std::max(1.f, text::intrinsic(probe).maxWidth / 16.f);
        info->extension = languageOf(codeNode ? *codeNode : pre);
        if (info->extension.empty() && codeNode) info->extension = languageOf(pre);
        info->diff = info->extension == ".diff" || info->extension == ".patch";
        box->code = std::move(info);
        return box;
    }
    static std::string languageOf(const Node& node) {
        for (const auto token : css::splitSpace(attr(node, "class"), 32)) {
            std::wstring_view name;
            for (const std::wstring_view prefix : {std::wstring_view(L"language-"), std::wstring_view(L"lang-"), std::wstring_view(L"highlight-source-")})
                if (token.starts_with(prefix)) { name = token.substr(prefix.size()); break; }
            if (name.empty()) continue;
            const auto lowered = css::lowerAscii(name);
            auto extension = structured::flow::extensionForLanguage(lowered);
            if (extension.empty() && syntax::highlighted("." + lowered)) extension = "." + lowered;
            if (!extension.empty()) return extension;
        }
        return {};
    }

    // ------------------------------------------------------------------------------------------ replaced elements
    ImagePtr loadImage(const Node& node, std::wstring_view source) {
        if (const auto it = images_.find(&node); it != images_.end()) return it->second;
        auto image = decodeDataImage(source, imageMemory_, imageCount_);
        images_.emplace(&node, image);
        return image;
    }
    BoxPtr replaced(const Style& style, ReplacedInfo info) {
        auto box = newBox(BoxKind::replaced, style);
        box->replaced = std::make_unique<ReplacedInfo>(std::move(info));
        return box;
    }
    std::wstring labelOf(const Node& node, std::wstring_view fallbackKey) const {
        for (const char* name : {"alt", "title", "aria-label"})
            if (auto label = collapsed(attr(node, name), 80); !label.empty()) return label;
        if (auto file = fileNameOf(attr(node, "src")); !file.empty()) return file;
        return tr(fallbackKey);
    }
    // A chip for a form control: a bordered inline-block holding `text`.
    BoxPtr makeChip(const Node& node, const Style& style, std::wstring text, bool muted, float width, float height, bool button) {
        Style chip = style;
        chip.display = Display::inlineBlock;
        const bool styled = std::any_of(std::begin(chip.borderWidth), std::end(chip.borderWidth), [](float w) { return w > 0; });
        const Argb tint = style.color & 0x00FFFFFF;
        if (!styled) {
            for (int i = 0; i < 4; ++i) {
                chip.borderWidth[i] = 1;
                chip.borderStyle[i] = LineStyle::solid;
                chip.borderColor[i] = tint | 0x66000000u;
            }
            chip.radius = 4;
            for (int i = 0; i < 4; ++i) chip.padding[i] = Len{(i % 2) ? 7.f : 2.f, 0, true};
            if (button && (chip.background >> 24) == 0) chip.background = tint | 0x14000000u;
        }
        if (!chip.width.set && width > 0) chip.width = Len{width, 0, true};
        if (!chip.height.set && height > 0) chip.height = Len{height, 0, true};
        chip.clip = true;
        chip.space = height > 0 ? WhiteSpace::preWrap : WhiteSpace::nowrap;
        chip.transform = Transform::none;
        if (button) chip.align = TextAlign::center;
        auto box = newBox(BoxKind::block, chip);
        box->bfc = true;
        Frame frame{*box, chip};
        Style line = chip;
        if (muted) line.color = tint | 0x99000000u;
        appendText(frame, text, line);
        flush(frame);
        (void)node;
        return box;
    }
    [[nodiscard]] static std::wstring textOf(const Node& node) {
        std::wstring out;
        std::vector<const Node*> stack{&node};
        while (!stack.empty() && out.size() < 4000) {
            const Node* current = stack.back();
            stack.pop_back();
            if (current->isText()) { out += current->text; continue; }
            for (auto it = current->children.rbegin(); it != current->children.rend(); ++it)
                if (*it) stack.push_back(it->get());
        }
        return out;
    }
    // Images, frames, media and form controls; true when `node` is one of them (`out` stays null when it draws nothing).
    bool makeSpecial(const Node& node, int32_t view, const Style& style, BoxPtr& out) {
        (void)view;
        const std::string& tag = node.tag;
        ReplacedInfo info;
        if (tag == "img") {
            const auto source = trim(attr(node, "src"));
            ImagePtr image = source.empty() ? nullptr : loadImage(node, source);
            if (image) {
                info.kind = ReplacedInfo::Kind::image;
                info.image = image;
                info.naturalWidth = static_cast<float>(image->width);
                info.naturalHeight = static_cast<float>(image->height);
            } else {
                info.label = labelOf(node, L"image");
                info.glyph = Glyph::picture;
            }
            out = replaced(style, std::move(info));
            return true;
        }
        if (tag == "svg" || tag == "canvas" || tag == "video" || tag == "audio" || tag == "iframe" || tag == "object" || tag == "embed" ||
            tag == "math") {
            info.label = labelOf(node, tag == "svg" ? L"graphic" : tag == "video" ? L"video" : tag == "audio" ? L"audio"
                : tag == "iframe" ? L"frame" : tag == "canvas" ? L"canvas" : L"embedded content");
            info.glyph = tag == "svg" || tag == "math" ? Glyph::graphic : tag == "video" ? Glyph::video : tag == "audio" ? Glyph::audio
                : tag == "iframe" ? Glyph::frame : tag == "canvas" ? Glyph::canvas : Glyph::object;
            if (tag == "svg") {
                const auto numbers = css::splitSpace(attr(node, "viewbox"), 8);
                size_t used{};
                if (numbers.size() == 4) {
                    const auto w = css::scanNumber(numbers[2], used), h = css::scanNumber(numbers[3], used);
                    if (w && h && *w > 0 && *h > 0) { info.naturalWidth = std::min(*w, 4000.f); info.naturalHeight = std::min(*h, 4000.f); }
                }
            } else if (tag == "audio") {
                info.naturalWidth = 300;
                info.naturalHeight = 32;
            } else {
                info.naturalWidth = 300;
                info.naturalHeight = 150;
            }
            if (tag == "svg" && info.naturalWidth == 0) { info.naturalWidth = 150; info.naturalHeight = 75; }
            out = replaced(style, std::move(info));
            return true;
        }
        if (tag == "input") {
            const auto type = css::lowerAscii(trim(attr(node, "type")));
            if (type == "hidden") return true;
            if (type == "checkbox" || type == "radio") {
                info.kind = type == "radio" ? ReplacedInfo::Kind::radio : ReplacedInfo::Kind::checkbox;
                info.checked = has(node, "checked");
                info.naturalWidth = info.naturalHeight = 13;
                out = replaced(style, std::move(info));
                return true;
            }
            const std::wstring value(attr(node, "value"));
            if (type == "submit" || type == "button" || type == "reset" || type == "image" || type == "file") {
                std::wstring label = !value.empty() ? value : type == "submit" ? tr(L"Submit") : type == "reset" ? tr(L"Reset") : type == "file" ? tr(L"Choose file") : L"";
                out = makeChip(node, style, std::move(label), false, 0, 0, true);
                return true;
            }
            const bool secret = type == "password";
            std::wstring label = secret ? std::wstring(value.size(), L'\u2022') : value;
            const bool placeholder = label.empty();
            if (placeholder) label = std::wstring(attr(node, "placeholder"));
            const int size = std::clamp(countAttr(node, "size", 20), 1, 200);
            out = makeChip(node, style, std::move(label), placeholder, static_cast<float>(size) * 7.f + 14.f, 0, false);
            return true;
        }
        if (tag == "textarea") {
            const int rows = std::clamp(countAttr(node, "rows", 2), 1, 40), cols = std::clamp(countAttr(node, "cols", 20), 1, 200);
            out = makeChip(node, style, textOf(node), false, static_cast<float>(cols) * 7.f + 14.f,
                           static_cast<float>(rows) * style.fontSize * 1.4f + 6.f, false);
            return true;
        }
        if (tag == "select") {
            std::wstring label;
            std::vector<const Node*> stack{&node};
            while (!stack.empty()) {
                const Node* current = stack.back();
                stack.pop_back();
                for (auto it = current->children.rbegin(); it != current->children.rend(); ++it) {
                    if (!*it || (*it)->isText()) continue;
                    if ((*it)->tag == "optgroup") { stack.push_back(it->get()); continue; }
                    if ((*it)->tag != "option") continue;
                    if (label.empty() || has(**it, "selected")) label = textOf(**it);
                }
            }
            out = makeChip(node, style, collapsed(label, 60) + L"  \u25BE", false, 0, 0, false);
            return true;
        }
        return false;
    }

    const Node& document_;
    ImageMap& images_;
    BuildParams params_;
    StyleEngine engine_;
    const std::vector<css::ElementView>& views_;
    const Node* skip_{};
    size_t boxes_{}, imageMemory_{}, imageCount_{};
    int nesting_{};
    bool cut_{};
};
}  // namespace

Page buildPage(const Node& document, ImageMap& images, const BuildParams& params) {
    Builder builder(document, images, params);
    return builder.run();
}
}
