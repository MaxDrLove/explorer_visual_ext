#pragma once
#include "core.h"
#include <optional>

// Helpers of the RTF reader (rich_rtf.cpp) that know nothing about the document structure: code pages, symbol fonts,
// list numbers, base64 and picture bytes.
namespace eve::rich::rtf {
inline constexpr int kSymbolPage = -1;   // the "code page" of a symbol font: its bytes are glyph numbers, not characters

// Windows code page announced by a \fcharset value. ANSI is 1252 whatever \ansicpg says, as RichEdit and Word read it.
// 0 when the document's \ansicpg applies (no \fcharset, or one without a code page); kSymbolPage for symbols.
[[nodiscard]] int charsetCodePage(int charset) noexcept;
[[nodiscard]] bool knownCodePage(int codePage) noexcept;   // installed, so MultiByteToWideChar can use it

// Converts bytes of one code page into text. The lead byte of a double-byte page and an unfinished UTF-8 sequence are
// held until the rest arrives, so the two bytes of a pair may come in separate calls.
class ByteDecoder {
public:
    void feed(int codePage, uint8_t byte, std::wstring& out);
    [[nodiscard]] bool pending() const noexcept { return need_ != 0; }
    void drop() noexcept { need_ = 0; }   // an unfinished sequence is abandoned
private:
    struct Table {
        int codePage{};
        std::array<wchar_t, 256> map{};
    };
    const Table& table(int codePage);
    std::vector<std::unique_ptr<Table>> tables_;
    int heldPage_{};
    uint8_t need_{};
    uint8_t lead_{};
    uint32_t code_{};
    uint32_t least_{};
};

enum class SymbolFont : uint8_t { none, symbol, wingdings, other };
[[nodiscard]] SymbolFont symbolFontOf(std::wstring_view name, int charset) noexcept;
// Text of glyph `glyph` (0x20-0xFF) of a symbol font: a real Unicode character where one exists (bullets, Greek), else
// the private-use code point U+F000 + glyph that the font itself draws. 0 for a control code.
[[nodiscard]] wchar_t symbolGlyph(SymbolFont font, uint8_t glyph) noexcept;
// The same for a private-use character U+F020-U+F0FF that arrives as text (\u-3913 in a list template).
[[nodiscard]] wchar_t symbolPrivate(wchar_t c) noexcept;

// Number of a list item in the style of \levelnfc ("1", "iv", "C", "07" ...); value >= 1.
[[nodiscard]] std::wstring listNumber(int format, int value);

// base64 of `data`, appended to `out`.
void appendBase64(std::wstring& out, std::span<const uint8_t> data);

struct ImageSize {
    uint32_t width{};
    uint32_t height{};
};
[[nodiscard]] std::optional<ImageSize> pngSize(std::span<const uint8_t> data) noexcept;
[[nodiscard]] std::optional<ImageSize> jpegSize(std::span<const uint8_t> data) noexcept;
// A device-independent bitmap (BITMAPINFOHEADER, palette, pixels) as the bytes of a .bmp file. Nothing when the header is
// not a plausible DIB (size, planes, depth, compression) or the pixels are missing.
[[nodiscard]] std::optional<std::vector<uint8_t>> dibToBmp(std::span<const uint8_t> dib, ImageSize& size);
}
