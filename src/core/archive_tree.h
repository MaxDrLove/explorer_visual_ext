#pragma once
#include "core.h"
#include <map>

// Folder-tree model and renderer shared by every archive format. A format reader only has to fill a Listing
// (add() builds implicit folders) and hand it to renderPage()/renderThumbnail()/properties().
namespace eve::archive {
inline constexpr size_t maxEntries = 200000, maxNodes = 400000, maxDepth = 64;

struct Node {
    std::wstring name;
    bool folder{};
    uint64_t size{};
    std::map<std::wstring, std::unique_ptr<Node>> kids;
};
struct Row {
    const Node* node;
    size_t depth;
};
struct Listing {
    Node root;
    size_t files{}, folders{}, encrypted{}, nodes{};
    uint64_t bytes{};
    std::wstring format;    // short format name shown in the properties (for example "ZIP" or "7z")
    std::wstring note;      // one extra line under the summary (for example "Encrypted file names")
    mutable std::vector<Row> rows;   // full ordered listing, built on the first preview render
    mutable bool ordered{};
};

// Adds `path` ('/' or '\\' separated; "." and empty parts are dropped; deeper than maxDepth is folded into one name).
// Returns false when the node budget is exhausted.
[[nodiscard]] bool add(Listing& listing, std::wstring_view path, bool directory, uint64_t size, bool encrypted = false);
// UTF-8 when the bytes are valid UTF-8, otherwise `legacyCodePage`; controls and bidi overrides become '?'.
[[nodiscard]] std::wstring decodeName(std::string_view raw, UINT legacyCodePage = 437);
// "12 files | 3 folders | 1.5 MiB" plus the encrypted-entry count.
[[nodiscard]] std::wstring summary(const Listing& listing, Language language);
[[nodiscard]] Properties properties(const Document& doc, const Listing& listing);
// Top-level items of a release archive, with the extension badge, for Explorer thumbnails.
[[nodiscard]] Result<Bitmap> renderThumbnail(const Document& doc, const Listing& listing, UINT side);
// The whole tree, scrollable: `first` is the index of the first row.
[[nodiscard]] Result<PreviewPage> renderPage(const Document& doc, const Listing& listing, UINT side, size_t first);

// Parses once per Document; later renders (scrolling, thumbnail then preview) reuse the listing.
template<class Build>
[[nodiscard]] Result<std::shared_ptr<const Listing>> cached(const Document& doc, Build&& build) {
    if (doc.cache) return std::static_pointer_cast<Listing>(doc.cache);
    Result<Listing> built = build();
    if (!built) return std::unexpected(built.error());
    auto shared = std::make_shared<Listing>(std::move(*built));
    doc.cache = shared;
    return shared;
}
}
