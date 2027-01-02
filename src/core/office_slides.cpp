#include "office_model.h"
#include "tools.h"

// ppt/slides/slideN.xml -> a rich::Tree: one section per slide, in presentation order, with its title, its text (bulleted
// where the slide bullets it), tables, pictures and speaker notes. Shapes are read in the order they are stacked. Their
// positions, backgrounds, themes, charts and animations are not reproduced: this is the outline of a deck, not a slide
// renderer.
namespace eve::office {
namespace {
using doc::Node;
using rich::Attribute;
using rich::DomBuilder;

constexpr size_t kMaxSlides = 500, kMaxSlideXml = 4 * MiB, kMaxXmlTotal = 48 * MiB;
constexpr size_t kMaxImageBytes = 6 * MiB, kMaxImageTotal = 24 * MiB, kMaxImages = 80, kMaxGroupDepth = 12;
constexpr double kEmuPerPixel = 9525, kMaxPictureWidth = 640;

int number(std::string_view text, int fallback) noexcept {
    if (const auto n = doc::count(doc::trim(text)); n && *n < 100000) return static_cast<int>(*n);
    return fallback;
}
bool on(std::string_view value) noexcept { return value == "1" || doc::iequals(value, "true"); }

class Slides {
    const doc::Package& package_;
    Language language_;
    DomBuilder out_;
    size_t imageBytes_{}, images_{}, xmlBytes_{};
    bool stopped_{};
    std::wstring firstTitle_;
    std::string part_;   // the part being read: its relationships resolve pictures and links
    Relations relations_;
    struct Frame {
        bool numbered;
        bool itemOpen;
    };
    std::vector<Frame> lists_;

    // Every part counts against one budget, so a deck of hundreds of large slides cannot take long or much memory.
    [[nodiscard]] std::optional<Node> load(const std::string& path, size_t limit) {
        const auto* entry = package_.find(path);
        if (!entry) return std::nullopt;
        if (xmlBytes_ + entry->size > kMaxXmlTotal) {
            stopped_ = true;
            return std::nullopt;
        }
        xmlBytes_ += entry->size;
        return doc::readXml(package_, path, limit);
    }

    [[nodiscard]] std::vector<std::string> slideParts() const {
        std::vector<std::string> parts;
        constexpr std::string_view kPresentation = "ppt/presentation.xml";
        if (const auto presentation = doc::readXml(package_, kPresentation, 2 * MiB)) {
            const auto relations = relationsOf(package_, kPresentation);
            for (const Node* id : presentation->all("sldId", kMaxSlides)) {
                const auto found = relations.find(std::string(lastAttr(*id, "id")));
                if (found == relations.end() || found->second.external) continue;
                if (auto path = doc::joinPath(kPresentation, found->second.target); path && package_.find(*path))
                    parts.push_back(std::move(*path));
            }
        }
        if (!parts.empty()) return parts;
        // No usable slide list: every ppt/slides/slideN.xml, by number.
        constexpr std::string_view prefix = "ppt/slides/slide", suffix = ".xml";
        std::vector<std::pair<uint64_t, std::string>> numbered;
        for (const auto& entry : package_.entries()) {
            std::string name = entry.name;
            std::ranges::replace(name, '\\', '/');
            if (!name.starts_with(prefix) || !name.ends_with(suffix) || name.size() <= prefix.size() + suffix.size()) continue;
            const auto digits = std::string_view(name).substr(prefix.size(), name.size() - prefix.size() - suffix.size());
            if (const auto n = doc::count(digits)) numbered.emplace_back(*n, std::move(name));
        }
        std::ranges::sort(numbered);
        for (auto& entry : numbered) {
            if (parts.size() >= kMaxSlides) break;
            parts.push_back(std::move(entry.second));
        }
        return parts;
    }

