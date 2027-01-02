#include "odf_view.h"
#include "office_model.h"
#include "tools.h"
#include <charconv>
#include <cmath>

// OpenDocument text and presentations -> a rich::Tree: headings, paragraphs with bold, italic, underline, strike-through,
// super/subscript, lists, tables, links and pictures for a text document; one section per slide (title, text, tables,
// pictures, speaker notes) for a presentation. Page layout, columns, headers and footers, comments and footnote bodies
// are left out: this is a reading view.
#if ENABLE_EBOOK
namespace eve::doc {
double odfPixels(std::string_view text) noexcept {
    text = trim(text);
    double value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || !std::isfinite(value) || value <= 0) return 0;
    const std::string_view unit(end, static_cast<size_t>(text.data() + text.size() - end));
    if (unit == "cm") return value / 2.54 * 96;
    if (unit == "mm") return value / 25.4 * 96;
    if (unit == "in") return value * 96;
    if (unit == "pt") return value * 96 / 72;
    if (unit == "pc") return value * 16;
    if (unit == "px" || unit.empty()) return value;
    return 0;
}

namespace {
using rich::Attribute;
using rich::DomBuilder;

constexpr size_t kMaxContent = 24 * MiB, kMaxImageBytes = 6 * MiB, kMaxImageTotal = 24 * MiB, kMaxImages = 80;
constexpr size_t kMaxNesting = 24, kMaxSlides = 500;

struct Look {
    std::optional<bool> bold, italic, underline, strike;
    int position{};       // 1 raised, -1 lowered
    std::string align;    // a paragraph's text-align as written
};
struct Style {
    std::string parent;
    Look look;
};

class Styles {
    std::unordered_map<std::string, Style> styles_;
    std::unordered_map<std::string, std::vector<bool>> lists_;   // per list style: numbered or not, for levels 1 to 10

public:
    // Reads the text and paragraph styles and the list styles of a content.xml or styles.xml.
    void read(const Node& root) {
        for (const Node* style : root.all("style", 20000)) {
            const std::string name(style->attr("name"));
            const auto family = style->attr("family");
            if (name.empty() || !(iequals(family, "text") || iequals(family, "paragraph"))) continue;
            Style s;
            s.parent = std::string(style->attr("parent-style-name"));
            if (const Node* text = style->child("text-properties")) {
                if (const auto weight = text->attr("font-weight"); !weight.empty())
                    s.look.bold = iequals(weight, "bold") || count(weight).value_or(0) >= 600;
                if (const auto italic = text->attr("font-style"); !italic.empty())
                    s.look.italic = iequals(italic, "italic") || iequals(italic, "oblique");
                if (const auto underline = text->attr("text-underline-style"); !underline.empty())
                    s.look.underline = !iequals(underline, "none");
                if (const auto strike = text->attr("text-line-through-style"); !strike.empty())
                    s.look.strike = !iequals(strike, "none");
                if (const auto position = text->attr("text-position"); !position.empty()) {
                    if (istarts(position, "super")) s.look.position = 1;
                    else if (istarts(position, "sub")) s.look.position = -1;
                    else if (position.front() == '-') s.look.position = -1;
                    else if (position.front() != '0') s.look.position = 1;
                }
            }
            if (const Node* paragraph = style->child("paragraph-properties")) s.look.align = std::string(paragraph->attr("text-align"));
            styles_[name] = std::move(s);
        }
        for (const Node* list : root.all("list-style", 2048)) {
            auto& levels = lists_[std::string(list->attr("name"))];
            levels.assign(10, false);
            for (const Node& level : list->children) {
                const auto n = count(level.attr("level")).value_or(0);
                if (n >= 1 && n <= 10) levels[n - 1] = level.is("list-level-style-number");
            }
        }
    }
    // A style with what it inherits: the nearest statement wins.
    [[nodiscard]] Look look(std::string_view name) const {
        Look merged;
        std::string current(name);
        for (int hop = 0; hop < 8 && !current.empty(); ++hop) {
            const auto found = styles_.find(current);
            if (found == styles_.end()) break;
            const Look& l = found->second.look;
            if (!merged.bold) merged.bold = l.bold;
            if (!merged.italic) merged.italic = l.italic;
            if (!merged.underline) merged.underline = l.underline;
            if (!merged.strike) merged.strike = l.strike;
            if (!merged.position) merged.position = l.position;
            if (merged.align.empty()) merged.align = l.align;
            current = found->second.parent;
        }
        return merged;
    }
    // 1 for a paragraph in the Title style, 2 for Subtitle; paragraphs that are headings without being text:h.
    [[nodiscard]] int headingOf(std::string_view name) const {
        std::string current(name);
        for (int hop = 0; hop < 8 && !current.empty(); ++hop) {
            if (iequals(current, "Title")) return 1;
            if (iequals(current, "Subtitle")) return 2;
            const auto found = styles_.find(current);
            if (found == styles_.end()) break;
            current = found->second.parent;
        }
        return 0;
    }
    [[nodiscard]] bool numbered(std::string_view list, int level) const {
        const auto found = lists_.find(std::string(list));
        return found != lists_.end() && level >= 1 && level <= 10 && found->second[static_cast<size_t>(level) - 1];
    }
};

bool blank(std::string_view text) noexcept { return text.find_first_not_of(" \t\r\n") == text.npos; }

class Writer {
    const Package& package_;
    Language language_;
    DomBuilder out_;
    Styles styles_;
    size_t imageBytes_{}, images_{}, nesting_{};
    int cells_{};   // how many table cells the writer is inside: their paragraphs are set tight
    std::wstring firstHeading_;

