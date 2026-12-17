#pragma once

// Shared rendering front-end: turns the scene into a flat command buffer.
//
// This file knows nothing about the OS, the window, or how pixels reach the
// screen. The same command buffer feeds the CPU rasterizer or a native GPU
// backend, with identical vertex layouts and matrices.

#include "core/camera.h"
#include "core/math.h"
#include "core/types.h"
#include "renderer/mesh.h"

namespace apex {
class World;
}

namespace apex::renderer {

enum class CommandType : u32 {
    Clear = 0,
    SetPipeline = 1,
    DrawIndexed = 2,
    Present = 3,
};

// Punctual light types of the forward PBR renderer. direction is the way the
// light travels (from the light toward the scene).
enum class LightType : u32 {
    Directional = 0,
    Point = 1,
    Spot = 2,
};

struct Light {
    LightType type = LightType::Directional;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 direction{0.0f, -1.0f, 0.0f};
    Vec3 color{1.0f, 1.0f, 1.0f};  // linear radiance
    f32 intensity = 1.0f;
    f32 range = 10.0f;            // point/spot cutoff distance
    f32 innerCos = 0.94f;         // spot cosines, inner >= outer
    f32 outerCos = 0.86f;
};

inline constexpr u32 kMaxLights = 16;       // lights shaded per pixel
inline constexpr u32 kMaxWorldLights = 64;  // lights kept by the World

// Cascaded shadow maps for the strongest directional light.
//   Off    no shadow pass
//   Low    2 cascades, PCF 3x3
//   Medium 3 cascades, PCF 3x3
//   High   4 cascades, PCF 5x5
enum class ShadowQuality : u32 {
    Off = 0,
    Low = 1,
    Medium = 2,
    High = 3,
};

inline constexpr u32 kMaxShadowCascades = 4u;

struct ShadowConfig {
    u32 resolution = 1024u;  // texels per cascade side (256..2048)
    ShadowQuality quality = ShadowQuality::Medium;
    bool staticBake = false;  // cache the depth pass for a static scene
};

[[nodiscard]] inline constexpr u32 shadowCascadeCount(ShadowQuality quality) noexcept
{
    switch (quality) {
    case ShadowQuality::Low:
        return 2u;
    case ShadowQuality::Medium:
        return 3u;
    case ShadowQuality::High:
        return 4u;
    default:
        return 0u;
    }
}

[[nodiscard]] inline constexpr u32 shadowPcfTaps(ShadowQuality quality) noexcept
{
    return quality == ShadowQuality::High ? 5u : 3u;
}

// Per-frame light buffer: sorted by estimated influence and capped so the
// pixel loop stays bounded whatever the scene contains.
struct LightBuffer {
    Light lights[kMaxLights]{};
    u32 count = 0;
};

// Material overrides carried by one draw call (the albedo tint is RenderCommand::color).
struct Material {
    f32 roughness = 0.65f;
    f32 metallic = 0.0f;
    Vec3 emissive{0.0f, 0.0f, 0.0f};  // linear HDR emission
};

// Command flags shared by every backend. Imported meshes keep their authored
// UVs, honour the material double-sided flag and may reference a runtime
// texture (texture id >= kRuntimeTextureBase) instead of the built-in atlas.
enum RenderFlags : u32 {
    kRenderDoubleSided = 1u << 0,
    kRenderKeepUv = 1u << 1,
    kRenderRuntimeTexture = 1u << 2,
    kRenderImportedMesh = 1u << 3,
};

// Runtime textures live after the built-in atlas ids. A table entry holds the
// linear-light RGBA pixels of all mip levels back to back and the per-level
// side/offset, so the rasterizer builds its sampler descriptors once per draw.
inline constexpr u32 kMaxRuntimeMips = 10u;  // up to 512x512
inline constexpr u32 kRuntimeTextureBase = 1024u;

struct RuntimeTexture {
    f32 *pixels = nullptr;
    u32 mipCount = 0;
    u32 mipSize[kMaxRuntimeMips]{};
    u32 mipOffset[kMaxRuntimeMips]{};
    f32 texelSize = 64.0f;
    i32 lodOffsetBits = 115 << 23;
};

struct RuntimeTextureTable {
    const RuntimeTexture *items = nullptr;
    u32 count = 0;
};

[[nodiscard]] inline constexpr bool isRuntimeTexture(u32 texture) noexcept
{
    return texture >= kRuntimeTextureBase;
}

// One draw call. Fixed layout, trivially copyable: the GPU backend and the CPU
// rasterizer read the exact same struct.
struct RenderCommand {
    u32 type = 0;
    u32 mesh = 0;
    u32 texture = 0;
    u32 color = 0;      // 0x00RRGGBB
    u32 indexCount = 0;
    u32 firstIndex = 0;
    u32 firstVertex = 0;
    u32 instanceCount = 1;
    u32 flags = 0;  // RenderFlags
    // Texture repeat count for this draw: a 60 m road tile must not stretch one
    // 64 px image across 60 m, it has to tile.
    f32 uvScaleX = 1.0f;
    f32 uvScaleY = 1.0f;
    // World size of one texture repeat, for flat faces: the rasterizer builds the
    // texture coordinates from the world position, so a brick stays 25 cm on a
    // 40 m wall and on a 1 m crate.
    f32 uvMeters = 1.0f;
    // Polygon offset of the material: depth offset = factor * slope + units *
    // depth step. Negative pulls toward the eye.
    f32 polygonOffsetFactor = 0.0f;
    f32 polygonOffsetUnits = 0.0f;
    // PBR material: albedo = linear texture * color tint.
    f32 roughness = 0.65f;
    f32 metallic = 0.0f;
    f32 emissiveR = 0.0f;
    f32 emissiveG = 0.0f;
    f32 emissiveB = 0.0f;
    f32 mvp[16]{};      // view-projection * model
    f32 model[16]{};    // model matrix, for lighting
};

// Levels of the linear atlas mip chain: 64, 32, 16, 8, 4, 2, 1 texels per tile.
inline constexpr u32 kAtlasMipCount = 7;

// Linear-light texture atlas with its full mip chain.
//
// The pixels are f32 RGBA (4 floats per texel, alpha 1), decoded from the 8-bit
// sRGB atlas once at load. RGBA pads each texel to 16 bytes so SSE loads one
// texel in a single move for bilinear filtering. Each mip level is a 2x2 box
// filter of the level above, done in linear light.
struct LinearAtlas {
    f32 *pixels = nullptr;                 // RGBA colour, all levels back to back
    u32 levelOffset[kAtlasMipCount]{};     // first texel of each level
    u32 levelSize[kAtlasMipCount]{};       // side of the whole atlas at that level
    // Tangent-space normal maps, same tile and mip layout. Signed xyz in [-1,1]
    // generated from the height of each texture tile at load.
    f32 *normalPixels = nullptr;
};

// Decodes the 8-bit sRGB atlas into linear f32 and builds the mip chain. One
// arena allocation at start-up, no allocation per frame.
[[nodiscard]] LinearAtlas *buildLinearAtlas(memory::ArenaAllocator &arena,
                                            const u32 *srgbAtlas) noexcept;

class Renderer {
public:
    Renderer() = default;

    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 maxCommands) noexcept;

