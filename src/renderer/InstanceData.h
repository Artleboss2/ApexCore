#pragma once

#include "core/Types.h"

namespace apex::renderer {

// One 32-byte instance record.
//
// Instead of a 64-byte mat4 per instance, the GPU rebuilds the rotation from a
// single angle and multiplies by a 3-component scale. The colour is packed in
// one unorm8x4 word, so the whole transform + material still fits in 32 bytes:
// two records share one 64-byte cache line.
//
// Memory layout matches the vertex attributes exactly:
//   location 2: vec4 (x, y, z, rotation)   offset 0
//   location 3: vec3 (scaleX, scaleY, scaleZ) offset 16
//   location 4: vec4 unorm8 colour (RGBA)  offset 28
//   stride: 32 bytes
struct InstanceData {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
    f32 rotation = 0.0f;
    f32 scaleX = 1.0f;
    f32 scaleY = 1.0f;
    f32 scaleZ = 1.0f;
    u32 color = 0xFFFFFFFFu; // r | g << 8 | b << 16 | a << 24
};

// Packs three linear 0..1 components into the instance colour word.
[[nodiscard]] inline u32 packColor(f32 r, f32 g, f32 b, f32 a = 1.0f) noexcept
{
    const auto toByte = [](f32 v) noexcept -> u32 {
        const f32 clamped = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
        return static_cast<u32>(clamped * 255.0f + 0.5f);
    };
    return toByte(r) | (toByte(g) << 8) | (toByte(b) << 16) | (toByte(a) << 24);
}

static_assert(sizeof(InstanceData) == 32, "instance record must stay 32 bytes");
static_assert(alignof(InstanceData) == 4, "instance record must be tightly packed");

} // namespace apex::renderer