    // ---- lists ------------------------------------------------------------------------------------------------------
    void closeLists(size_t keep = 0) {
        while (lists_.size() > keep) {
            if (lists_.back().itemOpen) out_.close();
            out_.close();
            lists_.pop_back();
        }
    }
    void item(int level, bool numbered, int start) {
        const auto wanted = static_cast<size_t>(std::clamp(level, 0, 8)) + 1;
        closeLists(wanted);
        if (lists_.size() == wanted && lists_.back().numbered != numbered) closeLists(wanted - 1);
        while (lists_.size() < wanted) {
            if (!lists_.empty() && !lists_.back().itemOpen) {
                out_.open("li");
                lists_.back().itemOpen = true;
            }
            std::vector<Attribute> attributes;
            if (numbered && start > 1 && lists_.size() + 1 == wanted)
                attributes.push_back(DomBuilder::attribute("start", std::to_wstring(start)));
            out_.open(numbered ? "ol" : "ul", std::move(attributes));
            lists_.push_back({numbered, false});
        }
        if (lists_.back().itemOpen) out_.close();
        out_.open("li");
        lists_.back().itemOpen = true;
    }

    // ---- text -------------------------------------------------------------------------------------------------------
    void run(const Node& r) {
        const Node* text = r.child("t");
        if (!text || text->text.empty()) return;
        size_t opened = 0;
        const auto enter = [&](const char* tag, std::vector<Attribute> attributes = {}) {
            out_.open(tag, std::move(attributes));
            ++opened;
        };
        if (const Node* props = r.child("rPr")) {
            if (const Node* link = props->child("hlinkClick")) {
                const auto relation = relations_.find(std::string(lastAttr(*link, "id")));
                if (relation != relations_.end() && relation->second.external) {
                    auto target = widen(relation->second.target);
                    if (isOpenableLink(target)) enter("a", {DomBuilder::attribute("href", std::move(target))});
                }
            }
            if (on(props->attr("b"))) enter("strong");
            if (on(props->attr("i"))) enter("em");
            if (const auto underline = props->attr("u"); !underline.empty() && !doc::iequals(underline, "none")) enter("u");
            if (doc::istarts(props->attr("strike"), "sng") || doc::istarts(props->attr("strike"), "dbl")) enter("del");
            if (const auto baseline = props->attr("baseline"); !baseline.empty() && baseline != "0")
                enter(baseline.front() == '-' ? "sub" : "sup");
        }
        out_.text(widen(text->text));
        while (opened--) out_.close();
    }
    void inlines(const Node& paragraph) {
        for (const Node& c : paragraph.children) {
            if (c.is("r") || c.is("fld")) run(c);
            else if (c.is("br")) out_.leaf("br");
        }
    }
    [[nodiscard]] static bool hasText(const Node& paragraph) {
        return std::ranges::any_of(paragraph.all("t", 256), [](const Node* t) {
            return t->text.find_first_not_of(" \t\r\n\v") != std::string::npos;
        });
    }
    // All the text of a shape on one line, for a heading.
    [[nodiscard]] static std::wstring oneLine(const Node& body) {
        std::string text;
        for (const Node& p : body.children) {
            if (!p.is("p")) continue;
            for (const Node* t : p.all("t", 256)) text += t->text;
            text += ' ';
        }
        return doc::tidy(text, 160);
    }
    void textBody(const Node& body, bool bulleted) {
        for (const Node& p : body.children) {
            if (!p.is("p") || !hasText(p)) continue;
            bool bullet = bulleted, numbered = false;
            int level = 0, start = 1;
            if (const Node* props = p.child("pPr")) {
                level = number(props->attr("lvl"), 0);
                if (props->child("buNone")) {
                    bullet = false;
                } else if (props->child("buChar")) {
                    bullet = true;
                } else if (const Node* automatic = props->child("buAutoNum")) {
                    bullet = numbered = true;
                    start = number(automatic->attr("startAt"), 1);
                }
            }
            if (bullet) {
                item(level, numbered, start);
                inlines(p);
            } else {
                closeLists();
                out_.open("p");
                inlines(p);
                out_.close();
            }
        }
        closeLists();
    }

