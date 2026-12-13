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

// One vertex. Position, normal and texture coordinates: 32 bytes, shared by the
// CPU rasterizer and the native GPU backends.
struct Vertex {
    Vec3 position;
    Vec3 normal;
    Vec2 uv;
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
    // Room left after the baked meshes: the Bezier patch cache tessellates in
    // place there, so a patch rebuild allocates nothing.
    u32 vertexCapacity = 0;
    u32 indexCapacity = 0;
    MeshRange meshes[kMeshCount]{};
};

// Builds the box, sphere, cylinder, ground quad, car shell and canopy, and
// leaves room in the same arrays for the tessellated Bezier patches.
[[nodiscard]] bool buildGeometry(memory::ArenaAllocator &arena, Geometry &geometry) noexcept;

// Builds the 4x4, 64-pixel-per-tile atlas (checker, brick, grass, asphalt,
// metal, target rings, wood and a flat white tile).
[[nodiscard]] u32 *buildTextureAtlas(memory::ArenaAllocator &arena) noexcept;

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
