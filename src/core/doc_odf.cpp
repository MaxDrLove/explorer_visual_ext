#include "doc_books.h"

#if ENABLE_EBOOK
namespace eve::doc {
namespace {
using Kind = Artwork::Kind;
constexpr std::string_view odfMime = "application/vnd.oasis.opendocument.";

Kind kindOfMime(std::string_view mime) {
    if (!istarts(mime, odfMime)) return Kind::none;
    const auto type = mime.substr(odfMime.size());
    if (istarts(type, "text")) return Kind::text;
    if (istarts(type, "spreadsheet")) return Kind::sheet;
    if (istarts(type, "presentation")) return Kind::slides;
    if (istarts(type, "graphics")) return Kind::drawing;
    return Kind::none;
}
Kind kindOfExtension(std::string_view extension) {
    const auto ext = lower(extension);
    if (ext == ".ods" || ext == ".ots") return Kind::sheet;
    if (ext == ".odp" || ext == ".otp") return Kind::slides;
    if (ext == ".odg" || ext == ".otg") return Kind::drawing;
    return Kind::text;
}
std::wstring_view kindName(Kind kind) {
    switch (kind) {
    case Kind::sheet: return L"OpenDocument Spreadsheet";
    case Kind::slides: return L"OpenDocument Presentation";
    case Kind::drawing: return L"OpenDocument Drawing";
    default: return L"OpenDocument Text";
    }
}

struct Statistic {
    std::string_view attribute;
    std::wstring_view label;
};
std::span<const Statistic> statistics(Kind kind) {
    static constexpr Statistic text[]{{"page-count", L"Pages"}, {"word-count", L"Words"},
        {"character-count", L"Characters"}, {"paragraph-count", L"Paragraphs"}, {"table-count", L"Tables"},
        {"image-count", L"Images"}, {"object-count", L"Objects"}};
    static constexpr Statistic sheet[]{{"table-count", L"Sheets"}, {"cell-count", L"Cells"},
        {"object-count", L"Objects"}, {"image-count", L"Images"}};
    static constexpr Statistic slides[]{{"page-count", L"Slides"}, {"image-count", L"Images"},
        {"object-count", L"Objects"}};
    static constexpr Statistic drawing[]{{"page-count", L"Pages"}, {"object-count", L"Objects"},
        {"image-count", L"Images"}};
    switch (kind) {
    case Kind::sheet: return sheet;
    case Kind::slides: return slides;
    case Kind::drawing: return drawing;
    default: return text;
    }
}

std::string textOf(const Node& parent, std::string_view name) {
    const Node* node = parent.child(name);
    return node ? node->content() : std::string();
}

wil::com_ptr<IWICBitmapSource> thumbnail(const Package& package) {
    std::vector<std::string> candidates{"Thumbnails/thumbnail.png", "Thumbnails/thumbnail.jpg",
                                        "Thumbnails/thumbnail.jpeg"};
    for (const auto& entry : package.entries()) {
        if (candidates.size() >= 8) break;
        if (!entry.directory && istarts(entry.name, "Thumbnails/") && entry.name.size() > 11) candidates.push_back(entry.name);
    }
    return firstPicture(package, candidates);
}

bool encrypted(const Package& package) {
    const auto manifest = readXml(package, "META-INF/manifest.xml", 4 * MiB);
    return manifest && manifest->find("encryption-data");
}
}

bool odfProbe(Bytes prefix) {
    const auto first = firstEntry(prefix);
    if (!first) return false;
    // A flat ZIP may not start with `mimetype`; those are checked when the package is read.
    if (first->name != "mimetype" || !first->text) return true;
    return istarts(trim(*first->text), odfMime);
}

Result<Card> readOdf(const Document& doc) {
    return guarded([&]() -> Result<Card> {
        auto opened = Package::open(doc.stream);
        if (!opened) return std::unexpected(opened.error());
        const Package& package = *opened;
        std::string mime;
        if (auto bytes = package.read("mimetype", 512)) mime = std::string(trim(chars(*bytes)));
        Kind kind = kindOfMime(mime);
        if (mime.empty() ? !package.find("content.xml") && !package.find("meta.xml") : !istarts(mime, odfMime))
            return fail("Content does not match extension");
        if (kind == Kind::none) kind = kindOfExtension(doc.extension);

        Card card;
        std::string title, author, modifiedBy, subject, description, generator, language, created, modified;
        std::string keywords, version;
        const Node* stats = nullptr;
        const auto meta = readXml(package, "meta.xml");
        if (meta) {
            if (const Node* root = meta->find("document-meta")) version = std::string(root->attr("version"));
            const Node* m = meta->find("meta");
            if (!m) m = &*meta;
            title = textOf(*m, "title");
            subject = textOf(*m, "subject");
            description = textOf(*m, "description");
            author = textOf(*m, "initial-creator");
            modifiedBy = textOf(*m, "creator");
            if (author.empty()) std::swap(author, modifiedBy);
            if (modifiedBy == author) modifiedBy.clear();
            created = textOf(*m, "creation-date");
            modified = textOf(*m, "date");
            generator = textOf(*m, "generator");
            generator.resize(std::min(generator.size(), generator.find('$')));
            language = textOf(*m, "language");
            for (const Node* keyword : m->all("keyword", 16)) {
                if (!keywords.empty()) keywords += ", ";
                keywords += keyword->content();
            }
            stats = m->child("document-statistic");
        }

        card.title = tidy(title, 160);
        card.heading = tr(doc, kindName(kind));
        card.add(L"Author", author, 120);
        card.add(L"Subject", subject, 160);
        card.add(L"Keywords", keywords, 160);
        card.add(L"Description", description, 300);
        // The first two counts lead; the dates come before the finer counts so a short card still shows them.
        const auto counts = statistics(kind);
        const auto addCounts = [&](std::span<const Statistic> part) {
            if (!stats) return;
            for (const auto& [attribute, label] : part) {
                const auto value = count(stats->attr(attribute));
                if (value && *value) card.add(label, whole(*value));
            }
        };
        addCounts(counts.first(2));
        if (!created.empty()) card.add(L"Created", dateText(created, true));
        if (!modified.empty()) card.add(L"Modified", dateText(modified, true));
        card.add(L"Last modified by", modifiedBy, 120);
        addCounts(counts.subspan(2));
        card.add(L"Language", language, 40);
        card.add(L"Format", tr(doc, kindName(kind)) + (version.empty() ? L"" : L" " + tidy(version, 12)));
        card.add(L"Generator", generator, 80);
        if (encrypted(package)) card.add(L"Note", tr(doc, L"Password protected"));
        card.summary = summary(card.title, tidy(author, 120), tr(doc, kindName(kind)));
        card.picture = thumbnail(package);
        card.art = {kind, card.title.empty() ? iconLabel(doc.extension) : card.title, tidy(author, 60), 0, 0};
        return card;
    });
}
}
#endif
