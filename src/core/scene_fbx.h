#pragma once
#include "scene_source.h"

#if ENABLE_EXTRA_3D
namespace eve::scene {
// True when the bytes start like a binary or an ASCII FBX file.
[[nodiscard]] bool isFbx(Bytes prefix);
// Throws Corrupt only when the file is not FBX at all; later damage and limits are reported through Scene::notes.
[[nodiscard]] Scene readFbx(const Source& source, const Limits& limits, const Deadline& deadline);
}
#endif
