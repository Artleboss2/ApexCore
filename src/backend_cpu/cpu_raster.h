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

#include "core/camera.h"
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

// A vertex after projection, ready for the scan loop. Normal, tangent frame and
// world position travel to the pixel: PBR shading and normal mapping are
// evaluated per pixel for every surface, flat or curved.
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
    // Tangent frame of the vertex, for normal mapping (sign = bitangent handedness).
    f32 tx = 1.0f;
    f32 ty = 0.0f;
    f32 tz = 0.0f;
    f32 tangentSign = 1.0f;
};

// Uniform surface data of one draw call: albedo tint, PBR parameters, the eye
// and the world size of one texture repeat.
struct Surface {
    Vec3 base{1.0f, 1.0f, 1.0f};
    Vec3 camera{0.0f, 0.0f, 0.0f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    f32 roughness = 0.65f;
    f32 metallic = 0.0f;
    f32 normalStrength = 0.0f;
    f32 uvMeters = 1.0f;
    // Per-material mip bias in levels (negative = sharper).
    f32 mipBias = 0.0f;
    // Polygon offset of the material: depth offset = factor * depth slope +
    // units * depth step, in metres. Negative pulls toward the eye.
    f32 polygonOffsetFactor = 0.0f;
    f32 polygonOffsetUnits = 0.0f;
};

// One cascade of the directional shadow map: world -> light clip (orthographic,
// xy in [-1,1], z in [-1,1]), world size of one shadow texel and world depth
// range covered by the map's z axis.
struct ShadowCascade {
    Mat4 lightClip;
    f32 texelWorld = 0.0f;
    f32 zRange = 1.0f;
    f32 splitEnd = 0.0f;  // camera-space view depth where this cascade stops
};

// Per-frame shadow state shared read-only by every worker during the main pass.
struct ShadowFrame {
    const f32 *maps = nullptr;
    const ShadowCascade *cascades = nullptr;
    u32 count = 0;
    u32 resolution = 0;
    u32 pcfTaps = 3;
    u32 lightIndex = 0;
    Vec3 cameraPosition{0.0f, 0.0f, 0.0f};
    Vec3 cameraForward{0.0f, 0.0f, -1.0f};
    bool active = false;
};

// Post-process settings: bloom and SSAO quality (0 off, 1 low, 2 medium,
// 3 high), bloom threshold/intensity and SSAO radius/strength. Disabled by
// default; a scene enables them through Config or the APEX_BLOOM/APEX_SSAO
// environment variables.
struct PostConfig {
    u32 bloomQuality = 0;
    u32 ssaoQuality = 0;
    f32 bloomThreshold = 0.5f;
    f32 bloomIntensity = 0.75f;
    f32 ssaoRadius = 0.6f;
    f32 ssaoStrength = 0.7f;
};

class CpuRaster {
public:
    CpuRaster() = default;
    ~CpuRaster();

    CpuRaster(const CpuRaster &) = delete;
    CpuRaster &operator=(const CpuRaster &) = delete;

    // Quality setting: no anti-aliasing, FXAA post-process (default), or MSAA
    // with 2 or 4 sub-pixel samples per pixel. APEX_AA selects it at start-up.
    enum class AntiAliasing : u32 {
        Off = 0,
        Fxaa = 1,
        Msaa2 = 2,
        Msaa4 = 3,
    };

    // Allocates the buffers of the selected mode once, then starts the worker
    // threads: linear HDR colour + depth (f32 metres by default, u16 with
    // APEX_DEPTH16=1), plus the small FXAA row scratch or the MSAA sample
    // buffers.
    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 width, u32 height,
                            AntiAliasing aa = AntiAliasing::Fxaa,
                            const renderer::ShadowConfig &shadows = {},
                            const PostConfig &post = {}) noexcept;

    // Stops the worker threads. Safe to call twice.
    void shutdown() noexcept;

