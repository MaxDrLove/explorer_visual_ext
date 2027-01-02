#include "office_model.h"
#include "graphics.h"
#include "tools.h"
#include <charconv>
#include <map>

// word/document.xml -> a rich::Tree: headings (by style name or outline level), paragraphs with bold, italic, underline,
// strike-through, super/subscript and colour, bulleted and numbered lists (set on the paragraph or by its style), quotations,
// tables, hyperlinks and embedded pictures.
// Headers, footers, footnotes, text boxes and comments are left out; the document's own layout (pages, columns, fonts) is
// not reproduced: this is a reading view.
namespace eve::office {
namespace {
using doc::Node;
using rich::DomBuilder;
using rich::Attribute;

constexpr size_t kMaxImageBytes = 6 * MiB, kMaxImageTotal = 24 * MiB, kMaxImages = 80;
constexpr size_t kMaxDepth = 24;
constexpr double kEmuPerPixel = 9525;

struct Style {
    std::string name, basedOn, numId;
    int outline = -1, level = -1;
};

int asInt(std::string_view text, int fallback = -1) noexcept {
    if (const auto n = doc::count(doc::trim(text)); n && *n < 100000) return static_cast<int>(*n);
    return fallback;
}

// A toggle property (w:b, w:i, ...) is on unless it says otherwise.
bool enabled(const Node* property) noexcept {
    if (!property) return false;
    const auto value = property->attr("val");
    return !(doc::iequals(value, "0") || doc::iequals(value, "false") || doc::iequals(value, "off") ||
             doc::iequals(value, "none"));
}

bool hex6(std::string_view s) noexcept {
    return s.size() == 6 && std::ranges::all_of(s, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}

// The viewer paints no shading, so light text meant for a dark cell would vanish on the white page: only colours that
// read on it are kept, and none on the dark theme.
bool readableColor(std::string_view hex) noexcept {
    if (!hex6(hex) || !lightTheme()) return false;
    const auto channel = [&](size_t at) {
        int value = 0;
        std::from_chars(hex.data() + at, hex.data() + at + 2, value, 16);
        return value;
    };
    return 299 * channel(0) + 587 * channel(2) + 114 * channel(4) < 1000 * 200;
}

class Word {
    const doc::Package& package_;
    DomBuilder out_;
    std::unordered_map<std::string, Style> styles_;
    std::unordered_map<std::string, std::string> abstractOf_;
    std::unordered_map<std::string, std::vector<std::string>> formats_;
    Relations relations_;
    size_t imageBytes_{}, images_{}, depth_{}, cells_{};
    struct Frame {
        std::string numId;
        bool itemOpen{};
    };
    std::vector<Frame> lists_;
    std::map<std::pair<std::string, int>, int> counters_;
    std::wstring firstHeading_;

    void readStyles() {
        const auto xml = doc::readXml(package_, "word/styles.xml");
        if (!xml) return;
        for (const Node* style : xml->all("style", 4096)) {
            if (!doc::iequals(style->attr("type"), "paragraph")) continue;
            Style s;
            if (const Node* name = style->child("name")) s.name = doc::lower(name->attr("val"));
            if (const Node* base = style->child("basedOn")) s.basedOn = std::string(base->attr("val"));
            if (const Node* props = style->child("pPr")) {
                if (const Node* outline = props->child("outlineLvl")) s.outline = asInt(outline->attr("val"));
                if (const Node* numbering = props->child("numPr")) {
                    if (const Node* id = numbering->child("numId")) s.numId = std::string(id->attr("val"));
                    if (const Node* at = numbering->child("ilvl")) s.level = asInt(at->attr("val"));
                }
            }
            styles_.emplace(std::string(style->attr("styleId")), std::move(s));
        }
    }
    void readNumbering() {
        const auto xml = doc::readXml(package_, "word/numbering.xml");
        if (!xml) return;
        for (const Node* abstract : xml->all("abstractNum", 1024)) {
            auto& levels = formats_[std::string(abstract->attr("abstractNumId"))];
            levels.assign(9, "decimal");
            for (const Node* level : abstract->all("lvl", 16)) {
                const int index = asInt(level->attr("ilvl"));
                if (index < 0 || index > 8) continue;
                if (const Node* format = level->child("numFmt")) levels[static_cast<size_t>(index)] = std::string(format->attr("val"));
            }
        }
        for (const Node* num : xml->all("num", 4096))
            if (const Node* abstract = num->child("abstractNumId"))
                abstractOf_[std::string(num->attr("numId"))] = std::string(abstract->attr("val"));
    }
    [[nodiscard]] bool ordered(const std::string& numId, int level) const {
        const auto abstract = abstractOf_.find(numId);
        if (abstract == abstractOf_.end()) return false;
        const auto levels = formats_.find(abstract->second);
        if (levels == formats_.end()) return false;
        const auto& format = levels->second[static_cast<size_t>(std::clamp(level, 0, 8))];
        return format != "bullet" && format != "none";
    }
    [[nodiscard]] int headingOf(std::string_view styleId, int direct) const {
        if (direct >= 0 && direct < 9) return direct + 1;
        std::string id(styleId);
        for (int hop = 0; hop < 8 && !id.empty(); ++hop) {
            const auto found = styles_.find(id);
            if (found == styles_.end()) break;
            const Style& style = found->second;
            if (style.name.starts_with("heading ")) {
                const int level = asInt(std::string_view(style.name).substr(8));
                if (level >= 1 && level <= 9) return level;
            }
            if (style.name == "title") return 1;
            if (style.name == "subtitle") return 2;
            if (style.outline >= 0 && style.outline < 9) return style.outline + 1;
            id = style.basedOn;
        }
        return 0;
    }
    // "List Bullet", "List Number" and the like carry their list in the style, not in each paragraph: a paragraph takes the
    // numbering of its style (or of the style that one is based on) unless it states its own.
    void inheritNumbering(std::string_view styleId, std::string& numId, int& level) const {
        std::string id(styleId);
        for (int hop = 0; hop < 8 && !id.empty(); ++hop) {
            const auto found = styles_.find(id);
            if (found == styles_.end()) return;
            const Style& style = found->second;
            if (numId.empty()) numId = style.numId;
            if (level < 0) level = style.level;
            id = style.basedOn;
        }
    }
    [[nodiscard]] bool quoted(std::string_view styleId) const {
        std::string id(styleId);
        for (int hop = 0; hop < 8 && !id.empty(); ++hop) {
            const auto found = styles_.find(id);
            if (found == styles_.end()) return false;
            if (found->second.name == "quote" || found->second.name == "intense quote") return true;
            id = found->second.basedOn;
        }
        return false;
    }

    // ---- lists ------------------------------------------------------------------------------------------------------
    void closeLists(size_t keep = 0) {
        while (lists_.size() > keep) {
            if (lists_.back().itemOpen) out_.close();
            out_.close();
            lists_.pop_back();
        }
    }
    void listItem(const std::string& numId, int level) {
        level = std::clamp(level, 0, 8);
        const auto wanted = static_cast<size_t>(level) + 1;
        const int number = ++counters_[{numId, level}];
        for (int deeper = level + 1; deeper <= 8; ++deeper) counters_.erase({numId, deeper});
        closeLists(wanted);
        if (lists_.size() == wanted && lists_.back().numId != numId) closeLists(wanted - 1);
        while (lists_.size() < wanted) {
            if (!lists_.empty() && !lists_.back().itemOpen) {
                out_.open("li");
                lists_.back().itemOpen = true;
            }
            const int at = static_cast<int>(lists_.size());
            const bool numbered = ordered(numId, at);
            std::vector<Attribute> attributes;
            const int start = at == level ? number : 1;
            if (numbered && start != 1) attributes.push_back(DomBuilder::attribute("start", std::to_wstring(start)));
            out_.open(numbered ? "ol" : "ul", std::move(attributes));
            lists_.push_back({numId, false});
        }
        if (lists_.back().itemOpen) out_.close();
        out_.open("li");
        lists_.back().itemOpen = true;
    }

    // ---- inline content ---------------------------------------------------------------------------------------------
    void picture(const Node& drawing) {
        if (images_ >= kMaxImages) return;
        const Node* blip = drawing.find("blip");
        if (!blip) return;
        const auto relation = relations_.find(std::string(blip->attr("embed")));
        if (relation == relations_.end() || relation->second.external) return;
        const auto path = doc::joinPath("word/document.xml", relation->second.target);
        if (!path) return;
        const auto* entry = package_.find(*path);
        if (!entry || entry->size > kMaxImageBytes || imageBytes_ + entry->size > kMaxImageTotal) return;
        auto bytes = package_.read(*path, kMaxImageBytes);
        if (!bytes) return;
        auto uri = pictureUri(*path, *bytes);
        if (uri.empty()) return;
        imageBytes_ += bytes->size();
        ++images_;
        std::vector<Attribute> attributes{DomBuilder::attribute("src", std::move(uri)), DomBuilder::attribute("alt", {})};
        if (const Node* extent = drawing.find("extent")) {
            const double cx = static_cast<double>(doc::count(extent->attr("cx")).value_or(0)) / kEmuPerPixel;
            const double cy = static_cast<double>(doc::count(extent->attr("cy")).value_or(0)) / kEmuPerPixel;
            if (cx >= 1 && cy >= 1 && cx < 20000 && cy < 20000) {
                attributes.push_back(DomBuilder::attribute("width", std::to_wstring(static_cast<int>(cx))));
                attributes.push_back(DomBuilder::attribute("height", std::to_wstring(static_cast<int>(cy))));
            }
        }
        out_.leaf("img", std::move(attributes));
    }

    void runContent(const Node& parent) {
        for (const Node& c : parent.children) {
            if (c.is("t")) out_.text(widen(c.text));
            else if (c.is("tab")) out_.text(L"\u2003");
            else if (c.is("br") || c.is("cr")) out_.leaf("br");
            else if (c.is("noBreakHyphen")) out_.text(L"\u2011");
            else if (c.is("drawing") || c.is("pict") || c.is("object")) picture(c);
            else if (c.is("AlternateContent")) {
                if (const Node* choice = c.child("Choice")) runContent(*choice);
            }
        }
    }
    void run(const Node& r) {
        size_t opened = 0;
        const auto enter = [&](const char* tag, std::vector<Attribute> attributes = {}) {
            out_.open(tag, std::move(attributes));
            ++opened;
        };
        if (const Node* props = r.child("rPr")) {
            if (enabled(props->child("b"))) enter("strong");
            if (enabled(props->child("i"))) enter("em");
            if (enabled(props->child("u"))) enter("u");
            if (enabled(props->child("strike")) || enabled(props->child("dstrike"))) enter("del");
            if (const Node* vertical = props->child("vertAlign")) {
                if (doc::iequals(vertical->attr("val"), "superscript")) enter("sup");
                else if (doc::iequals(vertical->attr("val"), "subscript")) enter("sub");
            }
            if (const Node* color = props->child("color"); color && readableColor(color->attr("val")))
                enter("span", {DomBuilder::attribute("style", L"color:#" + widen(color->attr("val")))});
        }
        runContent(r);
        while (opened--) out_.close();
    }
    void inlines(const Node& parent) {
        if (depth_ >= kMaxDepth) return;
        ++depth_;
        for (const Node& c : parent.children) {
            if (c.is("r")) {
                run(c);
            } else if (c.is("hyperlink")) {
                const auto relation = relations_.find(std::string(lastAttr(c, "id")));
                std::wstring target;
                if (relation != relations_.end() && relation->second.external) target = widen(relation->second.target);
                if (!target.empty() && isOpenableLink(target)) {
                    out_.open("a", {DomBuilder::attribute("href", std::move(target))});
                    inlines(c);
                    out_.close();
                } else {
                    inlines(c);
                }
            } else if (c.is("ins") || c.is("smartTag") || c.is("fldSimple") || c.is("sdt") || c.is("customXml")) {
                if (c.is("sdt")) {
                    if (const Node* content = c.child("sdtContent")) inlines(*content);
                } else {
                    inlines(c);
                }
            } else if (c.is("sdtContent")) {
                inlines(c);
            }
        }
        --depth_;
    }
    [[nodiscard]] static bool hasContent(const Node& node, int depth = 0) {
        if (depth > 10) return false;
        for (const Node& c : node.children) {
            if (c.is("t") && c.text.find_first_not_of(" \t\r\n") != std::string::npos) return true;
            if (c.is("drawing") || c.is("pict") || c.is("object")) return true;
            if (hasContent(c, depth + 1)) return true;
        }
        return false;
    }

    // ---- blocks -----------------------------------------------------------------------------------------------------
    void paragraph(const Node& p) {
        std::string numId, styleId, align;
        int level = -1, direct = -1;
        if (const Node* props = p.child("pPr")) {
            if (const Node* style = props->child("pStyle")) styleId = std::string(style->attr("val"));
            if (const Node* outline = props->child("outlineLvl")) direct = asInt(outline->attr("val"));
            if (const Node* numbering = props->child("numPr")) {
                if (const Node* id = numbering->child("numId")) numId = std::string(id->attr("val"));
                if (const Node* at = numbering->child("ilvl")) level = asInt(at->attr("val"));
            }
            if (const Node* justification = props->child("jc")) align = std::string(justification->attr("val"));
        }
        if (!hasContent(p)) return;
        std::vector<Attribute> attributes;
        if (align == "center") attributes.push_back(DomBuilder::attribute("align", L"center"));
        else if (align == "right" || align == "end") attributes.push_back(DomBuilder::attribute("align", L"right"));
        const int heading = headingOf(styleId, direct);
        if (heading) {
            closeLists();
            out_.open("h" + std::to_string(std::min(heading, 6)), std::move(attributes));
            inlines(p);
            out_.close();
            if (firstHeading_.empty()) firstHeading_ = headingText(p);
            return;
        }
        if (numId.empty() || level < 0) inheritNumbering(styleId, numId, level);
        if (!numId.empty() && numId != "0") {
            listItem(numId, std::max(level, 0));
            inlines(p);
            return;
        }
        closeLists();
        // Paragraphs in a table cell sit close together, as in Word; the page's paragraph margins would double the row height.
        if (cells_) attributes.push_back(DomBuilder::attribute("style", L"margin:0 0 3px"));
        const bool quote = quoted(styleId);
        if (quote) out_.open("blockquote");
        out_.open("p", std::move(attributes));
        inlines(p);
        out_.close();
        if (quote) out_.close();
    }
    [[nodiscard]] static std::wstring headingText(const Node& p) {
        std::wstring text;
        for (const Node* t : p.all("t", 64)) text += widen(t->text);
        return text.substr(0, 160);
    }

    void table(const Node& tbl) {
        closeLists();
        out_.open("table", {DomBuilder::attribute("border", L"1"), DomBuilder::attribute("cellpadding", L"5")});
        for (const Node& row : tbl.children) {
            if (!row.is("tr")) continue;
            out_.open("tr");
            for (const Node& cell : row.children) {
                if (!cell.is("tc")) continue;
                std::vector<Attribute> attributes;
                if (const Node* props = cell.child("tcPr"))
                    if (const Node* span = props->child("gridSpan"))
                        if (const int n = asInt(span->attr("val")); n > 1 && n < 64)
                            attributes.push_back(DomBuilder::attribute("colspan", std::to_wstring(n)));
                out_.open("td", std::move(attributes));
                ++cells_;
                blocks(cell);
                --cells_;
                closeLists();
                out_.close();
            }
            out_.close();
        }
        out_.close();
    }
    void blocks(const Node& parent) {
        if (depth_ >= kMaxDepth) return;
        ++depth_;
        for (const Node& c : parent.children) {
            if (c.is("p")) paragraph(c);
            else if (c.is("tbl")) table(c);
            else if (c.is("sdt")) {
                if (const Node* content = c.child("sdtContent")) blocks(*content);
            } else if (c.is("sdtContent") || c.is("customXml") || c.is("ins")) {
                blocks(c);
            } else if (c.is("AlternateContent")) {
                if (const Node* choice = c.child("Choice")) blocks(*choice);
            }
        }
        --depth_;
    }

public:
    explicit Word(const doc::Package& package) : package_(package) {}

    Result<Outcome> convert() {
        auto xml = doc::readXml(package_, "word/document.xml", 24 * MiB);
        if (!xml) return fail("The document is too large or unreadable", WINCODEC_ERR_BADIMAGE);
        readStyles();
        readNumbering();
        relations_ = relationsOf(package_, "word/document.xml");
        const Node* body = xml->find("body");
        if (!body) return fail("The document has no body", WINCODEC_ERR_BADIMAGE);
        blocks(*body);
        closeLists();
        Outcome outcome;
        outcome.meta = readMeta(package_);
        outcome.thumbnail = readThumbnail(package_);
        outcome.images = images_;
        std::wstring title = widen(outcome.meta.title);
        if (title.empty()) title = firstHeading_;
        outcome.tree = out_.finish(std::move(title));
        return outcome;
    }
};
}

Result<Outcome> readWord(const doc::Package& package) {
    return Word(package).convert();
}
}
