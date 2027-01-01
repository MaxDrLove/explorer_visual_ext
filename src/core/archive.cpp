#include "arc_formats.h"

namespace eve {
namespace {
enum class Kind { none, zip, tar, gzip, cab, disc, lzh };

// Which reader a file goes to, decided from its extension and the leading bytes.
Kind classify(std::string_view ext, Bytes prefix) noexcept {
    if (ext == ".tar"sv) return arc::looksLikeGzip(prefix) ? Kind::gzip : arc::looksLikeTar(prefix) ? Kind::tar : Kind::none;
    if (ext == ".gz"sv || ext == ".tgz"sv) return arc::looksLikeGzip(prefix) ? Kind::gzip : Kind::none;
    if (ext == ".cab"sv) return arc::looksLikeCab(prefix) ? Kind::cab : Kind::none;
    if (ext == ".iso"sv) return arc::looksLikeDisc(prefix) ? Kind::disc : Kind::none;
    if (ext == ".lzh"sv || ext == ".lha"sv) return arc::looksLikeLzh(prefix) ? Kind::lzh : Kind::none;
    return arc::looksLikeZip(prefix) ? Kind::zip : Kind::none;
}

Result<archive::Listing> build(const Document& doc) try {
    archive::Listing listing;
    Result<void> done;
    switch (classify(doc.extension, doc.data)) {
    case Kind::zip: done = arc::listZip(listing, doc.stream, doc.language); break;
    case Kind::tar: done = arc::listTarFile(listing, *doc.stream, doc.language); break;
    case Kind::gzip: done = arc::listGzip(listing, *doc.stream, doc.language); break;
    case Kind::cab: done = arc::listCab(listing, *doc.stream, doc.language); break;
    case Kind::disc: done = arc::listDisc(listing, *doc.stream, doc.language); break;
    case Kind::lzh: done = arc::listLzh(listing, *doc.stream, doc.language); break;
    case Kind::none: return fail("Content does not match extension");
    }
    if (!done) return std::unexpected(done.error());
    return listing;
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported archive", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Invalid or unsupported archive");
}
Result<std::shared_ptr<const archive::Listing>> listing(const Document& doc) {
    return archive::cached(doc, [&] { return build(doc); });
}

// Archives are read through ranged reads (central directory, headers, directory records) and never extracted.
class ArchiveListHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "ArchiveListHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override {
        // .zip is native but gets a folder listing in the preview pane; the ZIP-based containers are not browsed by
        // Windows 11 at all, and neither are the tar, gzip, cabinet, disc image and LZH archives.
        static constexpr std::string_view list[]{".zip",".jar",".war",".ear",".apk",".aab",".xapk",".ipa",".xpi",
            ".vsix",".nupkg",".snupkg",".whl",".egg",".zipx",".kmz",".appx",".msix",".appxbundle",".msixbundle",".love",
            ".tar",".gz",".tgz",".cab",".iso",".lzh",".lha"};
        return list;
    }
    bool probe(std::string_view ext, Bytes data) const override { return classify(ext, data) != Kind::none; }
    Result<Bitmap> render_thumbnail(const Document& d, UINT side) const override {
        auto list = listing(d);
        if (!list) return std::unexpected(list.error());
        return archive::renderThumbnail(d, **list, side);
    }
    Result<PreviewPage> render_preview_page(const Document& d, UINT side, size_t first) const override {
        auto list = listing(d);
        if (!list) return std::unexpected(list.error());
        return archive::renderPage(d, **list, side, first);
    }
    Result<Bitmap> render_preview(const Document& d, UINT side) const override {
        auto page = render_preview_page(d, side, 0);
        if (!page) return std::unexpected(page.error());
        return std::move(page->bitmap);
    }
    Result<Properties> read_properties(const Document& d) const override {
        auto list = listing(d);
        if (!list) return std::unexpected(list.error());
        return archive::properties(d, **list);
    }
};
}
const IFormatHandler& archiveList() { static ArchiveListHandler h; return h; }
}