    // Restricts drawing to one rectangle: an editor viewport must not shade the
    // pixels its panels will cover anyway.
    void setScissor(i32 x, i32 y, i32 width, i32 height) noexcept;

    // Exposure of the linear HDR pipeline, applied before tone mapping. The
    // ACES + sRGB lookup table is rebuilt once, not per frame.
    void setExposure(f32 exposure) noexcept
    {
        exposure_ = exposure > 0.0f ? exposure : 1.0f;
        lutDirty_ = true;
    }

    // Debug views. Off is the normal ACES + sRGB path. Linear shows the
    // linear buffer with the sRGB curve only (no tone map). GradientMire draws
    // a test ramp through the same tone map, table and dither path, to check
    // for banding. Albedo, Normals, Roughness and Wireframe bypass lighting and
    // post-process; Depth shows the linear depth buffer, Overdraw a heat map of
    // fragment coverage.
    enum class DebugView : u32 {
        Off = 0,
        Linear = 1,
        GradientMire = 2,
        Albedo = 3,
        Normals = 4,
        Depth = 5,
        Roughness = 6,
        Overdraw = 7,
        Wireframe = 8,
    };
    void setDebugView(DebugView view) noexcept { debugView_ = view; }

    // Post-process controls. Bloom and SSAO are skipped while a debug view is
    // active. Quality is clamped to 0..3; all buffers are allocated in init().
    void setBloomQuality(u32 quality) noexcept;
    void setSsaoQuality(u32 quality) noexcept;
    void setBloomSettings(f32 threshold, f32 intensity) noexcept;
    void setSsaoSettings(f32 radius, f32 strength) noexcept;
    [[nodiscard]] PostConfig postConfig() const noexcept;

    // Shadow controls. Resolution is clamped to the capacity allocated by
    // init(); lowering it at run time is allowed, raising above init fails
    // silently. Quality selects the cascade count and PCF kernel. Static bake
    // keeps the last shadow maps while camera, light and commands do not change.
    void setShadowResolution(u32 resolution) noexcept;
    void setShadowQuality(renderer::ShadowQuality quality) noexcept;
    void setShadowStaticBake(bool enabled) noexcept;
    [[nodiscard]] renderer::ShadowConfig shadowConfig() const noexcept;
    [[nodiscard]] u32 shadowMapCount() const noexcept { return shadowMapCount_; }

    // Runs the whole command buffer into the linear buffer, then resolves it
    // into target (0x00RRGGBB pixels, top-down): exposure, ACES tone mapping,
    // exact sRGB table and ordered dithering. Runs the directional shadow pass
    // first when shadows are enabled and a directional light is present.
    void execute(const renderer::RenderCommand *commands, u32 count, u32 *target,
                 const renderer::Geometry &geometry, const renderer::LinearAtlas *atlas,
                 const renderer::LightBuffer &lights, Vec3 skyColor,
                 const ViewInfo &view) noexcept;

