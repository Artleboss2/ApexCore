#pragma once

// Editable heightmap terrain: a regular grid of float heights, layer weights,
// chunked meshes with three LOD levels and a deterministic height query /
// raycast. The mesh is built once per edit; LOD selection only updates ranges
// and never allocates.

#include <vector>

#include "core/math.h"
#include "core/types.h"
#include "renderer/mesh.h"

namespace apex::terrain {

inline constexpr u32 kMaxTerrainResolution = 65u;
inline constexpr u32 kTerrainChunkCells = 16u;
inline constexpr u32 kTerrainLodCount = 3u;
inline constexpr u32 kMaxTerrainLayers = 4u;

struct TerrainDesc {
    f32 size = 64.0f;
    u32 resolution = 33u;
    Vec3 origin{0.0f, 0.0f, 0.0f};
    u32 layerCount = 2u;
    renderer::TextureId material = renderer::TextureId::Grass;
    f32 baseHeight = 0.0f;
};

enum class BrushMode : u32 {
    Raise = 0,
    Lower = 1,
    Smooth = 2,
    Paint = 3,
};

struct TerrainRange {
    u32 firstVertex = 0;
    u32 vertexCount = 0;
    u32 firstIndex = 0;
    u32 indexCount = 0;
};

struct TerrainChunk {
    u32 x = 0;
    u32 z = 0;
    u32 lod = 0;
    f32 centerX = 0.0f;
    f32 centerZ = 0.0f;
    f32 minY = 0.0f;
    f32 maxY = 0.0f;
    TerrainRange ranges[kTerrainLodCount]{};
    TerrainRange active{};
};

struct TerrainMesh {
    std::vector<renderer::Vertex> vertices;
    std::vector<u32> indices;
    std::vector<TerrainChunk> chunks;
    u32 chunkCountX = 0;
    u32 chunkCountZ = 0;

    void clear() noexcept
    {
        vertices.clear();
        indices.clear();
        chunks.clear();
        chunkCountX = 0;
        chunkCountZ = 0;
    }
};

struct TerrainRayHit {
    Vec3 point{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 distance = 0.0f;
    bool hit = false;
};

class Terrain {
public:
    Terrain() = default;

    [[nodiscard]] bool init(const TerrainDesc &desc) noexcept;
    void clear() noexcept;

    [[nodiscard]] bool valid() const noexcept
    {
        return resolution_ >= 2u && heights_.size() == static_cast<usize>(resolution_) * resolution_;
    }
    [[nodiscard]] u32 resolution() const noexcept { return resolution_; }
    [[nodiscard]] f32 size() const noexcept { return size_; }
    [[nodiscard]] Vec3 origin() const noexcept { return origin_; }
    [[nodiscard]] u32 layerCount() const noexcept { return layerCount_; }
    [[nodiscard]] renderer::TextureId material() const noexcept { return material_; }
    void setMaterial(renderer::TextureId material) noexcept;
    [[nodiscard]] u32 version() const noexcept { return version_; }

    [[nodiscard]] const std::vector<f32> &heights() const noexcept { return heights_; }
    [[nodiscard]] std::vector<f32> &heights() noexcept { return heights_; }
    [[nodiscard]] const std::vector<u8> &layers() const noexcept { return layers_; }
    [[nodiscard]] std::vector<u8> &layers() noexcept { return layers_; }
    [[nodiscard]] bool setHeights(const std::vector<f32> &heights) noexcept;
    [[nodiscard]] bool setLayers(const std::vector<u8> &layers) noexcept;

    [[nodiscard]] f32 heightAt(f32 worldX, f32 worldZ) const noexcept;
    [[nodiscard]] Vec3 normalAt(f32 worldX, f32 worldZ) const noexcept;
    [[nodiscard]] f32 layerAt(f32 worldX, f32 worldZ, u32 layer) const noexcept;

    [[nodiscard]] bool sculpt(f32 worldX, f32 worldZ, f32 radius, f32 strength,
                              BrushMode mode) noexcept;
    [[nodiscard]] bool paint(f32 worldX, f32 worldZ, f32 radius, u32 layer,
                             f32 strength) noexcept;

    [[nodiscard]] bool raycast(Vec3 origin, Vec3 direction, f32 maxDistance,
                               TerrainRayHit &hit) const noexcept;

    void buildMesh() noexcept;
    [[nodiscard]] const TerrainMesh &mesh() const noexcept { return mesh_; }
    void updateLod(Vec3 cameraPosition, f32 hysteresis = 4.0f) noexcept;
    [[nodiscard]] u32 activeChunkCount() const noexcept;
    [[nodiscard]] const TerrainChunk *activeChunk(u32 index) const noexcept;
    [[nodiscard]] u32 lodForDistance(f32 distance, u32 currentLod, f32 hysteresis) const noexcept;
    [[nodiscard]] static f32 lodThreshold(u32 lod) noexcept;

private:
    [[nodiscard]] f32 gridHeight(u32 x, u32 z) const noexcept;
    [[nodiscard]] f32 gridLayer(u32 x, u32 z, u32 layer) const noexcept;
    void buildChunkLod(u32 chunkX, u32 chunkZ, u32 lod, TerrainChunk &chunk) noexcept;

    u32 resolution_ = 0u;
    f32 size_ = 0.0f;
    Vec3 origin_{0.0f, 0.0f, 0.0f};
    u32 layerCount_ = 0u;
    renderer::TextureId material_ = renderer::TextureId::Grass;
    std::vector<f32> heights_;
    std::vector<u8> layers_;
    TerrainMesh mesh_;
    u32 version_ = 0u;
};

} // namespace apex::terrain
