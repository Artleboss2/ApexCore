#pragma once

#include "core/Types.h"

namespace apex::renderer {

// One 32-byte instance record.
//
// Instead of a 64-byte mat4 per instance, the GPU rebuilds the rotation from a
// single angle. 4096 instances therefore cost 128 KiB instead of 256 KiB, and
// two records share one cache line.
//
// Memory layout matches the vertex attributes exactly:
//   location 2: vec4 (x, y, z, scale)  offset 0
//   location 3: float rotation         offset 16
//   stride: 32 bytes
struct InstanceData {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
    f32 scale = 1.0f;
    f32 rotation = 0.0f;
    f32 pad0 = 0.0f;
    f32 pad1 = 0.0f;
    f32 pad2 = 0.0f;
};

static_assert(sizeof(InstanceData) == 32, "instance record must stay 32 bytes");
static_assert(alignof(InstanceData) == 4, "instance record must be tightly packed");

} // namespace apex::renderer
