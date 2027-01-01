#pragma once
#include "card.h"
#include "tools.h"
#include <optional>
#include <unordered_map>

// Building blocks shared by the e-book / OpenDocument handler (document.cpp, doc_*.cpp) and the ZIP-image handler
// (zipimage.cpp): a forgiving XML reader, text and path helpers, a ZIP package view and the card that both handlers
// turn into thumbnails, previews and properties.
namespace eve::doc {

// ---- text ---------------------------------------------------------------------------------------------------------
[[nodiscard]] std::string lower(std::string_view s);
[[nodiscard]] std::string_view trim(std::string_view s) noexcept;
[[nodiscard]] bool iequals(std::string_view a, std::string_view b) noexcept;
[[nodiscard]] bool istarts(std::string_view s, std::string_view prefix) noexcept;
[[nodiscard]] bool icontains(std::string_view s, std::string_view needle) noexcept;
// Character references (&amp; &#39; &#x2019; and a few HTML names); a stray '&' stays literal.
[[nodiscard]] std::string unescape(std::string_view s);
// Display text: controls and bidirectional overrides dropped, whitespace collapsed, clipped with an ellipsis.
[[nodiscard]] std::wstring tidy(std::string_view utf8, size_t maxChars = 200);
// "<p>Hello <b>world</b></p>" -> "Hello world"; text without markup is only unescaped.
[[nodiscard]] std::string plainText(std::string_view markup);
// UTF-8/UTF-16 byte order marks and the encoding named by an XML declaration are honoured; the rest is UTF-8.
[[nodiscard]] std::string utf8Text(Bytes raw);
[[nodiscard]] std::string declaredEncoding(std::string_view head);
[[nodiscard]] std::string convertToUtf8(std::string_view bytes, UINT codePage);
[[nodiscard]] UINT codePageOf(std::string_view encodingName) noexcept;   // 0 = UTF-8 or unknown
[[nodiscard]] std::wstring dimensions(uint64_t width, uint64_t height);
[[nodiscard]] std::wstring decimal(double value, int digits, Language language);
// "2024-05-01T10:11:12Z" -> "2024-05-01" (plus " 10:11" with `withTime`); anything else is shown tidied.
[[nodiscard]] std::wstring dateText(std::string_view iso, bool withTime = false);
[[nodiscard]] std::optional<uint64_t> count(std::string_view digits) noexcept;   // plain decimal, no sign

// ---- markup -------------------------------------------------------------------------------------------------------
// Tolerates DOCTYPEs, undeclared entities, unbalanced tags and HTML void elements; names are local (prefix dropped).
struct Node {
    std::string name;
    std::vector<std::pair<std::string, std::string>> attributes;   // local name, unescaped value
    std::string text;                                              // own character data, unescaped
    size_t anchor{};                                               // length of the parent's text when this element opened
    std::vector<Node> children;
    [[nodiscard]] bool is(std::string_view local) const noexcept { return iequals(name, local); }
    [[nodiscard]] const std::string* attribute(std::string_view local) const noexcept;
    [[nodiscard]] std::string_view attr(std::string_view local) const noexcept;   // empty when absent
    [[nodiscard]] const Node* child(std::string_view local) const noexcept;
    [[nodiscard]] const Node* find(std::string_view local) const noexcept;        // depth-first descendant
    [[nodiscard]] std::vector<const Node*> all(std::string_view local, size_t limit = 4096) const;   // every descendant
    [[nodiscard]] std::string content() const;                                    // all descendant text, trimmed
};
// The returned node is a synthetic root whose children are the top-level elements.
[[nodiscard]] Node parseXml(std::string_view text, bool html = false);

// ---- paths --------------------------------------------------------------------------------------------------------
[[nodiscard]] std::string percentDecode(std::string_view s);
// Joins `href` onto the folder of `baseFile`, dropping ?query and #fragment and collapsing "." and "..". Nullopt for
// URLs, empty results and paths that climb out of the package. `decode` applies percent-decoding first.
[[nodiscard]] std::optional<std::string> joinPath(std::string_view baseFile, std::string_view href, bool decode = true);

// ---- ZIP containers -----------------------------------------------------------------------------------------------
// The first local file header of a ZIP held in a prefix: its name and (when it is complete) its text.
struct FirstEntry {
    std::string name;
    std::optional<std::string> text;   // stored or deflated content, when it fits in the prefix and is small
};
[[nodiscard]] bool zipSignature(Bytes prefix) noexcept;
[[nodiscard]] std::optional<FirstEntry> firstEntry(Bytes prefix);

class Package {
public:
    [[nodiscard]] static Result<Package> open(std::shared_ptr<IByteStream> stream);
    [[nodiscard]] std::span<const ZipArchive::Entry> entries() const noexcept { return zip_.entries(); }
    // Exact name first, then ASCII case-insensitive; '\' and a leading "./" or '/' are ignored.
    [[nodiscard]] const ZipArchive::Entry* find(std::string_view path) const;
    [[nodiscard]] Result<Buffer> read(std::string_view path, size_t limit) const;
    [[nodiscard]] Result<Buffer> extract(const ZipArchive::Entry& entry, size_t limit) const;
    [[nodiscard]] Result<wil::com_ptr<IWICBitmapSource>> picture(std::string_view path) const;
    [[nodiscard]] size_t filesUnder(std::string_view folder) const;
private:
    explicit Package(ZipArchive zip) : zip_(std::move(zip)) {}
    ZipArchive zip_;
    std::unordered_map<std::string, const ZipArchive::Entry*> exact_, folded_;
};
inline constexpr size_t maxXml = 8 * MiB, maxEncodedImage = 16 * MiB;
// Resolves an href found inside `baseFile`: percent-decoded first, then as written. `resolved` receives the path.
[[nodiscard]] const ZipArchive::Entry* resolveHref(const Package& package, std::string_view baseFile,
                                                   std::string_view href, std::string* resolved = nullptr);
// Reads an XML part, converts its encoding and parses it; nullopt when the entry is missing or unreadable.
[[nodiscard]] std::optional<Node> readXml(const Package& package, std::string_view path, size_t limit = maxXml);
// Tries the listed picture files in order (at most `attempts` decodes) and returns the first that decodes.
[[nodiscard]] wil::com_ptr<IWICBitmapSource> firstPicture(const Package& package, std::span<const std::string> paths,
                                                          size_t attempts = 3);

// ---- card ---------------------------------------------------------------------------------------------------------
struct Fact {
    std::wstring_view label;   // English key, translated when the card is rendered
    std::wstring value;
};
// What is drawn when the file carries no picture of its own.
struct Artwork {
    enum class Kind { none, book, scan, text, sheet, slides, drawing };
    Kind kind{Kind::none};
    std::wstring title, subtitle;
    UINT width{}, height{};   // `scan`: proportions of the page
};
struct Card {
    std::wstring title;     // the document's own title; empty when it has none
    std::wstring heading;   // preview headline for documents without a title
    std::wstring summary;   // Properties::comment
    std::vector<Fact> facts;
    wil::com_ptr<IWICBitmapSource> picture;   // decoded cover, thumbnail or composite
    Artwork art;
    UINT width{}, height{}, channels{};
    void add(std::wstring_view label, std::wstring value);   // empty values are skipped
    void add(std::wstring_view label, std::string_view utf8, size_t maxChars = 200);
    void addPictureSize(std::wstring_view label);             // the decoded picture's dimensions, when there is one
};
// "Title — Author", or `fallback` when the document names neither.
[[nodiscard]] std::wstring summary(std::wstring_view title, std::wstring_view author, std::wstring_view fallback);
// Thumbnail = the picture (or the generated artwork) with the file-type badge; preview = header, picture and rows.
[[nodiscard]] Result<Bitmap> render(const Document& doc, UINT side, bool preview, const Card& card);
[[nodiscard]] Properties properties(const Document& doc, const Card& card);
// A generated cover, page or kind glyph; never larger than 600 px.
[[nodiscard]] wil::com_ptr<IWICBitmapSource> drawArtwork(const Artwork& art);

// Parses once per Document; the thumbnail, the preview and the properties then share one card.
template<class Build>
[[nodiscard]] Result<std::shared_ptr<const Card>> cachedCard(const Document& doc, Build&& build) {
    if (doc.cache) return std::static_pointer_cast<Card>(doc.cache);
    Result<Card> built = build();
    if (!built) return std::unexpected(built.error());
    auto shared = std::make_shared<Card>(std::move(*built));
    doc.cache = shared;
    return shared;
}
// Runs `build` and turns every failure a malformed file can cause into an error value.
template<class Build>
[[nodiscard]] Result<Card> guarded(Build&& build) noexcept try {
    return build();
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported document", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Document is too complex", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Invalid or unsupported document", E_FAIL);
}
}
