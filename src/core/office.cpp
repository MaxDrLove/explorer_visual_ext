#include "doc_books.h"
#include "groups.h"
#include "office_model.h"
#include "rich_doc.h"
#include "tools.h"

// Word and PowerPoint packages (.docx .docm .dotx .dotm .pptx .pptm .potx .potm .ppsx .ppsm). The preview is the document
// or the deck as a reading view drawn by the rich viewer; the thumbnail is the picture Office saved in the package or, for
// a text document without one, the top of that reading view. Where Office itself is installed its previewer is left alone
// (see HandlerRegistry::takesOverPreview), so this is what Explorer shows on a PC without Office.
namespace eve {
namespace {
struct Kind {
    std::string_view extension;
    std::wstring_view name;
    bool slides;
};
constexpr Kind kKinds[]{
    {".docx", L"Word document", false},
    {".docm", L"Word document", false},
    {".dotx", L"Word template", false},
    {".dotm", L"Word template", false},
    {".pptx", L"PowerPoint presentation", true},
    {".pptm", L"PowerPoint presentation", true},
    {".ppsx", L"PowerPoint slide show", true},
    {".ppsm", L"PowerPoint slide show", true},
    {".potx", L"PowerPoint template", true},
    {".potm", L"PowerPoint template", true},
};

const Kind& kindOf(std::string_view extension) {
    const auto ext = doc::lower(extension);
    for (const auto& kind : kKinds)
        if (kind.extension == ext) return kind;
    return kKinds[0];
}

// What one document keeps besides the reading view, which the rich viewer holds in Document::cache.
struct Summary {
    office::Meta meta;
    wil::com_ptr<IWICBitmapSource> thumbnail;
    size_t images{};
    bool slides{};
};

template<class T, class Work>
Result<T> safely(Work&& work) noexcept try {
    return work();
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported document", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Document is too complex", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Invalid or unsupported document", E_FAIL);
}

Result<std::shared_ptr<const Summary>> load(const Document& doc) {
    if (doc.content && doc.cache) return std::static_pointer_cast<const Summary>(doc.content);
    auto package = doc::Package::open(doc.stream);
    if (!package) return std::unexpected(package.error());
    const auto word = office::isWord(*package);
    if (!word) return std::unexpected(word.error());
    if (*word == kindOf(doc.extension).slides) return fail("Content does not match extension", WINCODEC_ERR_BADIMAGE);
    auto outcome = *word ? office::readWord(*package) : office::readSlides(*package, doc.language);
    if (!outcome) return std::unexpected(outcome.error());
    auto summary = std::make_shared<Summary>();
    summary->meta = std::move(outcome->meta);
    summary->thumbnail = std::move(outcome->thumbnail);
    summary->images = outcome->images;
    summary->slides = outcome->slides;
    doc.cache = rich::documentCache(std::move(outcome->tree), true);
    doc.content = summary;
    return summary;
}

void addCount(doc::Card& card, std::wstring_view label, std::string_view digits) {
    if (const auto n = doc::count(digits); n && *n) card.add(label, std::to_wstring(*n));
}

doc::Card cardOf(const Document& doc, const Summary& summary) {
    const auto& meta = summary.meta;
    const auto& kind = kindOf(doc.extension);
    doc::Card card;
    card.title = doc::tidy(meta.title, 160);
    card.heading = doc::tr(doc, kind.name);
    card.add(L"Author", meta.author, 120);
    card.add(L"Subject", meta.subject, 160);
    card.add(L"Keywords", meta.keywords, 160);
    card.add(L"Description", meta.description, 300);
    if (summary.slides) {
        addCount(card, L"Slides", meta.slides);
    } else {
        addCount(card, L"Pages", meta.pages);
        addCount(card, L"Words", meta.words);
    }
    if (!meta.created.empty()) card.add(L"Created", doc::dateText(meta.created, true));
    if (!meta.modified.empty()) card.add(L"Modified", doc::dateText(meta.modified, true));
    card.add(L"Last modified by", meta.modifiedBy, 120);
    if (!summary.slides) addCount(card, L"Characters", meta.characters);
    if (summary.images) card.add(L"Images", std::to_wstring(summary.images));
    card.add(L"Application", meta.application, 80);
    card.add(L"Company", meta.company, 80);
    // Only the macro-enabled types end in "m"; the preview never runs them.
    if (kind.extension.back() == 'm') card.add(L"Note", doc::tr(doc, L"Contains macros"));
    card.summary = doc::summary(card.title, doc::tidy(meta.author, 120), card.heading);
    card.picture = summary.thumbnail;
    card.art = {.kind = summary.slides ? doc::Artwork::Kind::slides : doc::Artwork::Kind::text,
                .title = card.title.empty() ? iconLabel(doc.extension) : card.title,
                .subtitle = doc::tidy(meta.author, 60)};
    return card;
}

class OfficeDocumentHandler final : public IFormatHandler {
    [[nodiscard]] std::string_view name() const noexcept override { return "OfficeDocumentHandler"; }
    [[nodiscard]] std::span<const std::string_view> extensions() const noexcept override { return groups::officeDocument; }
    [[nodiscard]] bool range_read() const noexcept override { return true; }
    [[nodiscard]] bool probe(std::string_view, Bytes prefix) const override try {
        return doc::zipSignature(prefix);
    } catch (...) {
        return false;
    }
    [[nodiscard]] Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        return safely<Bitmap>([&]() -> Result<Bitmap> {
            auto summary = load(doc);
            if (!summary) return std::unexpected(summary.error());
            // A text document Office saved no picture of is drawn from its reading view.
            if (!(*summary)->thumbnail && !(*summary)->slides) return richDocument().render_thumbnail(doc, side);
            return doc::render(doc, side, false, cardOf(doc, **summary));
        });
    }
    [[nodiscard]] Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        return safely<Bitmap>([&]() -> Result<Bitmap> {
            auto summary = load(doc);
            if (!summary) return std::unexpected(summary.error());
            return richDocument().render_preview(doc, side);
        });
    }
    [[nodiscard]] Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override {
        return safely<PreviewPage>([&]() -> Result<PreviewPage> {
            auto summary = load(doc);
            if (!summary) return std::unexpected(summary.error());
            return richDocument().render_preview_page(doc, side, first);
        });
    }
    [[nodiscard]] Result<Properties> read_properties(const Document& doc) const override {
        return safely<Properties>([&]() -> Result<Properties> {
            auto summary = load(doc);
            if (!summary) return std::unexpected(summary.error());
            return doc::properties(doc, cardOf(doc, **summary));
        });
    }
    [[nodiscard]] Result<std::wstring> extract_text(const Document& doc) const override {
        return safely<std::wstring>([&]() -> Result<std::wstring> {
            auto summary = load(doc);
            if (!summary) return std::unexpected(summary.error());
            return richDocument().extract_text(doc);
        });
    }
};
}
const IFormatHandler& officeDocument() {
    static const OfficeDocumentHandler handler;
    return handler;
}
}
