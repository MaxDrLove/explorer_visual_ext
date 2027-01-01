#include "cont_qoi.h"
#include <cstring>

namespace eve::cont {
Result<Raster> decodeQoi(Bytes data) {
    if (data.size() < 14 || !chars(data).starts_with("qoif")) return fail("Invalid QOI header");
    const UINT width = number(data, 4, 4), height = number(data, 8, 4);
    const unsigned channels = octet(data, 12);
    if (!validImage(width, height) || (channels != 3 && channels != 4)) return fail("Invalid QOI header");
    Raster out{width, height, std::vector<BYTE>(size_t(width) * height * 4)};
    size_t at = 14, end = data.size();
    constexpr std::array<uint8_t, 8> marker{0, 0, 0, 0, 0, 0, 0, 1};
    if (end >= 22 && std::memcmp(data.data() + end - 8, marker.data(), 8) == 0) end -= 8;
    std::array<std::array<BYTE, 4>, 64> seen{};
    std::array<BYTE, 4> px{0, 0, 0, 255};
    unsigned run = 0;
    for (size_t i = 0, n = size_t(width) * height; i < n; ++i) {
        if (run) {
            --run;
        } else {
            if (at >= end) return fail("Truncated QOI");
            const int op = static_cast<int>(octet(data, at++));
            if (op == 0xfe || op == 0xff) {
                const size_t count = op == 0xfe ? 3 : 4;
                if (count > end - at) return fail("Truncated QOI");
                for (size_t k = 0; k < count; ++k) px[k] = static_cast<BYTE>(octet(data, at++));
            } else {
                switch (op >> 6) {
                case 0: px = seen[static_cast<size_t>(op)]; break;
                case 1:
                    px[0] = static_cast<BYTE>(px[0] + ((op >> 4) & 3) - 2);
                    px[1] = static_cast<BYTE>(px[1] + ((op >> 2) & 3) - 2);
                    px[2] = static_cast<BYTE>(px[2] + (op & 3) - 2);
                    break;
                case 2: {
                    if (at >= end) return fail("Truncated QOI");
                    const int next = static_cast<int>(octet(data, at++)), green = (op & 0x3f) - 32;
                    px[0] = static_cast<BYTE>(px[0] + green - 8 + ((next >> 4) & 15));
                    px[1] = static_cast<BYTE>(px[1] + green);
                    px[2] = static_cast<BYTE>(px[2] + green - 8 + (next & 15));
                    break;
                }
                default: run = static_cast<unsigned>(op & 0x3f);
                }
            }
            seen[(px[0] * 3 + px[1] * 5 + px[2] * 7 + px[3] * 11) % 64] = px;
        }
        std::memcpy(out.rgba.data() + 4 * i, px.data(), 4);
    }
    return out;
}
}