    // Resets the buffer and pushes the clear colour.
    void begin(Vec3 clearColor) noexcept;

    // Appends one instanced draw for an entity. The command is skipped when the
    // entity falls outside the view volume. The mesh indices are absolute into
    // the shared arrays, so the base vertex of that command is zero.
    void draw(const Geometry &geometry, MeshId mesh, TextureId texture, u32 color,
              const Mat4 &model, const Mat4 &viewProjection, Vec2 uvScale,
              f32 uvMeters = 1.0f, const Material &material = Material{}) noexcept;

    // Same path as draw(), for geometry that already knows its ranges: a
    // tessellated Bezier patch submits its cached vertex and index slice. The
    // indices are relative to firstVertex, exactly like a base-vertex draw.
    void drawRange(u32 firstVertex, u32 firstIndex, u32 indexCount, TextureId texture,
                   u32 color, const Mat4 &model, const Mat4 &viewProjection,
                   Vec2 uvScale) noexcept;

    // Imported mesh primitive: base-vertex slice of the shared geometry, PBR
    // material from the cooked asset and either a built-in or runtime texture.
    void drawImported(u32 firstVertex, u32 firstIndex, u32 indexCount, u32 texture,
                      u32 color, const Mat4 &model, const Mat4 &viewProjection,
                      const Material &material, bool doubleSided) noexcept;

    // Closes the frame: pushes the present command.
    void end() noexcept;

    [[nodiscard]] const RenderCommand *commands() const noexcept { return commands_; }
    [[nodiscard]] u32 commandCount() const noexcept { return count_; }
    [[nodiscard]] u32 clearColor() const noexcept { return clearColor_; }
    [[nodiscard]] bool overflowed() const noexcept { return overflowed_; }

private:
    RenderCommand *commands_ = nullptr;
    u32 maxCommands_ = 0;
    u32 count_ = 0;
    u32 clearColor_ = 0;
    bool overflowed_ = false;
};

} // namespace apex::renderer
