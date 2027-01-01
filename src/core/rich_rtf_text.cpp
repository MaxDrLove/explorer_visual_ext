#include "rich_rtf_text.h"
#include <cstring>

namespace eve::rich::rtf {
namespace {
constexpr wchar_t kReplacement = 0xFFFD;

bool doubleByte(int codePage) noexcept {
    return codePage == 932 || codePage == 936 || codePage == 949 || codePage == 950 || codePage == 1361;
}

void appendCode(std::wstring& out, uint32_t code) {
    if (code >= 0x10000) {
        code -= 0x10000;
        out.push_back(static_cast<wchar_t>(0xD800 + (code >> 10)));
        out.push_back(static_cast<wchar_t>(0xDC00 + (code & 0x3FF)));
    } else {
        out.push_back(static_cast<wchar_t>(code));
    }
}

wchar_t lowerAscii(wchar_t c) noexcept { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + 32) : c; }

bool sameName(std::wstring_view name, std::wstring_view lower) noexcept {
    if (name.size() != lower.size()) return false;
    for (size_t i = 0; i < name.size(); ++i)
        if (lowerAscii(name[i]) != lower[i]) return false;
    return true;
}

// Adobe Symbol, glyphs 0x20-0x7E: Greek letters and mathematical signs; the rest of the range is ASCII.
constexpr wchar_t kSymbolLow[95] = {
    L' ', L'!', 0x2200, L'#', 0x2203, L'%', L'&', 0x220B, L'(', L')', 0x2217, L'+', L',', 0x2212, L'.', L'/',
    L'0', L'1', L'2', L'3', L'4', L'5', L'6', L'7', L'8', L'9', L':', L';', L'<', L'=', L'>', L'?',
    0x2245, 0x0391, 0x0392, 0x03A7, 0x0394, 0x0395, 0x03A6, 0x0393, 0x0397, 0x0399, 0x03D1, 0x039A, 0x039B, 0x039C, 0x039D, 0x039F,
    0x03A0, 0x0398, 0x03A1, 0x03A3, 0x03A4, 0x03A5, 0x03C2, 0x03A9, 0x039E, 0x03A8, 0x0396, L'[', 0x2234, L']', 0x22A5, L'_',
    0x203E, 0x03B1, 0x03B2, 0x03C7, 0x03B4, 0x03B5, 0x03C6, 0x03B3, 0x03B7, 0x03B9, 0x03D5, 0x03BA, 0x03BB, 0x03BC, 0x03BD, 0x03BF,
    0x03C0, 0x03B8, 0x03C1, 0x03C3, 0x03C4, 0x03C5, 0x03D6, 0x03C9, 0x03BE, 0x03C8, 0x03B6, L'{', L'|', L'}', 0x223C,
};

wchar_t symbolHigh(uint8_t g) noexcept {
    switch (g) {
    case 0xA1: return 0x03D2; case 0xA2: return 0x2032; case 0xA3: return 0x2264; case 0xA4: return 0x2044;
    case 0xA5: return 0x221E; case 0xA6: return 0x0192; case 0xA7: return 0x2663; case 0xA8: return 0x2666;
    case 0xA9: return 0x2665; case 0xAA: return 0x2660; case 0xAB: return 0x2194; case 0xAC: return 0x2190;
    case 0xAD: return 0x2191; case 0xAE: return 0x2192; case 0xAF: return 0x2193; case 0xB0: return 0x00B0;
    case 0xB1: return 0x00B1; case 0xB2: return 0x2033; case 0xB3: return 0x2265; case 0xB4: return 0x00D7;
    case 0xB5: return 0x221D; case 0xB6: return 0x2202; case 0xB7: return 0x2022; case 0xB8: return 0x00F7;
    case 0xB9: return 0x2260; case 0xBA: return 0x2261; case 0xBB: return 0x2248; case 0xBC: return 0x2026;
    case 0xBF: return 0x21B5; case 0xC0: return 0x2135; case 0xC1: return 0x2111; case 0xC2: return 0x211C;
    case 0xC3: return 0x2118; case 0xC4: return 0x2297; case 0xC5: return 0x2295; case 0xC6: return 0x2205;
    case 0xC7: return 0x2229; case 0xC8: return 0x222A; case 0xC9: return 0x2283; case 0xCA: return 0x2287;
    case 0xCB: return 0x2284; case 0xCC: return 0x2282; case 0xCD: return 0x2286; case 0xCE: return 0x2208;
    case 0xCF: return 0x2209; case 0xD0: return 0x2220; case 0xD1: return 0x2207; case 0xD2: return 0x00AE;
    case 0xD3: return 0x00A9; case 0xD4: return 0x2122; case 0xD5: return 0x220F; case 0xD6: return 0x221A;
    case 0xD7: return 0x22C5; case 0xD8: return 0x00AC; case 0xD9: return 0x2227; case 0xDA: return 0x2228;
    case 0xDB: return 0x21D4; case 0xDC: return 0x21D0; case 0xDD: return 0x21D1; case 0xDE: return 0x21D2;
    case 0xDF: return 0x21D3; case 0xE0: return 0x25CA; case 0xE5: return 0x2211; case 0xF2: return 0x222B;
    default: return 0;
    }
}

// The Wingdings glyphs Word uses for bullets and check boxes.
wchar_t wingdings(uint8_t g) noexcept {
    switch (g) {
    case 0x6C: return 0x25CF; case 0x6E: return 0x25A0; case 0x6F: return 0x25A1; case 0x71: return 0x2751;
    case 0x76: return 0x2756; case 0x9F: return 0x2022; case 0xA7: return 0x25AA; case 0xA8: return 0x25FB;
    case 0xD8: return 0x27A2; case 0xFC: return 0x2713; case 0xFD: return 0x2612; case 0xFE: return 0x2611;
    default: return 0;
    }
}
}

