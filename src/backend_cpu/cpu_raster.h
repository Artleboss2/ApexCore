#pragma once

// CPU rasterizer: the mode that runs on every machine, with no GPU driver and
// no graphics API. It consumes the same command buffer as a GPU backend.

#include "core/math.h"
#include "core/types.h"
#include "renderer/mesh.h"
#include "renderer/renderer.h"

namespace apex::memory {
class ArenaAllocator;
}

namespace apex::backend {

// 32x32 pixels per tile: 4 KiB of colour plus 2 KiB of depth, so a tile stays
// inside L1 and the depth test never leaves the cache.
inline constexpr u32 kTileSize = 32;

// A vertex after projection, ready for the scan loop. The normal and the world
// position travel to the pixel: lighting is evaluated per pixel, not per vertex,
// so a 20-triangle sphere still gets a round highlight.
struct ScreenVertex {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
    f32 u = 0.0f;
    f32 v = 0.0f;
    f32 invW = 1.0f;
    f32 nx = 0.0f;
    f32 ny = 0.0f;
    f32 nz = 0.0f;
    f32 wx = 0.0f;
    f32 wy = 0.0f;
    f32 wz = 0.0f;
    // Flat faces (ground, walls, boxes) carry one lighting value: the normal is
    // the same over the whole triangle, so per-pixel lighting would repeat the
    // same sum a million times.
    f32 flatLum = 0.0f;
    f32 flatSpec = 0.0f;
    bool flat = false;
};

// Uniform surface data of one draw call: tint, specular strength and the eye.
struct Surface {
    Vec3 base{1.0f, 1.0f, 1.0f};
    Vec3 camera{0.0f, 0.0f, 0.0f};
    f32 specular = 0.0f;
};

class CpuRaster {
public:
    CpuRaster() = default;

    // Allocates the 16-bit depth buffer once. The colour buffer belongs to the
    // window (zero-copy blit), it is passed to execute().
    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 width, u32 height) noexcept;

    // Runs the whole command buffer into target (0x00RRGGBB pixels, top-down).
    void execute(const renderer::RenderCommand *commands, u32 count, u32 *target,
                 const renderer::Geometry &geometry, const u32 *atlas, Vec3 skyColor,
                 Vec3 cameraPosition) noexcept;

    [[nodiscard]] u32 width() const noexcept { return width_; }
    [[nodiscard]] u32 height() const noexcept { return height_; }

private:
    void drawIndexed(const renderer::RenderCommand &command, u32 *target,
                     const renderer::Geometry &geometry, const u32 *atlas, Vec3 skyColor,
                     Vec3 cameraPosition) noexcept;

    // Scans one screen-space triangle, clipped to the frame, tile by tile.
    void rasterizeTriangle(ScreenVertex *vertices, u32 texture, u32 *target,
                           const u32 *atlas, const Surface &surface, Vec3 skyColor) noexcept;

    u16 *depth_ = nullptr;
    u32 width_ = 0;
    u32 height_ = 0;
};

} // namespace apex::backend
