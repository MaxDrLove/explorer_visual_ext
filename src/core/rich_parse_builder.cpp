#include "rich_parse.h"

// HTML tree construction: a deliberately smaller cousin of the WHATWG algorithm. It applies the repairs that change how
// real-world markup nests (implied end tags, table structure, foster parenting, void and raw-text elements, the head
// and foreign content boundaries) and leaves out the parts that only matter for scripts and the quirks mode (the
// adoption agency and the reconstruction of formatting elements).
namespace eve::rich::detail {
namespace {
constexpr uint32_t fVoid = 1u << 0;
constexpr uint32_t fSpecial = 1u << 1;      // the "special" category: end tags and scans do not cross these
constexpr uint32_t fFormatting = 1u << 2;
constexpr uint32_t fBarrier = 1u << 3;      // scope marker of the default scope
constexpr uint32_t fClosesP = 1u << 4;      // the start tag closes an open <p>
constexpr uint32_t fHeadContent = 1u << 5;
constexpr uint32_t fImpliedEnd = 1u << 6;
constexpr uint32_t fHeading = 1u << 7;
constexpr uint32_t fBreakout = 1u << 8;     // leaves <svg>/<math> content
constexpr uint32_t fTableContext = 1u << 9;
constexpr uint32_t fForeign = 1u << 10;
constexpr uint32_t fRawText = 1u << 11;
constexpr uint32_t fCharData = 1u << 12;
constexpr uint32_t fSkipNewline = 1u << 13;

constexpr uint32_t kBlock = fSpecial | fClosesP;
constexpr uint32_t kHeadingFlags = kBlock | fHeading | fBreakout;
constexpr uint32_t kVoidSpecial = fSpecial | fVoid;
}

struct TagInfo {
    std::string_view name;
    uint32_t flags;
    uint16_t id;
};

namespace {
template <size_t N>
constexpr std::array<TagInfo, N> numbered(std::array<TagInfo, N> tags) {
    for (size_t i = 0; i < N; ++i) tags[i].id = static_cast<uint16_t>(i);
    return tags;
}

// Sorted by name (checked below); ids are the indexes.
constexpr auto kTags = numbered(std::to_array<TagInfo>({
    {"a", fFormatting, 0},
    {"abbr", 0, 0},
    {"acronym", 0, 0},
    {"address", kBlock, 0},
    {"applet", fSpecial | fBarrier, 0},
    {"area", kVoidSpecial, 0},
    {"article", kBlock, 0},
    {"aside", kBlock, 0},
    {"audio", 0, 0},
    {"b", fFormatting | fBreakout, 0},
    {"base", kVoidSpecial | fHeadContent, 0},
    {"basefont", kVoidSpecial | fHeadContent, 0},
    {"bdi", 0, 0},
    {"bdo", 0, 0},
    {"bgsound", kVoidSpecial | fHeadContent, 0},
    {"big", fFormatting | fBreakout, 0},
    {"blink", 0, 0},
    {"blockquote", kBlock | fBreakout, 0},
    {"body", fSpecial | fBreakout, 0},
    {"br", kVoidSpecial | fBreakout, 0},
    {"button", fSpecial, 0},
    {"canvas", 0, 0},
    {"caption", fSpecial | fBarrier | fTableContext, 0},
    {"center", kBlock | fBreakout, 0},
    {"cite", 0, 0},
    {"code", fFormatting | fBreakout, 0},
    {"col", kVoidSpecial, 0},
    {"colgroup", fSpecial | fTableContext, 0},
    {"data", 0, 0},
    {"datalist", 0, 0},
    {"dd", fSpecial | fImpliedEnd | fBreakout, 0},
    {"del", 0, 0},
    {"details", kBlock, 0},
    {"dfn", 0, 0},
    {"dialog", fClosesP, 0},
    {"dir", kBlock, 0},
    {"div", kBlock | fBreakout, 0},
    {"dl", kBlock | fBreakout, 0},
    {"dt", fSpecial | fImpliedEnd | fBreakout, 0},
    {"em", fFormatting | fBreakout, 0},
    {"embed", kVoidSpecial | fBreakout, 0},
    {"fieldset", kBlock, 0},
    {"figcaption", kBlock, 0},
    {"figure", kBlock, 0},
    {"font", fFormatting, 0},
    {"footer", kBlock, 0},
    {"form", kBlock, 0},
    {"frame", kVoidSpecial, 0},
    {"frameset", fSpecial, 0},
    {"h1", kHeadingFlags, 0},
    {"h2", kHeadingFlags, 0},
    {"h3", kHeadingFlags, 0},
    {"h4", kHeadingFlags, 0},
    {"h5", kHeadingFlags, 0},
    {"h6", kHeadingFlags, 0},
    {"head", fSpecial | fBreakout, 0},
    {"header", kBlock, 0},
    {"hgroup", kBlock, 0},
    {"hr", kBlock | fVoid | fBreakout, 0},
    {"html", fSpecial | fBarrier, 0},
    {"i", fFormatting | fBreakout, 0},
    {"iframe", fSpecial | fRawText, 0},
    {"img", kVoidSpecial | fBreakout, 0},
    {"input", kVoidSpecial, 0},
    {"ins", 0, 0},
    {"kbd", 0, 0},
    {"keygen", kVoidSpecial, 0},
    {"label", 0, 0},
    {"legend", 0, 0},
    {"li", fSpecial | fImpliedEnd | fBreakout, 0},
    {"link", kVoidSpecial | fHeadContent, 0},
    {"listing", kBlock | fBreakout | fSkipNewline, 0},
    {"main", kBlock, 0},
    {"map", 0, 0},
    {"mark", 0, 0},
    {"marquee", fSpecial | fBarrier, 0},
    {"math", fForeign, 0},
    {"menu", kBlock | fBreakout, 0},
    {"meta", kVoidSpecial | fHeadContent | fBreakout, 0},
    {"meter", 0, 0},
    {"nav", kBlock, 0},
    {"nobr", fFormatting | fBreakout, 0},
    {"noembed", fSpecial | fRawText, 0},
    {"noframes", fSpecial | fRawText, 0},
    {"noscript", fSpecial | fHeadContent, 0},
    {"object", fSpecial | fBarrier, 0},
    {"ol", kBlock | fBreakout, 0},
    {"optgroup", fImpliedEnd, 0},
    {"option", fImpliedEnd, 0},
    {"output", 0, 0},
    {"p", kBlock | fImpliedEnd | fBreakout, 0},
    {"param", kVoidSpecial, 0},
    {"picture", 0, 0},
    {"plaintext", kBlock, 0},
    {"pre", kBlock | fBreakout | fSkipNewline, 0},
    {"progress", 0, 0},
    {"q", 0, 0},
    {"rb", fImpliedEnd, 0},
    {"rp", fImpliedEnd, 0},
    {"rt", fImpliedEnd, 0},
    {"rtc", fImpliedEnd, 0},
    {"ruby", fBreakout, 0},
    {"s", fFormatting | fBreakout, 0},
    {"samp", 0, 0},
    {"script", fSpecial | fHeadContent | fRawText, 0},
    {"search", kBlock, 0},
    {"section", kBlock, 0},
    {"select", fSpecial, 0},
    {"slot", 0, 0},
    {"small", fFormatting | fBreakout, 0},
    {"source", kVoidSpecial, 0},
    {"span", fBreakout, 0},
    {"strike", fFormatting | fBreakout, 0},
    {"strong", fFormatting | fBreakout, 0},
    {"style", fSpecial | fHeadContent | fRawText, 0},
    {"sub", fBreakout, 0},
    {"summary", kBlock, 0},
    {"sup", fBreakout, 0},
    {"svg", fForeign, 0},
    {"table", kBlock | fBarrier | fTableContext | fBreakout, 0},
    {"tbody", fSpecial | fTableContext, 0},
    {"td", fSpecial | fBarrier | fTableContext, 0},
    {"template", fSpecial | fBarrier | fHeadContent, 0},
    {"textarea", fSpecial | fCharData, 0},
    {"tfoot", fSpecial | fTableContext, 0},
    {"th", fSpecial | fBarrier | fTableContext, 0},
    {"thead", fSpecial | fTableContext, 0},
    {"time", 0, 0},
    {"title", fSpecial | fHeadContent | fCharData, 0},
    {"tr", fSpecial | fTableContext, 0},
    {"track", kVoidSpecial, 0},
    {"tt", fFormatting | fBreakout, 0},
    {"u", fFormatting | fBreakout, 0},
    {"ul", kBlock | fBreakout, 0},
    {"var", fBreakout, 0},
    {"video", 0, 0},
    {"wbr", kVoidSpecial, 0},
    {"xmp", kBlock | fRawText, 0},
}));

constexpr uint16_t kCount = static_cast<uint16_t>(kTags.size());
constexpr TagInfo kUnknown{{}, 0, kCount};
constexpr TagInfo kRoot{"#document", 0, static_cast<uint16_t>(kCount + 1)};

static_assert(std::ranges::is_sorted(kTags, {}, &TagInfo::name), "the tag table must stay sorted by name");

constexpr uint16_t idOf(std::string_view name) {
    for (const TagInfo& tag : kTags)
        if (tag.name == name) return tag.id;
    throw "unknown tag name";  // makes a misspelt name below a compile error
}
constexpr uint16_t kA = idOf("a"), kAddress = idOf("address"), kBody = idOf("body"), kBr = idOf("br"),
                   kButton = idOf("button"), kCaption = idOf("caption"), kCol = idOf("col"),
                   kColgroup = idOf("colgroup"), kDd = idOf("dd"), kDir = idOf("dir"), kDiv = idOf("div"),
                   kDl = idOf("dl"), kDt = idOf("dt"), kFont = idOf("font"), kForm = idOf("form"),
                   kH1 = idOf("h1"), kH6 = idOf("h6"), kHead = idOf("head"), kHtml = idOf("html"),
                   kLi = idOf("li"), kMenu = idOf("menu"), kNobr = idOf("nobr"), kOl = idOf("ol"),
                   kOptgroup = idOf("optgroup"), kOption = idOf("option"), kP = idOf("p"),
                   kPlaintext = idOf("plaintext"), kRb = idOf("rb"), kRp = idOf("rp"), kRt = idOf("rt"),
                   kRtc = idOf("rtc"), kRuby = idOf("ruby"), kScript = idOf("script"), kSelect = idOf("select"),
                   kStyle = idOf("style"), kTable = idOf("table"), kTbody = idOf("tbody"), kTd = idOf("td"),
                   kTemplate = idOf("template"), kTfoot = idOf("tfoot"), kTh = idOf("th"),
                   kThead = idOf("thead"), kTr = idOf("tr"), kUl = idOf("ul");

const TagInfo& lookup(std::string_view name) noexcept {
    const auto it = std::ranges::lower_bound(kTags, name, {}, &TagInfo::name);
    return it != kTags.end() && it->name == name ? *it : kUnknown;
}
const TagInfo& tagOf(uint16_t id) noexcept { return kTags[id]; }

bool allSpace(std::wstring_view s) noexcept {
    return std::ranges::all_of(s, [](wchar_t c) { return isHtmlSpace(c); });
}
bool isStructure(uint16_t id) noexcept {
    return id == kTable || id == kTbody || id == kThead || id == kTfoot || id == kTr;
}
bool isSection(uint16_t id) noexcept { return id == kTbody || id == kThead || id == kTfoot; }
bool isCell(uint16_t id) noexcept { return id == kTd || id == kTh; }
bool isIntegrationPoint(std::string_view name) noexcept {
    return name == "foreignobject" || name == "desc" || name == "title" || name == "mi" || name == "mo" ||
           name == "mn" || name == "ms" || name == "mtext" || name == "annotation-xml";
}
bool breaksOutOfForeign(const TagInfo& info, const TagToken& token) noexcept {
    if (info.flags & fBreakout) return true;
    if (info.id != kFont) return false;
    return std::ranges::any_of(token.attributes, [](const Attribute& a) {
        return a.name == "color" || a.name == "face" || a.name == "size";
    });
}
}

bool isVoidTag(std::string_view name) noexcept { return (lookup(name).flags & fVoid) != 0; }

TreeBuilder::TreeBuilder(Tree& tree) : tree_(tree), open_(static_cast<size_t>(kCount) + 2, 0) {
    if (!tree_.root) tree_.root = makeElement("#document");
    stack_.push_back({tree_.root.get(), &kRoot, 0, Mode::html, false});
}

bool TreeBuilder::inForeign() const noexcept { return stack_.back().mode == Mode::foreign; }

void TreeBuilder::setTitleOnce(std::wstring title) {
    if (titleSet_) return;
    titleSet_ = true;
    tree_.title = std::move(title);
}

// --- stack ---------------------------------------------------------------------------------------------------------

void TreeBuilder::pushEntry(Node* node, const TagInfo& info, Mode mode, bool virt) {
    uint32_t ctx = stack_.back().ctx;
    if (!virt) {
        if (info.flags & fTableContext) ctx = static_cast<uint32_t>(stack_.size());
        else if (info.id == kTemplate) ctx = 0;
        ++open_[info.id];
    }
    stack_.push_back({node, &info, ctx, mode, virt});
}

void TreeBuilder::popEntry() noexcept {
    const Open& top = stack_.back();
    if (!top.virt) --open_[top.info->id];
    stack_.pop_back();
    if (floor_ > stack_.size()) floor_ = stack_.size();
}

void TreeBuilder::popThrough(size_t index) noexcept {
    while (stack_.size() > index && stack_.size() > 1) popEntry();
}

void TreeBuilder::pop() {
    if (stack_.size() > 1) popEntry();
}

void TreeBuilder::popTo(size_t depth) {
    popThrough(std::max<size_t>(depth, 1));
}

bool TreeBuilder::isBarrier(const Open& open, Scope scope) const noexcept {
    const uint16_t id = open.info->id;
    if (scope == Scope::table) return id == kHtml || id == kTable || id == kTemplate;
    if (open.mode == Mode::integration || (open.info->flags & fBarrier)) return true;
    if (scope == Scope::button) return id == kButton;
    if (scope == Scope::listItem) return id == kOl || id == kUl;
    return false;
}

size_t TreeBuilder::findScoped(const TagInfo& target, Scope scope) const noexcept {
    if (open_[target.id] == 0) return npos;
    for (size_t i = stack_.size(); i-- > floor_;) {
        const Open& open = stack_[i];
        if (!open.virt && open.info == &target) return i;
        if (isBarrier(open, scope)) break;
    }
    return npos;
}

size_t TreeBuilder::findByName(const TagInfo& info, std::string_view name) const noexcept {
    if (open_[info.id] == 0) return npos;
    const bool known = info.id < kCount;
    for (size_t i = stack_.size(); i-- > floor_;) {
        const Open& open = stack_[i];
        if (!open.virt && (known ? open.info == &info : open.info->id == info.id && open.node->tag == name)) return i;
        if (open.info->flags & fSpecial) break;
    }
    return npos;
}

bool TreeBuilder::fosterTarget(Node*& parent, size_t& index) const noexcept {
    for (size_t i = stack_.size(); i-- > floor_;) {
        if (stack_[i].virt || stack_[i].info->id != kTable) continue;
        parent = stack_[i - 1].node;
        index = npos;
        const Node* table = stack_[i].node;
        for (size_t k = parent->children.size(); k-- > 0 && k + 8 > parent->children.size();) {
            if (parent->children[k].get() == table) {
                index = k;
                break;
            }
        }
        return true;
    }
    return false;
}

// --- nodes ---------------------------------------------------------------------------------------------------------

Node* TreeBuilder::addElement(std::string&& tag, std::vector<Attribute>&& attributes, Node& parent, size_t index) {
    if (nodes_ >= kMaxNodes) {
        tree_.truncated = true;
        return nullptr;
    }
    auto node = makeElement(std::move(tag), std::move(attributes));
    Node* raw = node.get();
    if (index >= parent.children.size()) parent.children.push_back(std::move(node));
    else parent.children.insert(parent.children.begin() + static_cast<std::ptrdiff_t>(index), std::move(node));
    ++nodes_;
    return raw;
}

// Appends to the text node before `index` while it stays within kMaxTextNode, then adds new nodes of at most that size
// (`whole` keeps the text in one node).
void TreeBuilder::insertText(Node& parent, std::wstring&& s, size_t index, bool whole) {
    if (s.empty()) return;
    auto& kids = parent.children;
    size_t at = std::min(index, kids.size());
    const auto cut = [&](size_t from, size_t count) {
        if (from + count < s.size() && count > 0 && isHighSurrogate(s[from + count - 1])) --count;
        return count;
    };
    size_t from = 0;
    if (at > 0 && kids[at - 1]->isText()) {
        std::wstring& last = kids[at - 1]->text;
        size_t count = s.size();
        if (!whole) count = cut(0, std::min(count, last.size() < kMaxTextNode ? kMaxTextNode - last.size() : 0));
        last.append(s, 0, count);
        from = count;
    }
    while (from < s.size()) {
        if (nodes_ >= kMaxNodes) {
            tree_.truncated = true;
            return;
        }
        const size_t count = whole ? s.size() - from : cut(from, std::min(s.size() - from, kMaxTextNode));
        auto node = from == 0 && count == s.size() ? makeText(std::move(s)) : makeText(s.substr(from, count));
        if (at == kids.size()) kids.push_back(std::move(node));
        else kids.insert(kids.begin() + static_cast<std::ptrdiff_t>(at), std::move(node));
        ++at;
        ++nodes_;
        from += count;
    }
}

// --- primitives (Markdown) -----------------------------------------------------------------------------------------

Node* TreeBuilder::push(std::string tag, std::vector<Attribute> attributes) {
    const TagInfo& info = lookup(tag);
    Node* parent = stack_.back().node;
    if (stack_.size() <= kMaxDepth) {
        if (Node* node = addElement(std::move(tag), std::move(attributes), *parent)) {
            pushEntry(node, info, Mode::html, false);
            return node;
        }
    }
    pushEntry(parent, info, Mode::html, true);
    return nullptr;
}

void TreeBuilder::leaf(std::string tag, std::vector<Attribute> attributes) {
    addElement(std::move(tag), std::move(attributes), *stack_.back().node);
}

void TreeBuilder::addText(std::wstring_view s) {
    if (!s.empty()) insertText(*stack_.back().node, std::wstring(s));
}

// --- HTML ----------------------------------------------------------------------------------------------------------

void TreeBuilder::closeParagraph() {
    const size_t i = findScoped(tagOf(kP), Scope::button);
    if (i != npos) popThrough(i);
}

void TreeBuilder::closeHead() {
    if (open_[kHead] == 0) return;
    for (size_t i = stack_.size(); i-- > floor_;) {
        if (!stack_[i].virt && stack_[i].info->id == kHead) {
            popThrough(i);
            return;
        }
    }
}

void TreeBuilder::closeListItem(bool definition) {
    for (size_t i = stack_.size(); i-- > floor_;) {
        const uint16_t id = stack_[i].info->id;
        if (definition ? (id == kDd || id == kDt) : id == kLi) {
            popThrough(i);
            break;
        }
        if ((stack_[i].info->flags & fSpecial) && id != kAddress && id != kDiv && id != kP) break;
    }
    closeParagraph();
}

// Applies the implied end tags a start tag causes. Returns false when the tag has to be ignored.
bool TreeBuilder::impliedEnds(const TagInfo& tag) {
    const auto topIs = [this](uint16_t id) {
        return stack_.size() > floor_ && !stack_.back().virt && stack_.back().info->id == id;
    };
    const auto popImplied = [this](bool keepRtc) {
        while (stack_.size() > floor_ && (stack_.back().info->flags & fImpliedEnd) &&
               !(keepRtc && stack_.back().info->id == kRtc))
            popEntry();
    };
    const uint16_t id = tag.id;
    if (tag.flags & fClosesP) closeParagraph();
    if ((tag.flags & fHeading) && stack_.size() > floor_ && (stack_.back().info->flags & fHeading)) popEntry();
    if (id == kLi) {
        closeListItem(false);
    } else if (id == kDd || id == kDt) {
        closeListItem(true);
    } else if (id == kButton || id == kA || id == kNobr) {
        const size_t i = findScoped(tag, Scope::normal);
        if (i != npos) popThrough(i);
    } else if (id == kOption) {
        if (topIs(kOption)) popEntry();
    } else if (id == kOptgroup) {
        if (topIs(kOption)) popEntry();
        if (topIs(kOptgroup)) popEntry();
    } else if (id == kRb || id == kRtc || id == kRt || id == kRp) {
        if (findScoped(tagOf(kRuby), Scope::normal) != npos) popImplied(id == kRt || id == kRp);
    } else if (id == kForm && open_[kForm] != 0) {
        for (size_t i = stack_.size(); i-- > floor_;)
            if (!stack_[i].virt && stack_[i].info->id == kForm) return false;
    }
    return true;
}

// Table structure repairs for a start tag, driven by the innermost table part that is open. May pop and push implied
// elements. Returns false when the tag has to be ignored; `foster` says the element belongs in front of the table.
bool TreeBuilder::fixTable(const TagInfo& tag, bool& foster) {
    foster = false;
    const uint16_t id = tag.id;
    const bool cell = isCell(id);
    const bool part = cell || isSection(id) || id == kTr || id == kCaption || id == kCol || id == kColgroup;
    const auto pushImplied = [this](uint16_t implied) {
        if (stack_.size() > kMaxDepth) return false;
        Node* node = addElement(std::string(tagOf(implied).name), {}, *stack_.back().node);
        if (!node) return false;
        pushEntry(node, tagOf(implied), Mode::html, false);
        return true;
    };
    const auto clearTo = [this](size_t index) {
        if (stack_.size() > index + 1) popThrough(index + 1);
    };
    for (int round = 0; round < 8; ++round) {
        const size_t ctx = stack_.back().ctx;
        if (ctx < floor_) return !part;  // a stray cell, row or section outside a table is dropped
        const uint16_t where = stack_[ctx].info->id;
        if (where == kTd || where == kTh || where == kCaption) {
            if (!part) return true;
            popThrough(ctx);
            continue;
        }
        const bool structural = part || id == kTable;
        if (where == kColgroup) {
            if (id == kCol) {
                clearTo(ctx);
                return true;
            }
            popThrough(ctx);
            continue;
        }
        if (id == kScript || id == kStyle || id == kTemplate) return true;
        if (structural) clearTo(ctx);
        if (where == kTable) {
            if (id == kCaption || id == kColgroup || isSection(id)) return true;
            if (id == kCol) {
                if (!pushImplied(kColgroup)) return true;
                continue;
            }
            if (cell || id == kTr) {
                if (!pushImplied(kTbody)) return true;
                continue;
            }
            if (id == kTable) {
                popThrough(ctx);
                continue;
            }
        } else if (isSection(where)) {
            if (id == kTr) return true;
            if (cell) {
                if (!pushImplied(kTr)) return true;
                continue;
            }
            if (structural) {
                popThrough(ctx);
                continue;
            }
        } else if (where == kTr) {
            if (cell) return true;
            if (structural) {
                popThrough(ctx);
                continue;
            }
        } else {
            return true;
        }
        const Open& top = stack_.back();
        foster = !top.virt && isStructure(top.info->id);
        return true;
    }
    return true;
}

Raw TreeBuilder::insertForeign(TagToken&& token, const TagInfo& info) {
    const Mode mode = isIntegrationPoint(token.name) ? Mode::integration : Mode::foreign;
    const bool selfClosing = token.selfClosing;
    Node* node = addElement(std::move(token.name), std::move(token.attributes), *stack_.back().node);
    if (node && !selfClosing && stack_.size() <= kMaxDepth) pushEntry(node, info, mode, false);
    return Raw::none;
}

Raw TreeBuilder::insertElement(TagToken&& token, const TagInfo& info, bool foster) {
    Node* parent = stack_.back().node;
    size_t index = npos;
    if (foster && !fosterTarget(parent, index)) parent = stack_.back().node;  // no table open: insert in place
    const bool selfClosing = token.selfClosing;
    Raw raw = Raw::none;
    if (info.flags & fRawText) raw = Raw::rawText;
    else if (info.flags & fCharData) raw = Raw::charData;
    else if (info.id == kPlaintext) raw = Raw::plaintext;
    if (raw != Raw::none) rawName_ = token.name;
    Node* node = addElement(std::move(token.name), std::move(token.attributes), *parent, index);
    if (!node) return raw;
    const bool foreign = (info.flags & fForeign) != 0;
    const bool open = !(info.flags & fVoid) && !(foreign && selfClosing) && stack_.size() <= kMaxDepth;
    if (open) pushEntry(node, info, foreign ? Mode::foreign : Mode::html, false);
    if (raw != Raw::none) {
        rawOwner_ = node;
        rawPushed_ = open;
    }
    if (info.flags & fSkipNewline) skipNewline_ = true;
    return raw;
}

Raw TreeBuilder::startTag(TagToken&& tag) {
    skipNewline_ = false;
    rawOwner_ = nullptr;
    rawPushed_ = false;
    const TagInfo& info = lookup(tag.name);
    if (stack_.back().mode == Mode::foreign) {
        if (!breaksOutOfForeign(info, tag)) return insertForeign(std::move(tag), info);
        while (stack_.size() > floor_ && stack_.back().mode == Mode::foreign) popEntry();
    }
    const uint16_t id = info.id;
    if (id == kHtml && open_[kHtml] != 0) return Raw::none;
    if (id == kHead && (open_[kHead] != 0 || open_[kBody] != 0)) return Raw::none;
    if (id == kBody && open_[kBody] != 0) return Raw::none;
    if (open_[kHead] != 0 && id != kHead && !(info.flags & fHeadContent)) closeHead();
    bool foster = false;
    if (!fixTable(info, foster) || !impliedEnds(info)) return Raw::none;
    return insertElement(std::move(tag), info, foster);
}

void TreeBuilder::endTag(std::string_view name) {
    skipNewline_ = false;
    const TagInfo& info = lookup(name);
    if (stack_.back().mode == Mode::foreign) {
        for (size_t i = stack_.size(); i-- > floor_;) {
            const Open& open = stack_[i];
            if (open.mode == Mode::html) break;
            if (!open.virt && open.node->tag == name) {
                popThrough(i);
                return;
            }
        }
    }
    const uint16_t id = info.id;
    if (id == kBody || id == kHtml) return;
    if (id == kBr) {
        leaf("br");
        return;
    }
    size_t index = npos;
    if (id == kP) {
        index = findScoped(info, Scope::button);
        if (index == npos) {
            leaf("p");
            return;
        }
    } else if (id == kLi) {
        index = findScoped(info, Scope::listItem);
    } else if (info.flags & fHeading) {
        for (uint16_t h = kH1; h <= kH6; ++h) {
            const size_t found = findScoped(tagOf(h), Scope::normal);
            if (found != npos && (index == npos || found > index)) index = found;
        }
    } else if (isCell(id) || isSection(id) || id == kTr || id == kTable || id == kCaption || id == kColgroup) {
        index = findScoped(info, Scope::table);
    } else if (info.flags & (fSpecial | fFormatting)) {
        index = findScoped(info, Scope::normal);
    } else {
        index = findByName(info, name);
    }
    if (index != npos) popThrough(index);
}

void TreeBuilder::text(std::wstring&& s) {
    if (s.empty()) return;
    if (std::exchange(skipNewline_, false) && s.front() == L'\n') {
        s.erase(0, 1);
        if (s.empty()) return;
    }
    for (int round = 0; round < 4; ++round) {
        const Open& top = stack_.back();
        if (top.mode != Mode::html || top.virt) break;
        const uint16_t id = top.info->id;
        if (isStructure(id)) {
            if (allSpace(s)) return;
            Node* parent = nullptr;
            size_t index = npos;
            if (!fosterTarget(parent, index)) break;
            insertText(*parent, std::move(s), index);
            return;
        }
        if (id == kColgroup) {
            if (allSpace(s)) return;
            if (stack_.size() <= floor_) break;
            popEntry();
            continue;
        }
        if (id == kHead) {
            if (allSpace(s)) return;
            if (stack_.size() <= floor_) break;
            popEntry();
            continue;
        }
        if (id == kHtml || id == kUl || id == kOl || id == kDl || id == kMenu || id == kDir || id == kSelect) {
            if (allSpace(s)) return;
        } else if (top.info == &kRoot && allSpace(s)) {
            const auto& kids = top.node->children;
            if (kids.empty() || (!kids.back()->isText() && kids.back()->tag == "html")) return;
        }
        break;
    }
    insertText(*stack_.back().node, std::move(s));
}

void TreeBuilder::rawContent(std::wstring&& s) {
    Node* owner = std::exchange(rawOwner_, nullptr);
    const bool pushed = std::exchange(rawPushed_, false);
    if (owner) {
        if (owner->tag == "textarea" && !s.empty() && s.front() == L'\n') s.erase(0, 1);
        if (owner->tag == "title") setTitleOnce(collapseSpace(s));
        if (!s.empty()) insertText(*owner, std::move(s), npos, owner->tag == "script" || owner->tag == "style");
    }
    if (pushed && stack_.size() > 1) popEntry();
}
}
