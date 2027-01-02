#include "doc_books.h"
#include "groups.h"

// Owner: documents agent. E-books and OpenDocument files: cover or embedded thumbnail plus metadata.
#if ENABLE_EBOOK
namespace eve {
namespace {
enum class Family { epub, fb2, mobi, djvu, odf };

std::optional<Family> familyOf(std::string_view extension) {
    const auto ext = doc::lower(extension);
    if (ext == ".epub") return Family::epub;
    if (ext == ".fb2") return Family::fb2;
    if (ext == ".mobi" || ext == ".prc" || ext == ".azw" || ext == ".azw3") return Family::mobi;
    if (ext == ".djvu" || ext == ".djv") return Family::djvu;
    if (ext == ".odt" || ext == ".ods" || ext == ".odp" || ext == ".odg") return Family::odf;
    return std::nullopt;
}

Result<doc::Card> read(const Document& d) {
    switch (familyOf(d.extension).value_or(Family::odf)) {
    case Family::epub: return doc::readEpub(d);
    case Family::fb2: return doc::readFb2(d);
    case Family::mobi: return doc::readMobi(d);
    case Family::djvu: return doc::readDjvu(d);
    default: return doc::readOdf(d);
    }
}

class BookDocumentHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "BookDocumentHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::bookDocument; }
    bool probe(std::string_view ext, Bytes prefix) const override try {
        switch (familyOf(ext).value_or(Family::odf)) {
        case Family::epub: return doc::epubProbe(prefix);
        case Family::fb2: return doc::fb2Probe(prefix);
        case Family::mobi: return doc::mobiProbe(prefix);
        case Family::djvu: return doc::djvuProbe(prefix);
        default: return doc::odfProbe(prefix);
        }
    } catch (...) {
        return false;
    }
    Result<std::shared_ptr<const doc::Card>> card(const Document& d) const {
        return doc::cachedCard(d, [&] { return read(d); });
    }
    Result<Bitmap> render_thumbnail(const Document& d, UINT side) const override {
        auto c = card(d);
        if (!c) return std::unexpected(c.error());
        return doc::render(d, side, false, **c);
    }
    Result<Bitmap> render_preview(const Document& d, UINT side) const override {
        auto c = card(d);
        if (!c) return std::unexpected(c.error());
        return doc::render(d, side, true, **c);
    }
    Result<Properties> read_properties(const Document& d) const override {
        auto c = card(d);
        if (!c) return std::unexpected(c.error());
        return doc::properties(d, **c);
    }
    // OpenDocument files show their content; a file whose content cannot be read keeps the card of its metadata.
    Result<PreviewPage> render_preview_page(const Document& d, UINT side, size_t first) const override {
        if (familyOf(d.extension).value_or(Family::odf) == Family::odf)
            if (auto page = doc::odfPage(d, side, first); page && *page) return std::move(*page);
        return IFormatHandler::render_preview_page(d, side, first);
    }
    Result<std::wstring> extract_text(const Document& d) const override {
        if (familyOf(d.extension).value_or(Family::odf) != Family::odf) return IFormatHandler::extract_text(d);
        return doc::odfPlainText(d);
    }
};
}
const IFormatHandler& bookDocument() { static BookDocumentHandler h; return h; }
}
#endif
