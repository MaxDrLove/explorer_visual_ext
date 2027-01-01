#include "rich_dom.h"

// Placeholder handler, to be replaced by the real formatted renderer: for now .md/.markdown/.html/.htm show
// their source through the code viewer.
namespace eve {
namespace {
class RichDocumentHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "RichDocumentHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".md", ".markdown", ".html", ".htm"};
        return list;
    }
    bool probe(std::string_view extension, Bytes data) const override { return codeText().probe(extension, data); }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        return codeText().render_thumbnail(doc, side);
    }
    Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override {
        return codeText().render_preview_page(doc, side, first);
    }
    Result<Properties> read_properties(const Document& doc) const override { return codeText().read_properties(doc); }
};
}
const IFormatHandler& richDocument() { static RichDocumentHandler h; return h; }
}