    template<class Body> void decorated(const Look& look, Body&& body) {
        size_t opened = 0;
        const auto enter = [&](const char* tag) {
            out_.open(tag);
            ++opened;
        };
        if (look.bold.value_or(false)) enter("strong");
        if (look.italic.value_or(false)) enter("em");
        if (look.underline.value_or(false)) enter("u");
        if (look.strike.value_or(false)) enter("del");
        if (look.position > 0) enter("sup");
        else if (look.position < 0) enter("sub");
        body();
        while (opened--) out_.close();
    }

    // ---- inline content ---------------------------------------------------------------------------------------------
    void picture(const Node& holder) {
        if (images_ >= kMaxImages) return;
        const Node* image = holder.child("image");
        if (!image) return;
        const auto path = joinPath("content.xml", image->attr("href"));
        if (!path) return;
        const auto* entry = package_.find(*path);
        if (!entry || entry->size > kMaxImageBytes || imageBytes_ + entry->size > kMaxImageTotal) return;
        auto bytes = package_.read(*path, kMaxImageBytes);
        if (!bytes) return;
        auto uri = office::pictureUri(*path, *bytes);
        if (uri.empty()) return;
        imageBytes_ += bytes->size();
        ++images_;
        std::vector<Attribute> attributes{DomBuilder::attribute("src", std::move(uri)), DomBuilder::attribute("alt", {})};
        const double width = odfPixels(holder.attr("width")), height = odfPixels(holder.attr("height"));
        if (width >= 1 && height >= 1 && width < 20000 && height < 20000) {
            attributes.push_back(DomBuilder::attribute("width", std::to_wstring(static_cast<int>(width))));
            attributes.push_back(DomBuilder::attribute("height", std::to_wstring(static_cast<int>(height))));
        }
        out_.leaf("img", std::move(attributes));
    }
    [[nodiscard]] static bool skipped(const Node& c) {
        static constexpr std::string_view names[]{"annotation", "annotation-end", "tracked-changes", "changed-region", "note-body",
                                                  "note-citation", "sequence-decls", "variable-decls", "user-field-decls",
                                                  "dde-connection-decls", "forms", "table-of-content-source",
                                                  "alphabetical-index-source", "illustration-index-source", "object-index-source",
                                                  "table-index-source", "user-index-source", "bibliography-source", "notes",
                                                  "styles", "automatic-styles", "master-styles", "font-face-decls", "scripts"};
        return std::ranges::any_of(names, [&](std::string_view name) { return c.is(name); });
    }
    void link(const Node& a) {
        auto target = widen(a.attr("href"));
        if (!target.empty() && isOpenableLink(target)) {
            out_.open("a", {DomBuilder::attribute("href", std::move(target))});
            inlines(a);
            out_.close();
        } else {
            inlines(a);
        }
    }
    void inlineElement(const Node& c) {
        if (c.is("span")) {
            decorated(styles_.look(c.attr("style-name")), [&] { inlines(c); });
        } else if (c.is("a")) {
            link(c);
        } else if (c.is("s")) {
            out_.text(std::wstring(std::clamp<uint64_t>(count(c.attr("c")).value_or(1), 1, 64), L'\u00a0'));
        } else if (c.is("tab")) {
            out_.text(L"\u2003");
        } else if (c.is("line-break")) {
            out_.leaf("br");
        } else if (c.is("frame")) {
            picture(c);
        } else if (c.is("note")) {
            if (const Node* citation = c.child("note-citation")) out_.element("sup", widen(citation->content()));
        } else if (!skipped(c)) {
            inlines(c);
        }
    }
    // Character data and child elements interleave in the order they were written.
    void inlines(const Node& parent) {
        if (nesting_ >= kMaxNesting) return;
        ++nesting_;
        size_t done = 0;
        const auto own = [&](size_t upTo) {
            upTo = std::min(upTo, parent.text.size());
            if (upTo > done) out_.text(widen(std::string_view(parent.text).substr(done, upTo - done)));
            done = std::max(done, upTo);
        };
        for (const Node& c : parent.children) {
            own(c.anchor);
            inlineElement(c);
        }
        own(parent.text.size());
        --nesting_;
    }

