#pragma once
#include "cont_common.h"

// Blender .blend reader: header, the REND scene summary and the TEST thumbnail block. Files are plain, gzip (Blender 2.x/3.x
// legacy) or Zstandard (3.0+, including the seekable framing); compressed files are decoded as a stream only as far
// as the thumbnail, never beyond a few MiB.
namespace eve::cont {
struct BlendFile {
    enum class Packing { none, gzip, zstd } packing = Packing::none;
    bool known = true;            // false: a newer header layout that this reader cannot walk
    bool modern = false;          // 17-byte "BLENDER17-01v0500" header (Blender 4.5/5.x)
    unsigned version = 0;         // 293 = 2.93, 500 = 5.0
    unsigned pointerBytes = 0;    // 4 or 8
    bool little = true;
    bool frames = false;
    int firstFrame{}, lastFrame{};
    std::wstring scene;
    UINT width{}, height{};
    std::vector<BYTE> rgba;       // thumbnail as straight RGBA, top row first; empty when the file has none
};
// Cheap signature check on the first bytes; compressed files are peeked through to find "BLENDER".
[[nodiscard]] bool blendProbe(Bytes prefix);
[[nodiscard]] Result<BlendFile> readBlend(const Document& doc);
// "2.93", "3.4", "5.0".
[[nodiscard]] std::wstring blendVersion(unsigned version);
}