    // ---- shapes -----------------------------------------------------------------------------------------------------
    // The placeholder type of a shape in lower case; "" for a content placeholder and "-" for a shape that is not one.
    [[nodiscard]] static std::string kindOf(const Node& shape) {
        const Node* placeholder = shape.find("ph");
        return placeholder ? doc::lower(placeholder->attr("type")) : std::string("-");
    }
    void shape(const Node& sp) {
        const auto kind = kindOf(sp);
        if (kind == "title" || kind == "ctrtitle" || kind == "dt" || kind == "ftr" || kind == "sldnum" || kind == "hdr" ||
            kind == "sldimg")
            return;
        if (const Node* body = sp.child("txBody")) textBody(*body, kind.empty() || kind == "body" || kind == "obj");
    }
    void picture(const Node& pic) {
        if (images_ >= kMaxImages) return;
        const Node* blip = pic.find("blip");
        if (!blip) return;
        const auto relation = relations_.find(std::string(lastAttr(*blip, "embed")));
        if (relation == relations_.end() || relation->second.external) return;
        const auto path = doc::joinPath(part_, relation->second.target);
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
        const Node* frame = pic.child("spPr");
        frame = frame ? frame->child("xfrm") : nullptr;
        if (const Node* extent = frame ? frame->child("ext") : nullptr) {
            double cx = static_cast<double>(doc::count(extent->attr("cx")).value_or(0)) / kEmuPerPixel;
            double cy = static_cast<double>(doc::count(extent->attr("cy")).value_or(0)) / kEmuPerPixel;
            if (cx >= 1 && cy >= 1 && cx < 40000 && cy < 40000) {
                if (cx > kMaxPictureWidth) {
                    cy *= kMaxPictureWidth / cx;
                    cx = kMaxPictureWidth;
                }
                attributes.push_back(DomBuilder::attribute("width", std::to_wstring(static_cast<int>(cx))));
                attributes.push_back(DomBuilder::attribute("height", std::to_wstring(std::max(1, static_cast<int>(cy)))));
            }
        }
        out_.open("p");
        out_.leaf("img", std::move(attributes));
        out_.close();
    }
    void table(const Node& tbl) {
        const Node* props = tbl.child("tblPr");
        const bool header = props && on(props->attr("firstRow"));
        out_.open("table", {DomBuilder::attribute("border", L"1"), DomBuilder::attribute("cellpadding", L"5")});
        bool first = true;
        for (const Node& row : tbl.children) {
            if (!row.is("tr")) continue;
            out_.open("tr");
            for (const Node& cell : row.children) {
                if (!cell.is("tc") || on(cell.attr("hMerge"))) continue;
                std::vector<Attribute> attributes;
                if (const int span = number(cell.attr("gridSpan"), 1); span > 1 && span < 64)
                    attributes.push_back(DomBuilder::attribute("colspan", std::to_wstring(span)));
                out_.open(header && first ? "th" : "td", std::move(attributes));
                if (const Node* body = cell.child("txBody")) {
                    bool firstLine = true;
                    for (const Node& p : body->children) {
                        if (!p.is("p") || !hasText(p)) continue;
                        if (!firstLine) out_.leaf("br");
                        firstLine = false;
                        inlines(p);
                    }
                }
                out_.close();
            }
            out_.close();
            first = false;
        }
        out_.close();
    }
    void shapes(const Node& parent, size_t depth) {
        if (depth > kMaxGroupDepth) return;
        for (const Node& c : parent.children) {
            if (c.is("sp")) {
                shape(c);
            } else if (c.is("pic")) {
                closeLists();
                picture(c);
            } else if (c.is("graphicFrame")) {
                if (const Node* tbl = c.find("tbl")) table(*tbl);
            } else if (c.is("grpSp")) {
                shapes(c, depth + 1);
            } else if (c.is("AlternateContent")) {
                if (const Node* choice = c.child("Choice")) shapes(*choice, depth + 1);
            }
        }
    }
    void notes() {
        std::string target;
        for (const auto& [id, relation] : relations_)
            if (relation.type == "notesSlide" && !relation.external) {
                target = relation.target;
                break;
            }
        if (target.empty()) return;
        const auto path = doc::joinPath(part_, target);
        const auto xml = path ? load(*path, kMaxSlideXml) : std::nullopt;
        if (!xml) return;
        part_ = *path;
        relations_ = relationsOf(package_, part_);
        std::vector<const Node*> paragraphs;
        for (const Node* sp : xml->all("sp", 64)) {
            if (kindOf(*sp) != "body") continue;
            if (const Node* body = sp->child("txBody"))
                for (const Node& p : body->children)
                    if (p.is("p") && hasText(p)) paragraphs.push_back(&p);
        }
        if (paragraphs.empty()) return;
        out_.open("blockquote");
        out_.open("p");
        out_.element("strong", language_.text(L"Notes"));
        out_.close();
        for (const Node* p : paragraphs) {
            out_.open("p");
            inlines(*p);
            out_.close();
        }
        out_.close();
    }