int charsetCodePage(int charset) noexcept {
    switch (charset) {
    case 0: return 1252;
    case 2: return kSymbolPage;
    case 77: return 10000;
    case 128: return 932;
    case 129: return 949;
    case 130: return 1361;
    case 134: return 936;
    case 136: return 950;
    case 161: return 1253;
    case 162: return 1254;
    case 163: return 1258;
    case 177: return 1255;
    case 178: return 1256;
    case 186: return 1257;
    case 204: return 1251;
    case 222: return 874;
    case 238: return 1250;
    case 254:
    case 255: return 437;
    default: return 0;
    }
}

bool knownCodePage(int codePage) noexcept {
    return codePage == CP_UTF8 || (codePage > 0 && codePage < 65536 && IsValidCodePage(static_cast<UINT>(codePage)));
}

const ByteDecoder::Table& ByteDecoder::table(int codePage) {
    for (const auto& t : tables_)
        if (t->codePage == codePage) return *t;
    auto t = std::make_unique<Table>();
    t->codePage = codePage;
    for (int i = 0; i < 256; ++i) {
        const char c = static_cast<char>(i);
        wchar_t w = kReplacement;
        if (MultiByteToWideChar(static_cast<UINT>(codePage), 0, &c, 1, &w, 1) != 1) w = kReplacement;
        t->map[static_cast<size_t>(i)] = w;
    }
    tables_.push_back(std::move(t));
    return *tables_.back();
}

void ByteDecoder::feed(int codePage, uint8_t byte, std::wstring& out) {
    if (need_ && heldPage_ != codePage) {
        out.push_back(kReplacement);
        need_ = 0;
    }
    if (codePage == CP_UTF8) {
        if (need_) {
            if ((byte & 0xC0) == 0x80) {
                code_ = (code_ << 6) | (byte & 0x3Fu);
                if (--need_ == 0) {
                    const bool bad = code_ < least_ || code_ > 0x10FFFF || (code_ >= 0xD800 && code_ <= 0xDFFF);
                    if (bad) out.push_back(kReplacement); else appendCode(out, code_);
                }
                return;
            }
            out.push_back(kReplacement);   // the sequence was interrupted; this byte starts a new one
            need_ = 0;
        }
        if (byte < 0x80) {
            out.push_back(static_cast<wchar_t>(byte));
        } else if ((byte & 0xE0) == 0xC0) {
            need_ = 1; code_ = byte & 0x1Fu; least_ = 0x80; heldPage_ = codePage;
        } else if ((byte & 0xF0) == 0xE0) {
            need_ = 2; code_ = byte & 0x0Fu; least_ = 0x800; heldPage_ = codePage;
        } else if ((byte & 0xF8) == 0xF0) {
            need_ = 3; code_ = byte & 0x07u; least_ = 0x10000; heldPage_ = codePage;
        } else {
            out.push_back(kReplacement);
        }
        return;
    }
    if (doubleByte(codePage)) {
        if (need_) {
            need_ = 0;
            const char pair[2] = {static_cast<char>(lead_), static_cast<char>(byte)};
            wchar_t w[4]{};
            const int n = MultiByteToWideChar(static_cast<UINT>(codePage), MB_ERR_INVALID_CHARS, pair, 2, w, 4);
            if (n > 0) out.append(w, static_cast<size_t>(n)); else out.push_back(kReplacement);
            return;
        }
        if (IsDBCSLeadByteEx(static_cast<UINT>(codePage), byte)) {
            lead_ = byte; need_ = 1; heldPage_ = codePage;
            return;
        }
    }
    out.push_back(table(codePage).map[byte]);
}

