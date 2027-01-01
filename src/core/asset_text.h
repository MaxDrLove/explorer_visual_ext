#pragma once
#include "core.h"

// Display-text helpers shared by the font and palette readers.
namespace eve::asset {
inline constexpr size_t textLimit = 300;

[[nodiscard]] inline bool hiddenControl(wchar_t c) noexcept {
    return c < 0x20 || c == 0x7f || c == 0x061c || c == 0x200e || c == 0x200f || (c >= 0x202a && c <= 0x202e) ||
           (c >= 0x2066 && c <= 0x2069);
}
// Display text: line breaks become spaces, other controls and bidi overrides become '?', lone surrogates U+FFFD,
// runs of spaces collapse, and the result is cut to `limit` characters with an ellipsis.
[[nodiscard]] inline std::wstring clean(std::wstring_view text, size_t limit = textLimit) {
    std::wstring out;
    for (size_t i = 0; i < text.size(); ++i) {
        wchar_t c = text[i];
        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
        else if (hiddenControl(c)) c = L'?';
        else if (c >= 0xd800 && c <= 0xdbff && i + 1 < text.size() && text[i + 1] >= 0xdc00 && text[i + 1] <= 0xdfff) {
            out += c;
            c = text[++i];
        } else if (c >= 0xd800 && c <= 0xdfff) c = 0xfffd;
        if (c == L' ' && (out.empty() || out.back() == L' ')) continue;
        out += c;
    }
    while (!out.empty() && out.back() == L' ') out.pop_back();
    if (out.size() > limit) {
        out.resize(limit);
        if (out.back() >= 0xd800 && out.back() <= 0xdbff) out.pop_back();
        out += L'\u2026';
    }
    return out;
}
}
