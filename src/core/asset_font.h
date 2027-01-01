#pragma once
#include "core.h"

// Web font containers (WOFF 1.0, WOFF2) unpacked into a plain sfnt image (TrueType/OpenType) plus the metadata the
// handler reports. Every step is bounded: table counts, decoded sizes and the XML metadata have hard limits.
namespace eve::asset {
inline constexpr size_t fontLimit = 64 * MiB;   // largest sfnt image rebuilt from a web font
inline constexpr size_t metaLimit = MiB;        // largest WOFF extended-metadata XML that is decoded
inline constexpr uint32_t maxTables = 1024;

constexpr uint32_t tag(char a, char b, char c, char d) noexcept {
    return uint32_t(uint8_t(a)) << 24 | uint32_t(uint8_t(b)) << 16 | uint32_t(uint8_t(c)) << 8 | uint8_t(d);
}
// Big-endian read that yields 0 outside the data instead of throwing; callers validate ranges explicitly.
inline uint32_t peek(Bytes b, size_t i, size_t count) noexcept {
    if (i > b.size() || count > b.size() - i || count > 4) return 0;
    uint32_t n = 0;
    for (size_t j = 0; j < count; ++j) n = (n << 8) | std::to_integer<uint32_t>(b[i + j]);
    return n;
}

struct FontNames {
    // Strings of the sfnt `name` table, cleaned for display (no control or bidi characters, bounded length).
    std::wstring family, style, fullName, version, postscript, copyright, trademark, manufacturer, designer,
        description, license, licenseUrl, designerUrl, vendorUrl;
};
struct FontInfo {
    FontNames names;
    uint32_t glyphs{}, unitsPerEm{}, fonts{1};  // `fonts` > 1 for a collection (only the first font is described)
    bool cff{};                                 // PostScript outlines instead of TrueType glyf
    bool valid{};                               // the sfnt directory could be read
};
// WOFF extended metadata (XML): preferred-language text, already cleaned and bounded.
struct WebMeta {
    std::wstring vendor, vendorUrl, credits, description, license, licenseUrl, copyright, trademark, licensee;
};
struct Unpacked {
    Buffer sfnt;                // rebuilt TrueType/OpenType (or collection) image
    uint32_t flavor{};          // sfnt version tag of the original font
    uint16_t major{}, minor{};  // font version stored in the web font header
    Buffer metadata;            // decoded extended-metadata XML (empty when absent or damaged)
};
struct WebFont {
    enum class Kind { woff, woff2 } kind{};
    uint32_t flavor{};                  // sfnt version tag of the original font
    uint16_t major{}, minor{};          // font version stored in the web font header
    std::shared_ptr<const Buffer> sfnt; // rebuilt sfnt image; DirectWrite keeps a reference while it draws from it
    FontInfo info;
    WebMeta meta;
};

[[nodiscard]] bool hasWebFontSignature(Bytes data) noexcept;
[[nodiscard]] Result<Unpacked> unpackWoff(Bytes file);      // WOFF 1.0: in-house table inflate and sfnt rebuild
[[nodiscard]] Result<Unpacked> unpackWoff2(Bytes file);     // WOFF2: Google's reference decoder behind size guards
// Dispatches on the signature; `language` ("en", "fr") selects the preferred text of the extended metadata.
[[nodiscard]] Result<WebFont> loadWebFont(Bytes file, std::wstring_view language);
// Never throws; a damaged or foreign image yields `valid == false` with whatever could be read.
[[nodiscard]] FontInfo readFontInfo(Bytes sfnt) noexcept;
[[nodiscard]] WebMeta readWebMeta(Bytes xml, std::wstring_view language) noexcept;
// Structured-exception faults (access violations ...) absorbed inside the third-party WOFF2 decoder so far.
[[nodiscard]] uint32_t decoderFaults() noexcept;
}
