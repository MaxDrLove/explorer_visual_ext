#include "doc_books.h"
#include "odf_view.h"
#include "rich_doc.h"
#include "sheet_paint.h"

// What the Preview pane shows of an OpenDocument file: its content (a reading view, a grid or an outline) instead of the card
// of its metadata. The content is read once per document and kept in Document::content; Document::cache keeps the card.
#if ENABLE_EBOOK
namespace eve::doc {
namespace {
struct OdfView {
    std::shared_ptr<void> rich;                   // the reading view or the outline, as the rich viewer keeps it
    std::shared_ptr<const sheet::Workbook> book;  // the grid of a spreadsheet
};

enum class Content { none, text, sheet, slides };

Content contentOf(const Package& package, std::string_view extension) {
    constexpr std::string_view prefix = "application/vnd.oasis.opendocument.";
    std::string mime;
    if (auto bytes = package.read("mimetype", 512)) mime = std::string(trim(chars(*bytes)));
    if (istarts(mime, prefix)) {
        const std::string_view type = std::string_view(mime).substr(prefix.size());
        if (istarts(type, "text")) return Content::text;
        if (istarts(type, "spreadsheet")) return Content::sheet;
        if (istarts(type, "presentation")) return Content::slides;
        return Content::none;
    }
    const auto ext = lower(extension);
    if (ext == ".odt" || ext == ".ott" || ext == ".odm") return Content::text;
    if (ext == ".ods" || ext == ".ots") return Content::sheet;
    if (ext == ".odp" || ext == ".otp") return Content::slides;
    return Content::none;
}

Result<std::shared_ptr<const OdfView>> viewOf(const Document& doc) {
    if (doc.content) return std::static_pointer_cast<const OdfView>(doc.content);
    auto package = Package::open(doc.stream);
    if (!package) return std::unexpected(package.error());
    auto view = std::make_shared<OdfView>();
    switch (const Content content = contentOf(*package, doc.extension)) {
    case Content::text:
    case Content::slides: {
        auto tree = content == Content::text ? odfText(*package, doc.language) : odfSlides(*package, doc.language);
        if (!tree) return std::unexpected(tree.error());
        view->rich = rich::documentCache(std::move(*tree), true);
        break;
    }
    case Content::sheet: {
        auto book = odfSheets(*package);
        if (!book) return std::unexpected(book.error());
        view->book = std::move(*book);
        break;
    }
    default: return fail("This OpenDocument type has no content to show", WINCODEC_ERR_BADIMAGE);
    }
    doc.content = view;
    return view;
}

// The rich viewer reads the tree from Document::cache, which the handler keeps for its card: it gets a document of its own.
Document shadowOf(const Document& doc, const OdfView& view) {
    Document shadow{doc.extension, doc.stream, {}, doc.handler, doc.language};
    shadow.cache = view.rich;
    shadow.view = doc.view;
    return shadow;
}
}

std::optional<Result<PreviewPage>> odfPage(const Document& doc, UINT side, size_t first) {
    try {
        auto view = viewOf(doc);
        if (!view) return std::nullopt;
        if ((*view)->book) {
            const Viewport size = pageSize(doc, side);
            const float density = static_cast<float>(std::clamp<UINT>(doc.view.dpi, 96, 384)) / 96.f;
            return Result<PreviewPage>(sheet::paintPage(doc, *(*view)->book, size.width, size.height, density, first));
        }
        return richDocument().render_preview_page(shadowOf(doc, **view), side, first);
    } catch (const wil::ResultException& e) {
        return Result<PreviewPage>(fail("Cannot draw the document", e.GetErrorCode()));
    } catch (const std::bad_alloc&) {
        return Result<PreviewPage>(fail("Out of memory", E_OUTOFMEMORY));
    }
}

Result<std::wstring> odfPlainText(const Document& doc) {
    try {
        auto view = viewOf(doc);
        if (!view) return std::unexpected(view.error());
        if (!(*view)->rich) return fail("This preview has no text to copy", E_NOTIMPL);
        return richDocument().extract_text(shadowOf(doc, **view));
    } catch (const wil::ResultException& e) {
        return fail("Cannot read the document", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory", E_OUTOFMEMORY);
    }
}
}
#endif