SymbolFont symbolFontOf(std::wstring_view name, int charset) noexcept {
    if (charset == 77) return SymbolFont::none;   // a Mac font: its codes are Mac Roman, where 0xA5 is the bullet
    if (sameName(name, L"symbol")) return SymbolFont::symbol;
    if (sameName(name, L"wingdings")) return SymbolFont::wingdings;
    return charset == 2 ? SymbolFont::other : SymbolFont::none;
}

wchar_t symbolGlyph(SymbolFont font, uint8_t glyph) noexcept {
    if (glyph < 0x20) return 0;
    if (font == SymbolFont::symbol) {
        if (glyph <= 0x7E) return kSymbolLow[glyph - 0x20];
        if (const wchar_t w = symbolHigh(glyph)) return w;
    } else if (font == SymbolFont::wingdings) {
        if (const wchar_t w = wingdings(glyph)) return w;
    }
    return static_cast<wchar_t>(0xF000 + glyph);
}

wchar_t symbolPrivate(wchar_t c) noexcept {
    if (c < 0xF020 || c > 0xF0FF) return c;
    const auto glyph = static_cast<uint8_t>(c & 0xFF);
    if (glyph == 0xB7) return 0x2022;
    const wchar_t w = wingdings(glyph);
    return w ? w : c;
}

std::wstring listNumber(int format, int value) {
    const auto plain = [&] { return std::to_wstring(value); };
    switch (format) {
    case 1:
    case 2: {
        if (value < 1 || value > 3999) return plain();
        static constexpr std::pair<int, std::wstring_view> kRoman[] = {
            {1000, L"M"}, {900, L"CM"}, {500, L"D"}, {400, L"CD"}, {100, L"C"}, {90, L"XC"}, {50, L"L"},
            {40, L"XL"}, {10, L"X"}, {9, L"IX"}, {5, L"V"}, {4, L"IV"}, {1, L"I"}};
        std::wstring text;
        int rest = value;
        for (const auto& [amount, digits] : kRoman)
            while (rest >= amount) { text += digits; rest -= amount; }
        if (format == 2)
            for (auto& c : text) c = lowerAscii(c);
        return text;
    }
    case 3:
    case 4: {
        if (value < 1 || value > 26 * 40) return plain();
        // Word repeats the letter: 27 is "aa", 28 "bb".
        const wchar_t letter = static_cast<wchar_t>((format == 3 ? L'A' : L'a') + (value - 1) % 26);
        return std::wstring(static_cast<size_t>((value - 1) / 26 + 1), letter);
    }
    case 5: {
        const int tens = value % 100, ones = value % 10;
        const wchar_t* suffix = (tens >= 11 && tens <= 13) ? L"th" : ones == 1 ? L"st" : ones == 2 ? L"nd" : ones == 3 ? L"rd" : L"th";
        return plain() + suffix;
    }
    case 22:
        return value >= 0 && value < 10 ? L"0" + plain() : plain();
    case 255:
        return {};
    default:
        return plain();
    }
}

void appendBase64(std::wstring& out, std::span<const uint8_t> data) {
    static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    out.reserve(out.size() + (data.size() + 2) / 3 * 4);
    const auto put = [&](uint32_t index) { out.push_back(static_cast<wchar_t>(kAlphabet[index & 63])); };
    size_t i = 0;
    for (; i + 3 <= data.size(); i += 3) {
        const uint32_t v = (uint32_t(data[i]) << 16) | (uint32_t(data[i + 1]) << 8) | data[i + 2];
        put(v >> 18); put(v >> 12); put(v >> 6); put(v);
    }
    if (const size_t rest = data.size() - i; rest == 1) {
        const uint32_t v = uint32_t(data[i]) << 16;
        put(v >> 18); put(v >> 12); out += L"==";
    } else if (rest == 2) {
        const uint32_t v = (uint32_t(data[i]) << 16) | (uint32_t(data[i + 1]) << 8);
        put(v >> 18); put(v >> 12); put(v >> 6); out.push_back(L'=');
    }
}

