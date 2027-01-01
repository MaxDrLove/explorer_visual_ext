#pragma once
#include "struct_common.h"

// HTTP archive (.har) preview: the geometry is public so that the tests can find the chips they look at.
namespace eve::structured::har {
// Characters of a URL that are kept for the table.
inline constexpr size_t kUrlChars = 200;
// Where everything goes at one preview size. Rows are `step` pixels high and start at `rowsTop`.
struct Frame {
    struct Column {
        float x{}, w{};
        bool shown{};
    };
    UINT side{};
    float font{}, step{}, margin{}, head{}, width{};
    float tilesTop{}, tilesBottom{}, tableTop{}, rowsTop{};
    size_t capacity{};
    Column method, status, url, type, size, time, wave;
};
[[nodiscard]] Frame frameFor(UINT side);

// Chip colour of a response status: 2xx green, 3xx blue, 4xx orange, 5xx and failed requests red, 1xx grey.
[[nodiscard]] UINT statusColor(int status, const Palette& palette);
// "200", or "ERR" for a request that got no response (status 0).
[[nodiscard]] std::wstring statusLabel(int status);

// A URL as the table shows it: "https://" dropped (it is the norm), control and bidirectional characters neutralised,
// cut at 200 characters; `hostEnd` is where the host (with scheme and port) ends. Nothing is redacted.
struct ShownUrl {
    std::wstring text;
    size_t hostEnd{};
};
[[nodiscard]] ShownUrl shownUrl(std::string_view raw);
}
