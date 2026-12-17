#pragma once

// Baked geometry and the procedural texture atlas.
//
// Nothing is loaded from disk: meshes and textures are generated once at
// start-up into the arena, which is the "bake offline, ship raw data" rule of
// the engine with the bake step kept deterministic and tiny.

#include "core/math.h"
#include "core/types.h"

namespace apex::memory {
class ArenaAllocator;
}

namespace apex::renderer {

// One vertex. Position, normal, texture coordinates and a generated tangent
// frame (tangent + bitangent sign), shared by the CPU rasterizer and the native
// GPU backends.
struct Vertex {
    Vec3 position;
    Vec3 normal;
    Vec2 uv;
    Vec3 tangent{1.0f, 0.0f, 0.0f};
    f32 tangentSign = 1.0f;
};

// Where a mesh lives inside the global vertex and index arrays.
struct MeshRange {
    u32 firstVertex = 0;
    u32 vertexCount = 0;
    u32 firstIndex = 0;
    u32 indexCount = 0;
};

enum class MeshId : u32 {
    Box = 0,
    Sphere,
    Cylinder,
    Quad,
    // Smooth car body and glasshouse, lofted from cross-sections: a curved
    // shell reads as a car, where a pile of boxes reads as a crate.
    CarBody,
    CarCanopy,
    // The oval test track of ApexDrive: one continuous ribbon (46 m by 31 m,
    // 8.6 m wide) instead of overlapping slabs, so no joint is visible and the
    // road costs one layer of pixels.
    Track,
    // A prop baked from models/: an STL exported from Forgent3D, turned into
    // vertices by packaging/models/bake.cpp. Without a baked model the range is
    // empty and the rasterizer skips it, so the engine builds either way.
    Prop,
    Count,
};

enum class TextureId : u32 {
    White = 0,
    Checker,
    Brick,
    Grass,
    Asphalt,
    Metal,
    Target,
    Wood,
    Count,
};

inline constexpr u32 kMeshCount = static_cast<u32>(MeshId::Count);
inline constexpr u32 kTextureCount = static_cast<u32>(TextureId::Count);

inline constexpr u32 kAtlasSize = 256;
inline constexpr u32 kTileSize = 64;

struct Geometry {
    Vertex *vertices = nullptr;
    u32 *indices = nullptr;
    u32 vertexCount = 0;  // baked geometry
    u32 indexCount = 0;
    // Total capacity of the shared arrays (uploaded once by the GPU backends).
    // The baked meshes, the Bezier patch cache and the runtime imported assets
    // each own a disjoint slice: patches grow after the baked meshes up to
    // patchVertexCapacity, imported meshes live in the runtime region after it.
    u32 vertexCapacity = 0;
    u32 indexCapacity = 0;
    u32 patchVertexCapacity = 0;
    u32 patchIndexCapacity = 0;
    u32 runtimeVertexBase = 0;
    u32 runtimeVertexCapacity = 0;
    u32 runtimeVertexCount = 0;
    u32 runtimeIndexBase = 0;
    u32 runtimeIndexCapacity = 0;
    u32 runtimeIndexCount = 0;
    // Terrain chunk mesh region (built once per edit, uploaded by the engine).
    u32 terrainVertexBase = 0;
    u32 terrainVertexCapacity = 0;
    u32 terrainVertexCount = 0;
    u32 terrainIndexBase = 0;
    u32 terrainIndexCapacity = 0;
    u32 terrainIndexCount = 0;
    // Dynamic region rewritten each frame by the runtime skeletal animator.
    u32 skinnedVertexBase = 0;
    u32 skinnedVertexCapacity = 0;
    u32 skinnedIndexBase = 0;
    u32 skinnedIndexCapacity = 0;
    MeshRange meshes[kMeshCount]{};
    // Radius of the sphere around the origin that holds each mesh. The view
    // cull cannot use the entity scale alone: a baked mesh has its own size, and
    // the track is 55 m across with a scale of 1.
    f32 meshRadius[kMeshCount]{};
    // Local-space bounding box of each baked mesh, for box culling.
    Vec3 meshBoundsMin[kMeshCount]{};
    Vec3 meshBoundsMax[kMeshCount]{};
};

// Builds the box, sphere, cylinder, ground quad, car shell and canopy, and
// leaves room in the same arrays for the tessellated Bezier patches.
[[nodiscard]] bool buildGeometry(memory::ArenaAllocator &arena, Geometry &geometry) noexcept;

// Builds the 4x4, 64-pixel-per-tile atlas (checker, brick, grass, asphalt,
// metal, target rings, wood and a flat white tile).
[[nodiscard]] u32 *buildTextureAtlas(memory::ArenaAllocator &arena) noexcept;

// How many world units one repeat of the tile covers for that material. The
// renderer uses it to turn a box size into a texture repeat count, so a brick
// wall keeps brick-sized bricks whatever its size.
f32 textureMeters(TextureId texture) noexcept;

// Per-material mip bias, in mip levels. Negative keeps a material crisp
// (brick, checker), positive softens it (grass, asphalt) to avoid sparkle.
// Adjust this table to tune sharpness per material.
f32 materialMipBias(TextureId texture) noexcept;

// Per-material polygon offset: depth offset = factor * depth slope + units *
// depth step. Negative values pull the material toward the eye (road on grass,
// white markers on a wall), positive values push it away.
void materialPolygonOffset(TextureId texture, f32 &factor, f32 &units) noexcept;

// Default PBR parameters of each material (metallic/roughness workflow).
// World entities start from the texture defaults and can override them with
// World::setMaterial(); normal strength picks how much of the tangent-space
// normal atlas is applied.
f32 materialRoughness(TextureId texture) noexcept;
f32 materialMetallic(TextureId texture) noexcept;
Vec3 materialEmissive(TextureId texture) noexcept;
f32 materialNormalStrength(TextureId texture) noexcept;

// Atlas lookup for the native GPU backends that bind one texture.
[[nodiscard]] inline u32 atlasUv(u32 textureId, f32 u, f32 v) noexcept
{
    const f32 tu = (static_cast<f32>(textureId % 4u) + u) / 4.0f;
    const f32 tv = (static_cast<f32>(textureId / 4u) + v) / 4.0f;
    const u32 x = static_cast<u32>(tu * static_cast<f32>(kAtlasSize)) & (kAtlasSize - 1u);
    const u32 y = static_cast<u32>(tv * static_cast<f32>(kAtlasSize)) & (kAtlasSize - 1u);
    return y * kAtlasSize + x;
}

} // namespace apex::renderer