    // ---- blocks -----------------------------------------------------------------------------------------------------
    void paragraph(const Node& p, int level = 0) {
        if (blank(p.text) && p.children.empty()) return;
        const auto style = p.attr("style-name");
        const auto look = styles_.look(style);
        const int heading = level ? level : styles_.headingOf(style);
        const auto shown = p.content();
        if (shown.empty() && !p.find("image")) return;
        std::vector<Attribute> attributes;
        if (look.align == "center") attributes.push_back(DomBuilder::attribute("align", L"center"));
        else if (look.align == "end" || look.align == "right") attributes.push_back(DomBuilder::attribute("align", L"right"));
        if (cells_ && !heading) attributes.push_back(DomBuilder::attribute("style", L"margin:0 0 3px"));
        out_.open(heading ? "h" + std::to_string(std::min(heading, 6)) : std::string("p"), std::move(attributes));
        decorated(look, [&] { inlines(p); });
        out_.close();
        if (heading && firstHeading_.empty()) firstHeading_ = tidy(shown, 160);
    }
    void list(const Node& node, std::string inherited, int depth) {
        if (depth >= 9 || nesting_ >= kMaxNesting) return;
        ++nesting_;
        std::string style(node.attr("style-name"));
        if (style.empty()) style = std::move(inherited);
        out_.open(styles_.numbered(style, depth + 1) ? "ol" : "ul");
        for (const Node& item : node.children) {
            if (!item.is("list-item") && !item.is("list-header")) continue;
            out_.open("li");
            bool first = true;
            for (const Node& c : item.children) {
                if (c.is("p") || c.is("h")) {
                    if (blank(c.text) && c.children.empty()) continue;
                    if (!first) out_.leaf("br");
                    first = false;
                    decorated(styles_.look(c.attr("style-name")), [&] { inlines(c); });
                } else if (c.is("list")) {
                    list(c, style, depth + 1);
                    first = false;
                }
            }
            out_.close();
        }
        out_.close();
        --nesting_;
    }
    void row(const Node& r, bool header) {
        out_.open("tr");
        ++cells_;
        for (const Node& c : r.children) {
            if (!c.is("table-cell")) continue;   // a covered cell belongs to the spanning one
            std::vector<Attribute> attributes;
            if (const auto span = count(c.attr("number-columns-spanned")).value_or(1); span > 1 && span < 64)
                attributes.push_back(DomBuilder::attribute("colspan", std::to_wstring(span)));
            if (const auto span = count(c.attr("number-rows-spanned")).value_or(1); span > 1 && span < 1000)
                attributes.push_back(DomBuilder::attribute("rowspan", std::to_wstring(span)));
            const auto copies = std::clamp<uint64_t>(count(c.attr("number-columns-repeated")).value_or(1), 1, 16);
            for (uint64_t copy = 0; copy < copies; ++copy) {
                out_.open(header ? "th" : "td", attributes);
                blocks(c);
                out_.close();
            }
        }
        --cells_;
        out_.close();
    }
    void rows(const Node& parent, bool header) {
        for (const Node& c : parent.children) {
            if (c.is("table-row")) row(c, header);
            else if (c.is("table-header-rows")) rows(c, true);
            else if (c.is("table-rows") || c.is("table-row-group")) rows(c, header);
        }
    }
    void table(const Node& tbl) {
        if (nesting_ >= kMaxNesting) return;
        ++nesting_;
        out_.open("table", {DomBuilder::attribute("border", L"1"), DomBuilder::attribute("cellpadding", L"5")});
        rows(tbl, false);
        out_.close();
        --nesting_;
    }
    void frame(const Node& f) {
        if (iequals(f.attr("class"), "title")) return;   // a slide's title is its heading
        if (const Node* box = f.child("text-box")) {
            blocks(*box);
        } else if (f.child("image")) {
            out_.open("p");
            picture(f);
            out_.close();
        } else if (const Node* tbl = f.child("table")) {
            table(*tbl);
        }
    }
    void blocks(const Node& parent) {
        if (nesting_ >= kMaxNesting) return;
        ++nesting_;
        for (const Node& c : parent.children) {
            if (c.is("h")) paragraph(c, static_cast<int>(std::clamp<uint64_t>(count(c.attr("outline-level")).value_or(1), 1, 6)));
            else if (c.is("p")) paragraph(c);
            else if (c.is("list")) list(c, {}, 0);
            else if (c.is("table")) table(c);
            else if (c.is("frame")) frame(c);
            else if (!skipped(c)) blocks(c);   // sections, indexes, shapes with text
        }
        --nesting_;
    }