    [[nodiscard]] u32 width() const noexcept { return width_; }
    [[nodiscard]] u32 height() const noexcept { return height_; }
    [[nodiscard]] u32 workerCount() const noexcept { return workerCount_; }
    [[nodiscard]] AntiAliasing antiAliasing() const noexcept { return aa_; }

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
        // Where clear and tone-map write: target, or null in MSAA modes.
        u32 *colorTarget = nullptr;
        // FXAA scratch: original pixel rows (3 per band), boundary-row stash
        // (2 per band) and luma rows (2 per band).
        u32 *fxaaPix = nullptr;
        u32 *fxaaStash = nullptr;
        u16 *fxaaRows = nullptr;
        f32 *color = nullptr;
        f32 *depthF32 = nullptr;
        u16 *depthU16 = nullptr;
        // MSAA sample buffers (null outside MSAA modes).
        u32 *msaaColor = nullptr;
        f32 *msaaDepthF32 = nullptr;
        u16 *msaaDepthU16 = nullptr;
        u32 samples = 1;
        // 0 = geometry/clear, 2 = MSAA sample resolve, 3 = shadow maps,
        // 4 = SSAO estimate, 5 = SSAO blur, 6/9 = bloom downsample quarter/eighth,
        // 7/8 = quarter blur horizontal/vertical, 10/11 = eighth blur
        // horizontal/vertical, 12 = composite + resolve (+ in-band FXAA).
        u32 pass = 0;
        bool depth16 = false;
        f32 nearPlane = 0.1f;
        f32 farPlane = 1200.0f;
        const renderer::Geometry *geometry = nullptr;
        const renderer::LinearAtlas *atlas = nullptr;
        const renderer::LightBuffer *lights = nullptr;
        const ShadowFrame *shadow = nullptr;
        Vec3 sky{0.0f, 0.0f, 0.0f};
        Vec3 camera{0.0f, 0.0f, 0.0f};
        u32 width = 0;
        u32 height = 0;
        u32 maxAniso = 16;
        f32 exposure = 1.0f;
        u32 debugView = 0;
        const f32 *toneLut = nullptr;
        // Post-process state shared by the bands.
        const ViewInfo *view = nullptr;
        f32 *ao = nullptr;
        f32 *aoBlur = nullptr;
        u32 aoWidth = 0;
        u32 aoHeight = 0;
        f32 *bloomQ0 = nullptr;
        f32 *bloomQ1 = nullptr;
        f32 *bloomE0 = nullptr;
        f32 *bloomE1 = nullptr;
        u32 qWidth = 0;
        u32 qHeight = 0;
        u32 eWidth = 0;
        u32 eHeight = 0;
        u16 *overdraw = nullptr;
        u32 bloomQuality = 0;
        u32 ssaoQuality = 0;
        f32 bloomThreshold = 0.5f;
        f32 bloomIntensity = 0.75f;
        f32 ssaoRadius = 0.6f;
        f32 ssaoStrength = 0.7f;
        bool bloomActive = false;
        bool ssaoActive = false;
    };

    void renderBand(const Job &job, u32 band, u32 bands) noexcept;
    void ssaoComputeBand(const Job &job, u32 top, u32 bottom) noexcept;
    void ssaoBlurBand(const Job &job, u32 top, u32 bottom) noexcept;
    void bloomDownQuarterBand(const Job &job, u32 top, u32 bottom) noexcept;
    void bloomDownEighthBand(const Job &job, u32 top, u32 bottom) noexcept;
    void bloomBlurBand(const Job &job, const f32 *src, f32 *dst, u32 w, u32 h, u32 top,
                       u32 bottom, bool horizontal, u32 radius) noexcept;
    void renderShadowMap(const Job &job, u32 cascade) noexcept;
    void buildShadowCascades(const ViewInfo &view, const renderer::Light &light) noexcept;
    [[nodiscard]] u64 shadowSceneHash(const Job &job) const noexcept;
    void resolveBand(const Job &job, u32 top, u32 bottom) noexcept;
    void fxaaBand(const Job &job, u32 band, u32 top, u32 bottom) noexcept;
    void fxaaInBand(const Job &job, u32 band, i32 bandTop, i32 bandBottom) noexcept;
    void fxaaProcessRow(i32 y, const u32 *srcRow, u32 *dstRow, const u32 *pixU,
                        const u32 *pixD, u16 *rowU, u16 *rowD) noexcept;
    void msaaResolveBand(const Job &job, u32 top, u32 bottom) noexcept;
    void buildToneLut() noexcept;
    void drawIndexed(const Job &job, const renderer::RenderCommand &command, u32 bandTop,
                     u32 bandBottom, u32 band) noexcept;
    void rasterizeTriangle(ScreenVertex *vertices, u32 texture, const Job &job,
                           const Surface &surface, u32 bandTop, u32 bandBottom,
                           u32 band) noexcept;
    void worker(u32 index) noexcept;

    // Depth buffer: f32 linear metres (default) or u16 low-memory option. Only
    // the selected one is allocated in the arena.
    f32 *depthF32_ = nullptr;
    u16 *depthU16_ = nullptr;
    bool depth16_ = false;
    // Linear HDR colour buffer: one f32 plane per channel (R, G, B), in the
    // arena, so the resolve pass works four pixels wide in SSE. Not allocated
    // in MSAA modes, which store tone-mapped colours per sample.
    f32 *color_ = nullptr;
    // FXAA scratch: per band three pixel rows and two luma rows, plus two
    // stashed original rows per band for the band-boundary pass.
    u32 *fxaaPix_ = nullptr;
    u32 *fxaaStash_ = nullptr;
    u16 *fxaaRows_ = nullptr;
    // MSAA samples, pixel-major (pixel * samples + sample).
    u32 *msaaColor_ = nullptr;
    f32 *msaaDepthF32_ = nullptr;
    u16 *msaaDepthU16_ = nullptr;
    AntiAliasing aa_ = AntiAliasing::Fxaa;
    u32 samples_ = 1;
    // Cascaded shadow maps: one f32 depth plane per cascade, allocated once.
    f32 *shadowMaps_ = nullptr;
    u32 shadowMapCount_ = 0;
    u32 shadowResolution_ = 0;
    u32 shadowAllocatedResolution_ = 0;
    u32 shadowCascadeCount_ = 0;
    u32 shadowPcfTaps_ = 3;
    renderer::ShadowQuality shadowQuality_ = renderer::ShadowQuality::Medium;
    bool shadowStaticBake_ = false;
    bool shadowMapsValid_ = false;
    u64 shadowHash_ = 0;
    ShadowCascade shadowCascades_[renderer::kMaxShadowCascades]{};
    ShadowFrame shadowFrame_{};
    // Post-process buffers, allocated once in init(): half-resolution SSAO
    // planes, 1/4 and 1/8 bloom pyramids (interleaved RGB f32) and a u16
    // per-pixel overdraw counter for the debug view.
    f32 *ao_ = nullptr;
    f32 *aoBlur_ = nullptr;
    u32 aoWidth_ = 0;
    u32 aoHeight_ = 0;
    f32 *bloomQ0_ = nullptr;
    f32 *bloomQ1_ = nullptr;
    f32 *bloomE0_ = nullptr;
    f32 *bloomE1_ = nullptr;
    u32 qWidth_ = 0;
    u32 qHeight_ = 0;
    u32 eWidth_ = 0;
    u32 eHeight_ = 0;
    u16 *overdraw_ = nullptr;
    u32 bloomQuality_ = 0;
    u32 ssaoQuality_ = 0;
    f32 bloomThreshold_ = 1.0f;
    f32 bloomIntensity_ = 0.75f;
    f32 ssaoRadius_ = 0.6f;
    f32 ssaoStrength_ = 0.7f;
    // Maximum anisotropic taps per pixel: 1, 2, 4, 8 or 16 (APEX_ANISO).
    u32 maxAniso_ = 16;
    // Horizontal bounds of the drawn pixels of each row, so the resolve pass
    // only visits the spans the rasterizer actually touched. Each band owns
    // its rows, so no lock is needed.
    i32 *rowMinX_ = nullptr;
    i32 *rowMaxX_ = nullptr;
    // ACES (Narkowicz) + exact sRGB table, indexed by sqrt(y/(1+y)) so the
    // shadows keep sub-level precision. Rebuilt when exposure changes.
    f32 toneLut_[1024]{};
    bool lutDirty_ = true;
    f32 exposure_ = 1.0f;
    DebugView debugView_ = DebugView::Off;
    u32 width_ = 0;
    u32 height_ = 0;
    // Scissor rectangle, in pixels. Defaults to the whole frame.
    i32 scissorX_ = 0;
    i32 scissorY_ = 0;
    i32 scissorWidth_ = 0;
    i32 scissorHeight_ = 0;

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
