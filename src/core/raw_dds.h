#pragma once
#include "core.h"

#include <optional>

// DDS (DirectDraw Surface) header reader. The WIC decoder only understands a few pixel formats (on current Windows
// DXT1/DXT3/DXT5), so the properties and the fallback card come from the header itself.
namespace eve::dds {
enum class Kind { texture, cubemap, volume };
struct Header {
    UINT width{}, height{}, depth{1}, mips{1}, arraySize{1};
    Kind kind = Kind::texture;
    std::string format;   // FourCC, DXGI name or channel layout such as "A8R8G8B8"; empty when unknown
};
// `prefix` holds the start of the file; the DX10 extension needs 148 bytes. Nothing beyond the header is read.
[[nodiscard]] std::optional<Header> parse(Bytes prefix);
}
