#include "doc_books.h"

#if ENABLE_EBOOK
#include <set>

namespace eve::doc {
namespace {
constexpr size_t maxMarkup = MiB, maxDecodes = 4, maxPages = 3, maxItems = 100000;

struct Item {
    std::string id, href, type, properties;
};

bool hasToken(std::string_view list, std::string_view token) {
    for (size_t pos = 0; pos < list.size();) {
        const auto end = std::min(list.find_first_of(" \t\r\n", pos), list.size());
        if (iequals(list.substr(pos, end - pos), token)) return true;
        pos = end + 1;
    }
    return false;
}
bool imageType(std::string_view type) { return istarts(type, "image/") && !icontains(type, "svg"); }
bool markupType(std::string_view type) { return icontains(type, "xhtml") || icontains(type, "html"); }
bool imageName(std::string_view name) {
    const auto dot = name.rfind('.');
    if (dot == name.npos) return false;
    const auto ext = lower(name.substr(dot));
    return ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".gif" || ext == ".bmp" || ext == ".webp" ||
           ext == ".tif" || ext == ".tiff";
}

std::string firstImageReference(const Node& node, size_t depth = 0) {
    if (depth > 64) return {};
    for (const auto& child : node.children) {
        if (child.is("img") && !child.attr("src").empty()) return std::string(child.attr("src"));
        if (child.is("image") && !child.attr("href").empty()) return std::string(child.attr("href"));
        if (auto deeper = firstImageReference(child, depth + 1); !deeper.empty()) return deeper;
    }
    return {};
}

// Looks for the cover in the order a reader would, decoding at most a few pictures.
class CoverFinder {
public:
    explicit CoverFinder(const Package& package) : package_(package) {}
    wil::com_ptr<IWICBitmapSource> image(std::string_view from, std::string_view href) {
        if (decodes_ >= maxDecodes) return nullptr;
        const auto* entry = resolveHref(package_, from, href);
        if (!entry || !tried_.insert(entry).second) return nullptr;
        ++decodes_;
        auto bytes = package_.extract(*entry, maxEncodedImage);
        if (!bytes) return nullptr;
        auto picture = decodeImage(*bytes);
        return picture ? *picture : nullptr;
    }
    // A cover page: the first picture it shows.
    wil::com_ptr<IWICBitmapSource> page(std::string_view from, std::string_view href) {
        std::string resolved;
        const auto* entry = resolveHref(package_, from, href, &resolved);
        if (!entry) return nullptr;
        if (imageName(resolved)) return image(from, href);
        if (pages_ >= maxPages || !tried_.insert(entry).second) return nullptr;
        ++pages_;
        auto bytes = package_.extract(*entry, maxMarkup);
        if (!bytes) return nullptr;
        const auto reference = firstImageReference(parseXml(utf8Text(*bytes), true));
        return reference.empty() ? nullptr : image(resolved, reference);
    }
private:
    const Package& package_;
    std::set<const ZipArchive::Entry*> tried_;
    size_t decodes_{}, pages_{};
};

wil::com_ptr<IWICBitmapSource> findCover(const Package& package, const std::string& opf, const Node& root,
                                         std::span<const Item> items, std::string_view coverId) {
    CoverFinder finder(package);
    for (const auto& item : items)
        if (hasToken(item.properties, "cover-image"))
            if (auto picture = finder.image(opf, item.href)) return picture;
    if (!coverId.empty()) {
        for (const auto& item : items) {
            if (item.id != coverId) continue;
            auto picture = imageType(item.type) || imageName(item.href) ? finder.image(opf, item.href)
                                                                        : finder.page(opf, item.href);
            if (picture) return picture;
            break;
        }
    }
    if (const Node* guide = root.child("guide")) {
        for (const auto& reference : guide->children) {
            const auto type = reference.attr("type");
            if (reference.is("reference") && (iequals(type, "cover") || iequals(type, "other.cover")))
                if (auto picture = finder.page(opf, reference.attr("href"))) return picture;
        }
    }
    const auto named = [](const Item& item) { return icontains(item.id, "cover") || icontains(item.href, "cover"); };
    for (const auto& item : items)
        if (named(item) && (imageType(item.type) || imageName(item.href)))
            if (auto picture = finder.image(opf, item.href)) return picture;
    for (const auto& item : items)
        if (named(item) && markupType(item.type))
            if (auto picture = finder.page(opf, item.href)) return picture;
    for (const auto& item : items)
        if (imageType(item.type))
            if (auto picture = finder.image(opf, item.href)) return picture;
    return nullptr;
}

std::optional<std::string> packagePath(const Package& package, bool epubMime) {
    if (const auto container = readXml(package, "META-INF/container.xml", maxMarkup)) {
        std::string first;
        for (const Node* rootfile : container->all("rootfile", 16)) {
            const std::string path(rootfile->attr("full-path"));
            if (path.empty()) continue;
            if (iequals(rootfile->attr("media-type"), "application/oebps-package+xml")) return path;
            if (first.empty()) first = path;
        }
        if (!first.empty()) return first;
    }
    if (epubMime) {
        for (const auto& entry : package.entries())
            if (!entry.directory && lower(entry.name).ends_with(".opf")) return entry.name;
    }
    return std::nullopt;
}

enum class Protection { none, fonts, drm, unknown };
Protection protection(const Package& package) {
    if (package.find("META-INF/rights.xml") || package.find("META-INF/sinf.xml")) return Protection::drm;
    if (!package.find("META-INF/encryption.xml")) return Protection::none;
    const auto xml = readXml(package, "META-INF/encryption.xml", maxMarkup);
    if (!xml) return Protection::unknown;
    bool any = false;
    for (const Node* method : xml->all("EncryptionMethod", 4096)) {
        any = true;
        const auto algorithm = method->attr("Algorithm");
        // The IDPF and Adobe algorithms only scramble embedded fonts; anything else is real encryption.
        if (algorithm != "http://www.idpf.org/2008/embedding" && algorithm != "http://ns.adobe.com/pdf/enc#RC")
            return Protection::drm;
    }
    return any ? Protection::fonts : Protection::unknown;
}

std::string refined(std::span<const Node* const> metas, std::string_view id, std::string_view property) {
    if (id.empty()) return {};
    for (const Node* meta : metas) {
        auto target = std::string_view(meta->attr("refines"));
        if (target.starts_with('#')) target.remove_prefix(1);
        if (target == id && iequals(meta->attr("property"), property)) return meta->content();
    }
    return {};
}
// "2.0" -> "2"
std::string indexText(std::string_view raw) {
    raw = trim(raw);
    while (raw.ends_with(".0") || raw.ends_with(",0")) raw.remove_suffix(2);
    return std::string(raw.substr(0, 12));
}
std::string firstText(const Node& parent, std::string_view name) {
    for (const Node* node : parent.all(name, 64)) {
        if (auto text = node->content(); !text.empty()) return text;
    }
    return {};
}
}

bool epubProbe(Bytes prefix) {
    const auto first = firstEntry(prefix);
    if (!first) return false;
    if (first->name != "mimetype" || !first->text) return true;
    return iequals(trim(*first->text), "application/epub+zip");
}

Result<Card> readEpub(const Document& doc) {
    return guarded([&]() -> Result<Card> {
        auto opened = Package::open(doc.stream);
        if (!opened) return std::unexpected(opened.error());
        const Package& package = *opened;
        std::string mime;
        if (auto bytes = package.read("mimetype", 256)) mime = std::string(trim(chars(*bytes)));
        const bool epubMime = iequals(mime, "application/epub+zip");
        if (!mime.empty() && !epubMime) return fail("Content does not match extension");
        const auto declared = packagePath(package, epubMime);
        std::string opfPath;
        if (!declared || !resolveHref(package, "x", *declared, &opfPath)) return fail("Content does not match extension");
        const auto opf = readXml(package, opfPath, maxXml);
        const Node* root = opf ? opf->find("package") : nullptr;
        if (!root) return fail("Content does not match extension");

        const Node* metadata = root->child("metadata");
        const Node& meta = metadata ? *metadata : *root;
        const auto metas = meta.all("meta", 4096);

        const std::string title = firstText(meta, "title");
        std::vector<std::string> authors, everyone;
        for (const Node* creator : meta.all("creator", 64)) {
            auto name = creator->content();
            if (name.empty()) continue;
            auto role = std::string(creator->attr("role"));
            if (role.empty()) role = refined(metas, creator->attr("id"), "role");
            everyone.push_back(name);
            if (role.empty() || iequals(role, "aut")) authors.push_back(std::move(name));
        }
        if (authors.empty()) authors = everyone;
        std::string author;
        for (size_t i = 0; i < authors.size() && i < 6; ++i) author += (i ? ", " : "") + authors[i];
        if (authors.size() > 6) author += ", \xe2\x80\xa6";

        std::string date;
        for (const Node* node : meta.all("date", 16)) {
            const auto text = node->content();
            if (text.empty() || iequals(node->attr("event"), "modification")) continue;
            if (date.empty() || iequals(node->attr("event"), "publication")) date = text;
        }
        std::string subjects;
        for (const Node* subject : meta.all("subject", 8)) {
            if (const auto text = subject->content(); !text.empty()) subjects += (subjects.empty() ? "" : ", ") + text;
        }
        std::string identifier;
        for (const Node* node : meta.all("identifier", 16)) {
            const auto text = node->content();
            if (text.empty()) continue;
            if (identifier.empty() || (!root->attr("unique-identifier").empty() && node->attr("id") == root->attr("unique-identifier")))
                identifier = text;
        }

        std::string series, seriesIndex, coverId;
        bool fixed = false;
        for (const Node* m : metas) {
            const auto name = m->attr("name"), content = m->attr("content"), property = m->attr("property");
            if (name == "calibre:series") series = std::string(content);
            else if (name == "calibre:series_index") seriesIndex = indexText(content);
            else if (name == "cover") coverId = std::string(content);
            else if (name == "fixed-layout" && iequals(content, "true")) fixed = true;
            else if (iequals(property, "rendition:layout") && iequals(m->content(), "pre-paginated")) fixed = true;
            else if (property == "belongs-to-collection" && series.empty()) {
                const auto kind = refined(metas, m->attr("id"), "collection-type");
                if (kind.empty() || iequals(kind, "series")) {
                    series = m->content();
                    seriesIndex = indexText(refined(metas, m->attr("id"), "group-position"));
                }
            }
        }
        if (!series.empty() && !seriesIndex.empty()) series += " #" + seriesIndex;

        std::vector<Item> items;
        if (const Node* manifest = root->child("manifest")) {
            for (const auto& item : manifest->children) {
                if (!item.is("item") || items.size() >= maxItems) continue;
                items.push_back({std::string(item.attr("id")), std::string(item.attr("href")),
                                 std::string(item.attr("media-type")), std::string(item.attr("properties"))});
            }
        }
        size_t chapters = 0;
        if (const Node* spine = root->child("spine"))
            for (const auto& itemref : spine->children) chapters += itemref.is("itemref");

        Card card;
        card.title = tidy(title, 160);
        card.heading = tr(doc, L"E-book");
        card.add(L"Author", author, 160);
        card.add(L"Series", series, 120);
        switch (protection(package)) {
        case Protection::fonts: card.add(L"Note", tr(doc, L"Embedded fonts are obfuscated")); break;
        case Protection::drm: card.add(L"Note", tr(doc, L"DRM protected")); break;
        case Protection::unknown: card.add(L"Note", tr(doc, L"DRM / font obfuscation")); break;
        case Protection::none: break;
        }
        card.add(L"Publisher", firstText(meta, "publisher"), 120);
        if (!date.empty()) card.add(L"Published", dateText(date));
        card.add(L"Language", firstText(meta, "language"), 40);
        if (chapters) card.add(L"Chapters", whole(chapters));
        const auto version = root->attr("version");
        card.add(L"Format", version.empty() ? std::string("EPUB") : "EPUB " + std::string(version), 24);
        if (fixed) card.add(L"Layout", tr(doc, L"Fixed"));
        card.add(L"Identifier", identifier, 80);
        card.add(L"Subjects", subjects, 160);
        card.add(L"Description", plainText(firstText(meta, "description")), 300);
        card.picture = findCover(package, opfPath, *root, items, coverId);
        card.addPictureSize(L"Cover");
        const auto names = tidy(author, 80);
        card.summary = summary(card.title, tidy(author, 120), tr(doc, L"E-book"));
        card.art = {Artwork::Kind::book, card.title.empty() ? iconLabel(doc.extension) : card.title, names, 0, 0};
        return card;
    });
}
}
#endif
