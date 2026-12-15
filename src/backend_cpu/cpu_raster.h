#pragma once

// CPU rasterizer: the mode that runs on every machine, with no GPU driver and
// no graphics API. It consumes the same command buffer as a GPU backend.
//
// The screen is cut into horizontal strips, one per thread. Strips own their
// rows of the colour and depth buffers, so no lock is needed in the pixel loop
// and the drawing scales with the number of cores.

#include <condition_variable>
#include <mutex>
#include <thread>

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

// Worker threads beside the main one. Each thread owns a horizontal strip, so
// the drawing scales with the cores; the cap only bounds the thread array.
inline constexpr u32 kMaxWorkers = 15;

// A vertex after projection, ready for the scan loop. The normal and the world
// position travel to the pixel: lighting is evaluated per pixel, not per vertex,
// so a 20-triangle sphere still gets a round highlight. Flat faces skip that: a
// whole triangle shares one lighting sum (see rasterizeTriangle).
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

// Uniform surface data of one draw call: tint, specular strength, the eye and
// the world size of one texture repeat.
struct Surface {
    Vec3 base{1.0f, 1.0f, 1.0f};
    Vec3 camera{0.0f, 0.0f, 0.0f};
    f32 specular = 0.0f;
    f32 uvMeters = 1.0f;
    // Depth units pulled toward the eye for this draw. A road lying 6 cm above
    // the grass is only one depth step apart at 50 m and at a shallow angle, so
    // both fight pixel by pixel; the bias makes the road win.
    u16 depthBias = 0;
};

class CpuRaster {
public:
    CpuRaster() = default;
    ~CpuRaster();

    CpuRaster(const CpuRaster &) = delete;
    CpuRaster &operator=(const CpuRaster &) = delete;

    // Allocates the 16-bit depth buffer once and starts the worker threads.
    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 width, u32 height) noexcept;

    // Stops the worker threads. Safe to call twice.
    void shutdown() noexcept;

    // Restricts drawing to one rectangle: an editor viewport must not shade the
    // pixels its panels will cover anyway.
    void setScissor(i32 x, i32 y, i32 width, i32 height) noexcept;

    // Runs the whole command buffer into target (0x00RRGGBB pixels, top-down).
    void execute(const renderer::RenderCommand *commands, u32 count, u32 *target,
                 const renderer::Geometry &geometry, const u32 *atlas, Vec3 skyColor,
                 Vec3 cameraPosition) noexcept;

    [[nodiscard]] u32 width() const noexcept { return width_; }
    [[nodiscard]] u32 height() const noexcept { return height_; }
    [[nodiscard]] u32 workerCount() const noexcept { return workerCount_; }

    // Work of the last frame: triangles submitted and pixels actually shaded.
    // The ratio of the two is the fill per triangle; a lot of triangles and few
    // pixels means the frame is setup bound, not fill bound.
    struct FrameStats {
        u64 triangles = 0;
        u64 pixels = 0;
    };
    [[nodiscard]] FrameStats frameStats() const noexcept;

private:
    // Everything one frame needs, copied into the workers so the main thread
    // can start drawing its own strip at once.
    struct Job {
        const renderer::RenderCommand *commands = nullptr;
        u32 count = 0;
        u32 *target = nullptr;
        const renderer::Geometry *geometry = nullptr;
        const u32 *atlas = nullptr;
        Vec3 sky{0.0f, 0.0f, 0.0f};
        Vec3 camera{0.0f, 0.0f, 0.0f};
        u32 width = 0;
        u32 height = 0;
    };

    void renderBand(const Job &job, u32 band, u32 bands) noexcept;
    void drawIndexed(const Job &job, const renderer::RenderCommand &command, u32 bandTop,
                     u32 bandBottom, u32 band) noexcept;
    void rasterizeTriangle(ScreenVertex *vertices, u32 texture, const Job &job,
                           const Surface &surface, u32 bandTop, u32 bandBottom,
                           u32 band) noexcept;
    void worker(u32 index) noexcept;

    u16 *depth_ = nullptr;
    u32 width_ = 0;
    u32 height_ = 0;
    // Scissor rectangle, in pixels. Defaults to the whole frame.
    i32 scissorX_ = 0;
    i32 scissorY_ = 0;
    i32 scissorWidth_ = 0;
    i32 scissorHeight_ = 0;

    // Average colour of each atlas tile, computed once: a face whose texture is
    // smaller than a pixel fades to it instead of sparkling.
    u32 tileAverage_[16]{};
    bool averagesReady_ = false;

    // One counter slot per band: no atomic and no lock in the draw path.
    u64 bandTriangles_[kMaxWorkers + 1]{};
    u64 bandPixels_[kMaxWorkers + 1]{};
    u32 bandCount_ = 0;

    std::thread workers_[kMaxWorkers];
    u32 workerCount_ = 0;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable done_;
    Job job_{};
    u32 bands_ = 1;
    u32 generation_ = 0;
    u32 pending_ = 0;
    bool stop_ = false;
};

} // namespace apex::backend
