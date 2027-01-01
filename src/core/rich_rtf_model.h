#pragma once
#include "rich_rtf_text.h"
#include <unordered_map>

// Formatting state and document resources shared by the RTF reader (rich_rtf.cpp) and the DOM builder (rich_rtf_build.cpp).
namespace eve::rich::rtf {
inline constexpr uint32_t kColor = 0x01000000;   // colours are 0x01RRGGBB, so that 0 can mean "auto" or "none"

struct Border {
    bool on{};            // a line is drawn
    int width{};          // \brdrw, twips; 0 = the default
    uint32_t color{};     // 0 = auto
    bool operator==(const Border&) const = default;
};

struct CharFormat {
    int font{-1};         // \f (font number); -1 = \deff
    int complexFont{-1};  // \af, used while \rtlch is active
    int size{};           // \fs in half-points; 0 = the default, 24
    int complexSize{};    // \afs
    uint32_t color{};     // \cf
    uint32_t back{};      // \highlight, \cb, \chcbpat
    int spacing{};        // \expnd / \expndtw, twips
    bool bold{}, italic{}, underline{}, strike{}, caps{}, smallCaps{}, hidden{}, rtl{};
    int8_t script{};      // -1 subscript, 1 superscript
    bool operator==(const CharFormat&) const = default;
};

struct Shading {
    uint32_t back{};      // \cbpat
    uint32_t fore{};      // \cfpat
    int percent{};        // \shading, in hundredths of a percent
    bool operator==(const Shading&) const = default;
};
// The colour a pattern with this shading looks like from a distance; 0 when there is no fill.
[[nodiscard]] inline uint32_t fillColor(const Shading& s) noexcept {
    if (s.percent <= 0 || !s.fore) return s.back;
    const uint32_t base = s.back ? s.back : (kColor | 0xFFFFFF);
    const int p = std::min(s.percent, 10000);
    uint32_t out = kColor;
    for (int shift = 0; shift <= 16; shift += 8) {
        const int from = static_cast<int>((base >> shift) & 255), to = static_cast<int>((s.fore >> shift) & 255);
        out |= static_cast<uint32_t>(from + (to - from) * p / 10000) << shift;
    }
    return out;
}

struct ParaFormat {
    uint8_t align{};              // 0 left, 1 centre, 2 right, 3 justified
    bool rtl{};                   // \rtlpar
    bool pageBreakBefore{};       // \pagebb
    int left{}, right{}, first{}; // \li \ri \fi, twips
    int before{}, after{};        // \sb \sa, twips
    int lineValue{};              // \sl
    int lineMultiple{};           // \slmult
    Border border[4];             // top, left, bottom, right
    Shading shade;
    int list{-1};                 // \ls
    int level{};                  // \ilvl
};

struct CellDef {
    int right{};                  // \cellx, twips from the left margin
    Border border[4];             // top, left, bottom, right
    Shading shade;
    uint8_t valign{};             // 0 top, 1 middle, 2 bottom
    uint8_t hmerge{};             // 1 first cell of a merge (\clmgf), 2 merged into the previous one (\clmrg)
    uint8_t vmerge{};             // 1 first cell (\clvmgf), 2 merged into the cell above (\clvmrg)
};
struct RowDef {
    int left{};                   // \trleft
    int gap{};                    // \trgaph
    bool header{};                // \trhdr
    Border border[6];             // top, left, bottom, right, inside horizontal, inside vertical
    std::vector<CellDef> cells;
    CellDef next;                 // what was read since the last \cellx: the properties of the next cell
};

struct Font {
    std::wstring name;
    const wchar_t* generic{L"sans-serif"};   // the CSS generic family to fall back on
    int charset{-1};                         // \fcharset; -1: none
    int codePage{};                          // 0: the document's; kSymbolPage for symbol fonts
    SymbolFont symbol{};
};
struct Resources {
    std::unordered_map<int, Font> fonts;
    std::vector<uint32_t> colors;            // the colour table; entry 0 is "auto"
    int defaultFont{};                       // \deff

    [[nodiscard]] const Font* font(int number) const noexcept {
        const auto it = fonts.find(number < 0 ? defaultFont : number);
        return it == fonts.end() ? nullptr : &it->second;
    }
    [[nodiscard]] uint32_t color(int index) const noexcept {
        return index > 0 && static_cast<size_t>(index) < colors.size() ? colors[static_cast<size_t>(index)] : 0;
    }
};
}
