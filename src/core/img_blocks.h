#pragma once
#include "img_common.h"

// Software decoders of the block-compressed texture formats found in KTX and KTX2 files: S3TC (BC1-BC3), RGTC (BC4,
// BC5), BPTC (BC6H, BC7) and ETC1/ETC2/EAC. Every block covers 4 x 4 texels. Output is straight RGBA8 with the top
// row first (BC6H is decoded to half floats by the caller's tone mapper, see decodeHalfImage).
#if ENABLE_EXTRA_CODECS
namespace eve::img::blocks {
enum class Codec : uint8_t {
    Bc1,        // RGB, colour 3 of a 3-colour block is black
    Bc1a,       // RGB with punch-through alpha: colour 3 of a 3-colour block is transparent
    Bc2,        // explicit 4-bit alpha
    Bc3,        // interpolated alpha
    Bc4,        // one unsigned channel, shown as gray
    Bc4s,       // one signed channel
    Bc5,        // two unsigned channels (normal maps): red, green and a reconstructed blue
    Bc5s,       // two signed channels
    Bc6u,       // HDR RGB, unsigned half floats
    Bc6s,       // HDR RGB, signed half floats
    Bc7,
    Etc1,
    Etc2,       // RGB8
    Etc2a1,     // RGB8 with punch-through alpha
    Etc2a8,     // RGBA8: EAC alpha and ETC2 colour
    EacR,       // one unsigned 11-bit channel
    EacRs,
    EacRg,
    EacRgs,
};

[[nodiscard]] constexpr size_t blockSize(Codec c) noexcept {
    switch (c) {
    case Codec::Bc1: case Codec::Bc1a: case Codec::Bc4: case Codec::Bc4s: case Codec::Etc1: case Codec::Etc2:
    case Codec::Etc2a1: case Codec::EacR: case Codec::EacRs:
        return 8;
    default:
        return 16;
    }
}
[[nodiscard]] constexpr bool isHdr(Codec c) noexcept { return c == Codec::Bc6u || c == Codec::Bc6s; }
[[nodiscard]] constexpr size_t byteCount(Codec c, size_t w, size_t h) noexcept { return (w + 3) / 4 * ((h + 3) / 4) * blockSize(c); }
// Codecs with a decoder in this module; the others are reported as information cards by the caller.
[[nodiscard]] constexpr bool supported(Codec c) noexcept {
    switch (c) {
    case Codec::Bc1: case Codec::Bc1a: case Codec::Bc2: case Codec::Bc3: case Codec::Bc4: case Codec::Bc4s:
    case Codec::Bc5: case Codec::Bc5s:
        return true;
    default:
        return false;
    }
}

// One block (blockSize(c) bytes) to 16 straight RGBA8 texels, row-major. Not for the HDR codecs.
void decodeBlock(Codec c, const uint8_t* block, BYTE (&rgba)[64]) noexcept;
// BC6H: 16 texels of half float RGB (48 values).
void decodeHdrBlock(bool isSigned, const uint8_t* block, uint16_t (&rgb)[48]) noexcept;

// A whole w x h image. Throws Reject when `blocks` is too short.
void decodeImage(Codec c, Bytes blocks, UINT w, UINT h, BYTE* rgba);
// BC6H image as half floats (3 per texel).
void decodeHalfImage(Codec c, Bytes blocks, UINT w, UINT h, uint16_t* rgb);
}
#endif