std::optional<ImageSize> pngSize(std::span<const uint8_t> d) noexcept {
    static constexpr uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (d.size() < 33 || std::memcmp(d.data(), kSignature, 8) != 0 || std::memcmp(d.data() + 12, "IHDR", 4) != 0) return {};
    const auto be = [&](size_t o) { return (uint32_t(d[o]) << 24) | (uint32_t(d[o + 1]) << 16) | (uint32_t(d[o + 2]) << 8) | d[o + 3]; };
    if (be(8) != 13) return {};
    const ImageSize size{be(16), be(20)};
    if (!size.width || !size.height || size.width > 16384 || size.height > 16384 ||
        uint64_t(size.width) * size.height > maxPixels) return {};
    return size;
}

std::optional<ImageSize> jpegSize(std::span<const uint8_t> d) noexcept {
    if (d.size() < 4 || d[0] != 0xFF || d[1] != 0xD8) return {};
    size_t i = 2;
    for (int guard = 0; guard < 4096 && i + 4 <= d.size(); ++guard) {
        if (d[i] != 0xFF) { ++i; continue; }
        while (i < d.size() && d[i] == 0xFF) ++i;
        if (i + 2 > d.size()) break;
        const uint8_t marker = d[i++];
        if (marker == 0x00 || marker == 0x01 || marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7)) continue;
        if (marker == 0xD9 || marker == 0xDA) return {};   // the image ended or its data began before any frame header
        const size_t length = (size_t(d[i]) << 8) | d[i + 1];
        if (length < 2) return {};
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            if (i + 7 > d.size()) return {};
            const ImageSize size{(uint32_t(d[i + 5]) << 8) | d[i + 6], (uint32_t(d[i + 3]) << 8) | d[i + 4]};
            if (!size.width || !size.height || uint64_t(size.width) * size.height > maxPixels) return {};
            return size;
        }
        i += length;
    }
    return {};
}

std::optional<std::vector<uint8_t>> dibToBmp(std::span<const uint8_t> dib, ImageSize& size) {
    if (dib.size() < 40) return {};
    const auto le32 = [&](size_t o) { return uint32_t(dib[o]) | (uint32_t(dib[o + 1]) << 8) | (uint32_t(dib[o + 2]) << 16) | (uint32_t(dib[o + 3]) << 24); };
    const auto le16 = [&](size_t o) { return uint32_t(dib[o]) | (uint32_t(dib[o + 1]) << 8); };
    const uint32_t header = le32(0);
    if (header < 40 || header > 124 || dib.size() < header) return {};
    const auto width = static_cast<int32_t>(le32(4));
    const auto height = static_cast<int32_t>(le32(8));
    const uint32_t planes = le16(12), depth = le16(14), compression = le32(16), used = le32(32);
    if (width <= 0 || height == 0 || height == INT32_MIN || planes != 1) return {};
    const auto w = static_cast<uint32_t>(width);
    const uint32_t h = height < 0 ? static_cast<uint32_t>(-static_cast<int64_t>(height)) : static_cast<uint32_t>(height);
    if (w > 16384 || h > 16384 || uint64_t(w) * h > maxPixels) return {};
    if (depth != 1 && depth != 4 && depth != 8 && depth != 16 && depth != 24 && depth != 32) return {};
    if (compression > 3 && compression != 6) return {};
    if ((compression == 1 && depth != 8) || (compression == 2 && depth != 4)) return {};
    if (used > 256) return {};
    const size_t palette = (depth <= 8 ? (used ? used : (1u << depth)) : used) * size_t{4};
    const size_t masks = header == 40 ? (compression == 3 ? 12 : compression == 6 ? 16 : 0) : 0;
    const size_t pixels = size_t{header} + masks + palette;   // where the pixel data starts inside the DIB
    if (pixels >= dib.size()) return {};
    if (compression == 0 || compression == 3 || compression == 6) {
        const uint64_t stride = ((uint64_t(w) * depth + 31) / 32) * 4;
        if (stride * h > dib.size() - pixels) return {};
    }
    std::vector<uint8_t> bmp(14 + dib.size());
    const auto put32 = [&](size_t at, size_t v) {
        for (size_t k = 0; k < 4; ++k) bmp[at + k] = static_cast<uint8_t>(v >> (8 * k));
    };
    bmp[0] = 'B';
    bmp[1] = 'M';
    put32(2, bmp.size());
    put32(10, 14 + pixels);
    std::copy(dib.begin(), dib.end(), bmp.begin() + 14);
    size = {w, h};
    return bmp;
}
}