    // ---- slides -----------------------------------------------------------------------------------------------------
    void notes(const Node& page) {
        const Node* holder = page.child("notes");
        if (!holder) return;
        std::vector<const Node*> boxes;
        for (const Node& f : holder->children)
            if (f.is("frame") && iequals(f.attr("class"), "notes"))
                if (const Node* box = f.child("text-box"); box && !blank(box->content())) boxes.push_back(box);
        if (boxes.empty()) return;
        out_.open("blockquote");
        out_.open("p");
        out_.element("strong", language_.text(L"Notes"));
        out_.close();
        for (const Node* box : boxes) blocks(*box);
        out_.close();
    }
    void slide(const Node& page, size_t index) {
        std::wstring title;
        for (const Node& f : page.children)
            if (f.is("frame") && iequals(f.attr("class"), "title") && title.empty()) title = tidy(f.content(), 160);
        if (firstHeading_.empty()) firstHeading_ = title;
        std::wstring heading(language_.text(L"Slide"));
        heading += L' ';
        heading += std::to_wstring(index);
        if (!title.empty()) {
            heading += L" \u2014 ";
            heading += title;
        }
        out_.element("h2", heading);
        blocks(page);
        notes(page);
    }

public:
    Writer(const Package& package, Language language, const Node& content) : package_(package), language_(language) {
        if (const auto styles = readXml(package, "styles.xml", 8 * MiB)) styles_.read(*styles);
        styles_.read(content);
    }
    Result<rich::Tree> text(const Node& body) {
        blocks(body);
        // A document with nothing in it keeps the card of its metadata, which says more than a blank page.
        if (!out_.nodes()) return fail("The document has no text", WINCODEC_ERR_BADIMAGE);
        return out_.finish(std::move(firstHeading_));
    }
    Result<rich::Tree> slides(const Node& presentation) {
        size_t index = 0;
        for (const Node& page : presentation.children) {
            if (!page.is("page")) continue;
            if (index >= kMaxSlides || out_.full()) break;
            slide(page, ++index);
        }
        if (!index) return fail("The presentation has no slides", WINCODEC_ERR_BADIMAGE);
        return out_.finish(std::move(firstHeading_));
    }
};
}

Result<rich::Tree> odfText(const Package& package, Language language) {
    const auto content = readXml(package, "content.xml", kMaxContent);
    if (!content) return fail("The document is too large or unreadable", WINCODEC_ERR_BADIMAGE);
    const Node* body = content->find("text");
    if (!body) return fail("Not an OpenDocument text", WINCODEC_ERR_BADIMAGE);
    return Writer(package, language, *content).text(*body);
}

Result<rich::Tree> odfSlides(const Package& package, Language language) {
    const auto content = readXml(package, "content.xml", kMaxContent);
    if (!content) return fail("The presentation is too large or unreadable", WINCODEC_ERR_BADIMAGE);
    const Node* body = content->find("presentation");
    if (!body) return fail("Not an OpenDocument presentation", WINCODEC_ERR_BADIMAGE);
    return Writer(package, language, *content).slides(*body);
}
}
#endif