    void slide(const std::string& part, size_t index) {
        const auto xml = load(part, kMaxSlideXml);
        if (!xml) return;
        part_ = part;
        relations_ = relationsOf(package_, part);
        const Node* tree = xml->find("spTree");
        if (!tree) return;
        std::wstring title;
        for (const Node* sp : tree->all("sp", 512)) {
            const auto kind = kindOf(*sp);
            if (kind != "title" && kind != "ctrtitle") continue;
            if (const Node* body = sp->child("txBody")) title = oneLine(*body);
            if (!title.empty()) break;
        }
        if (firstTitle_.empty()) firstTitle_ = title;
        std::wstring heading(language_.text(L"Slide"));
        heading += L' ';
        heading += std::to_wstring(index);
        if (!title.empty()) {
            heading += L" \u2014 ";
            heading += title;
        }
        out_.element("h2", heading);
        shapes(*tree, 0);
        closeLists();
        notes();
    }
    // The picture Office saved of the first slide, shown above the outline.
    void cover() {
        for (const char* name : {"docProps/thumbnail.jpeg", "docProps/thumbnail.jpg", "docProps/thumbnail.png"}) {
            const auto bytes = package_.read(name, 2 * MiB);
            if (!bytes) continue;
            auto uri = pictureUri(name, *bytes);
            if (uri.empty()) continue;
            out_.open("p");
            out_.leaf("img", {DomBuilder::attribute("src", std::move(uri)), DomBuilder::attribute("alt", {})});
            out_.close();
            return;
        }
    }

public:
    Slides(const doc::Package& package, Language language) : package_(package), language_(language) {}

    Result<Outcome> convert() {
        const auto parts = slideParts();
        if (parts.empty()) return fail("The presentation has no slides", WINCODEC_ERR_BADIMAGE);
        cover();
        size_t index = 0;
        for (const auto& part : parts) {
            if (stopped_ || out_.full()) break;
            slide(part, ++index);
        }
        closeLists();
        Outcome outcome;
        outcome.slides = true;
        outcome.images = images_;
        outcome.meta = readMeta(package_);
        if (outcome.meta.slides.empty()) outcome.meta.slides = std::to_string(parts.size());
        outcome.thumbnail = readThumbnail(package_);
        std::wstring title = widen(outcome.meta.title);
        if (title.empty()) title = firstTitle_;
        outcome.tree = out_.finish(std::move(title));
        outcome.tree.truncated = outcome.tree.truncated || stopped_ || index < parts.size();
        return outcome;
    }
};
}

Result<Outcome> readSlides(const doc::Package& package, Language language) {
    return Slides(package, language).convert();
}
}
