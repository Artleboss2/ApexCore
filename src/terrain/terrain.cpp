#include "terrain/terrain.h"

#include <algorithm>
#include <cmath>

namespace apex::terrain {

namespace {

f32 smoothFalloff(f32 t) noexcept
{
    t = clampf(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

bool Terrain::init(const TerrainDesc &desc) noexcept
{
    if (desc.resolution < 2u || desc.resolution > kMaxTerrainResolution ||
        !(desc.size > 0.0f) || !std::isfinite(desc.size) ||
        desc.layerCount == 0u || desc.layerCount > kMaxTerrainLayers ||
        !std::isfinite(desc.origin.x) || !std::isfinite(desc.origin.y) ||
        !std::isfinite(desc.origin.z) || !std::isfinite(desc.baseHeight)) {
        clear();
        return false;
    }
    resolution_ = desc.resolution;
    size_ = desc.size;
    origin_ = desc.origin;
    layerCount_ = desc.layerCount;
    material_ = desc.material;
    const usize count = static_cast<usize>(resolution_) * resolution_;
    heights_.assign(count, desc.baseHeight);
    layers_.assign(count * layerCount_, 0u);
    for (u32 z = 0; z < resolution_; ++z) {
        for (u32 x = 0; x < resolution_; ++x) {
            const usize index = static_cast<usize>(z) * resolution_ + x;
            for (u32 l = 0; l < layerCount_; ++l) {
                layers_[index * layerCount_ + l] = l == 0u ? 255u : 0u;
            }
        }
    }
    ++version_;
    buildMesh();
    return true;
}

void Terrain::clear() noexcept
{
    resolution_ = 0u;
    size_ = 0.0f;
    origin_ = Vec3(0.0f, 0.0f, 0.0f);
    layerCount_ = 0u;
    material_ = renderer::TextureId::Grass;
    heights_.clear();
    layers_.clear();
    mesh_.clear();
    ++version_;
}

void Terrain::setMaterial(renderer::TextureId material) noexcept
{
    if (material_ != material) {
        material_ = material;
        ++version_;
    }
}

bool Terrain::setHeights(const std::vector<f32> &heights) noexcept
{
    if (!valid() || heights.size() != heights_.size()) {
        return false;
    }
    for (f32 h : heights) {
        if (!std::isfinite(h)) {
            return false;
        }
    }
    heights_ = heights;
    ++version_;
    buildMesh();
    return true;
}

bool Terrain::setLayers(const std::vector<u8> &layers) noexcept
{
    if (!valid() || layers.size() != layers_.size()) {
        return false;
    }
    layers_ = layers;
    ++version_;
    return true;
}

f32 Terrain::gridHeight(u32 x, u32 z) const noexcept
{
    if (x >= resolution_) {
        x = resolution_ - 1u;
    }
    if (z >= resolution_) {
        z = resolution_ - 1u;
    }
    return heights_[static_cast<usize>(z) * resolution_ + x];
}

f32 Terrain::gridLayer(u32 x, u32 z, u32 layer) const noexcept
{
    if (layer >= layerCount_ || x >= resolution_ || z >= resolution_) {
        return 0.0f;
    }
    const usize index = static_cast<usize>(z) * resolution_ + x;
    return static_cast<f32>(layers_[index * layerCount_ + layer]) / 255.0f;
}

f32 Terrain::heightAt(f32 worldX, f32 worldZ) const noexcept
{
    if (!valid()) {
        return origin_.y;
    }
    const f32 cells = static_cast<f32>(resolution_ - 1u);
    f32 gx = ((worldX - origin_.x) / size_ + 0.5f) * cells;
    f32 gz = ((worldZ - origin_.z) / size_ + 0.5f) * cells;
    gx = clampf(gx, 0.0f, cells);
    gz = clampf(gz, 0.0f, cells);
    const u32 x0 = static_cast<u32>(gx);
    const u32 z0 = static_cast<u32>(gz);
    const u32 x1 = x0 + 1u < resolution_ ? x0 + 1u : x0;
    const u32 z1 = z0 + 1u < resolution_ ? z0 + 1u : z0;
    const f32 tx = gx - static_cast<f32>(x0);
    const f32 tz = gz - static_cast<f32>(z0);
    const f32 h00 = gridHeight(x0, z0);
    const f32 h10 = gridHeight(x1, z0);
    const f32 h01 = gridHeight(x0, z1);
    const f32 h11 = gridHeight(x1, z1);
    const f32 h0 = h00 + (h10 - h00) * tx;
    const f32 h1 = h01 + (h11 - h01) * tx;
    return origin_.y + h0 + (h1 - h0) * tz;
}

Vec3 Terrain::normalAt(f32 worldX, f32 worldZ) const noexcept
{
    if (!valid()) {
        return Vec3(0.0f, 1.0f, 0.0f);
    }
    const f32 eps = size_ / static_cast<f32>(resolution_ - 1u) * 0.5f;
    const f32 hL = heightAt(worldX - eps, worldZ);
    const f32 hR = heightAt(worldX + eps, worldZ);
    const f32 hD = heightAt(worldX, worldZ - eps);
    const f32 hU = heightAt(worldX, worldZ + eps);
    const f32 dx = (hR - hL) / (2.0f * eps);
    const f32 dz = (hU - hD) / (2.0f * eps);
    return normalize(Vec3(-dx, 1.0f, -dz));
}

f32 Terrain::layerAt(f32 worldX, f32 worldZ, u32 layer) const noexcept
{
    if (!valid() || layer >= layerCount_) {
        return 0.0f;
    }
    const f32 cells = static_cast<f32>(resolution_ - 1u);
    f32 gx = ((worldX - origin_.x) / size_ + 0.5f) * cells;
    f32 gz = ((worldZ - origin_.z) / size_ + 0.5f) * cells;
    gx = clampf(gx, 0.0f, cells);
    gz = clampf(gz, 0.0f, cells);
    const u32 x0 = static_cast<u32>(gx);
    const u32 z0 = static_cast<u32>(gz);
    const u32 x1 = x0 + 1u < resolution_ ? x0 + 1u : x0;
    const u32 z1 = z0 + 1u < resolution_ ? z0 + 1u : z0;
    const f32 tx = gx - static_cast<f32>(x0);
    const f32 tz = gz - static_cast<f32>(z0);
    const f32 l00 = gridLayer(x0, z0, layer);
    const f32 l10 = gridLayer(x1, z0, layer);
    const f32 l01 = gridLayer(x0, z1, layer);
    const f32 l11 = gridLayer(x1, z1, layer);
    const f32 l0 = l00 + (l10 - l00) * tx;
    const f32 l1 = l01 + (l11 - l01) * tx;
    return l0 + (l1 - l0) * tz;
}

bool Terrain::sculpt(f32 worldX, f32 worldZ, f32 radius, f32 strength, BrushMode mode) noexcept
{
    if (!valid() || !(radius > 0.0f) || !std::isfinite(worldX) || !std::isfinite(worldZ) ||
        !std::isfinite(strength)) {
        return false;
    }
    const f32 cells = static_cast<f32>(resolution_ - 1u);
    const f32 cellSize = size_ / cells;
    const f32 gx = ((worldX - origin_.x) / size_ + 0.5f) * cells;
    const f32 gz = ((worldZ - origin_.z) / size_ + 0.5f) * cells;
    const f32 gr = radius / cellSize;
    const i32 minX = static_cast<i32>(std::floor(gx - gr));
    const i32 maxX = static_cast<i32>(std::ceil(gx + gr));
    const i32 minZ = static_cast<i32>(std::floor(gz - gr));
    const i32 maxZ = static_cast<i32>(std::ceil(gz + gr));
    bool changed = false;
    for (i32 z = std::max(0, minZ); z <= std::min(static_cast<i32>(resolution_) - 1, maxZ); ++z) {
        for (i32 x = std::max(0, minX); x <= std::min(static_cast<i32>(resolution_) - 1, maxX); ++x) {
            const f32 dx = static_cast<f32>(x) - gx;
            const f32 dz = static_cast<f32>(z) - gz;
            const f32 dist = std::sqrt(dx * dx + dz * dz);
            if (dist > gr) {
                continue;
            }
            const f32 w = smoothFalloff(1.0f - dist / gr);
            const usize index = static_cast<usize>(z) * resolution_ + static_cast<u32>(x);
            f32 &h = heights_[index];
            const f32 before = h;
            if (mode == BrushMode::Raise) {
                h += strength * w;
            } else if (mode == BrushMode::Lower) {
                h -= strength * w;
            } else if (mode == BrushMode::Smooth) {
                f32 sum = 0.0f;
                u32 count = 0u;
                if (x > 0) {
                    sum += heights_[index - 1u];
                    ++count;
                }
                if (x + 1 < static_cast<i32>(resolution_)) {
                    sum += heights_[index + 1u];
                    ++count;
                }
                if (z > 0) {
                    sum += heights_[index - resolution_];
                    ++count;
                }
                if (z + 1 < static_cast<i32>(resolution_)) {
                    sum += heights_[index + resolution_];
                    ++count;
                }
                if (count > 0u) {
                    const f32 avg = sum / static_cast<f32>(count);
                    h += (avg - h) * clampf(strength, 0.0f, 1.0f) * w;
                }
            }
            if (h != before) {
                changed = true;
            }
        }
    }
    if (changed) {
        ++version_;
        buildMesh();
    }
    return changed;
}

bool Terrain::paint(f32 worldX, f32 worldZ, f32 radius, u32 layer, f32 strength) noexcept
{
    if (!valid() || layer >= layerCount_ || !(radius > 0.0f) || !std::isfinite(worldX) ||
        !std::isfinite(worldZ) || !std::isfinite(strength)) {
        return false;
    }
    const f32 cells = static_cast<f32>(resolution_ - 1u);
    const f32 cellSize = size_ / cells;
    const f32 gx = ((worldX - origin_.x) / size_ + 0.5f) * cells;
    const f32 gz = ((worldZ - origin_.z) / size_ + 0.5f) * cells;
    const f32 gr = radius / cellSize;
    const i32 minX = static_cast<i32>(std::floor(gx - gr));
    const i32 maxX = static_cast<i32>(std::ceil(gx + gr));
    const i32 minZ = static_cast<i32>(std::floor(gz - gr));
    const i32 maxZ = static_cast<i32>(std::ceil(gz + gr));
    bool changed = false;
    for (i32 z = std::max(0, minZ); z <= std::min(static_cast<i32>(resolution_) - 1, maxZ); ++z) {
        for (i32 x = std::max(0, minX); x <= std::min(static_cast<i32>(resolution_) - 1, maxX); ++x) {
            const f32 dx = static_cast<f32>(x) - gx;
            const f32 dz = static_cast<f32>(z) - gz;
            const f32 dist = std::sqrt(dx * dx + dz * dz);
            if (dist > gr) {
                continue;
            }
            const f32 w = smoothFalloff(1.0f - dist / gr);
            const f32 add = clampf(strength, 0.0f, 1.0f) * w;
            if (add <= 0.0f) {
                continue;
            }
            const usize index = static_cast<usize>(z) * resolution_ + static_cast<u32>(x);
            u8 *weights = layers_.data() + index * layerCount_;
            const f32 old = static_cast<f32>(weights[layer]) / 255.0f;
            const f32 target = clampf(old + add, 0.0f, 1.0f);
            if (target == old) {
                continue;
            }
            const f32 delta = target - old;
            weights[layer] = static_cast<u8>(target * 255.0f + 0.5f);
            // Keep the other layers below the painted one so the weights stay
            // readable as a blend mask.
            for (u32 l = 0; l < layerCount_; ++l) {
                if (l == layer) {
                    continue;
                }
                const f32 other = static_cast<f32>(weights[l]) / 255.0f;
                const f32 scaled = clampf(other - delta * other, 0.0f, 1.0f);
                weights[l] = static_cast<u8>(scaled * 255.0f + 0.5f);
            }
            changed = true;
        }
    }
    if (changed) {
        ++version_;
    }
    return changed;
}

bool Terrain::raycast(Vec3 origin, Vec3 direction, f32 maxDistance,
                      TerrainRayHit &hit) const noexcept
{
    hit = TerrainRayHit{};
    if (!valid() || maxDistance <= 0.0f) {
        return false;
    }
    const f32 dirLength = length(direction);
    if (dirLength < 1e-8f) {
        return false;
    }
    direction = direction / dirLength;
    const f32 cellSize = size_ / static_cast<f32>(resolution_ - 1u);
    const f32 step = std::fmax(0.05f, std::fmin(cellSize * 0.5f, 0.5f));
    const f32 minX = origin_.x - size_ * 0.5f;
    const f32 maxX = origin_.x + size_ * 0.5f;
    const f32 minZ = origin_.z - size_ * 0.5f;
    const f32 maxZ = origin_.z + size_ * 0.5f;
    auto inside = [&](Vec3 p) noexcept {
        return p.x >= minX && p.x <= maxX && p.z >= minZ && p.z <= maxZ;
    };
    auto above = [&](f32 t) noexcept {
        const Vec3 p = origin + direction * t;
        return p.y - heightAt(p.x, p.z);
    };
    f32 prevT = 0.0f;
    f32 prevDiff = above(0.0f);
    if (inside(origin) && prevDiff <= 0.0f) {
        hit.hit = true;
        hit.distance = 0.0f;
        hit.point = origin;
        hit.normal = normalAt(origin.x, origin.z);
        return true;
    }
    const u32 maxSteps = 8192u;
    for (u32 i = 1u; i <= maxSteps; ++i) {
        const f32 t = static_cast<f32>(i) * step;
        if (t > maxDistance) {
            break;
        }
        const Vec3 p = origin + direction * t;
        if (!inside(p)) {
            prevT = t;
            prevDiff = p.y - heightAt(clampf(p.x, minX, maxX), clampf(p.z, minZ, maxZ));
            continue;
        }
        const f32 diff = p.y - heightAt(p.x, p.z);
        if (diff <= 0.0f && prevDiff > 0.0f) {
            f32 lo = prevT;
            f32 hi = t;
            for (u32 k = 0; k < 20u; ++k) {
                const f32 mid = (lo + hi) * 0.5f;
                if (above(mid) > 0.0f) {
                    lo = mid;
                } else {
                    hi = mid;
                }
            }
            const f32 hitT = (lo + hi) * 0.5f;
            hit.hit = true;
            hit.distance = hitT;
            hit.point = origin + direction * hitT;
            hit.normal = normalAt(hit.point.x, hit.point.z);
            return true;
        }
        prevT = t;
        prevDiff = diff;
    }
    return false;
}

void Terrain::buildChunkLod(u32 chunkX, u32 chunkZ, u32 lod, TerrainChunk &chunk) noexcept
{
    const u32 step = 1u << lod;
    const u32 cells = resolution_ - 1u;
    const u32 startX = chunkX * kTerrainChunkCells;
    const u32 startZ = chunkZ * kTerrainChunkCells;
    const u32 spanX = std::min(kTerrainChunkCells, cells - startX);
    const u32 spanZ = std::min(kTerrainChunkCells, cells - startZ);
    u32 offsetsX[kTerrainChunkCells + 1u]{};
    u32 offsetsZ[kTerrainChunkCells + 1u]{};
    u32 countX = 0u;
    u32 countZ = 0u;
    for (u32 o = 0; o < spanX; o += step) {
        offsetsX[countX++] = o;
    }
    if (countX == 0u || offsetsX[countX - 1u] != spanX) {
        offsetsX[countX++] = spanX;
    }
    for (u32 o = 0; o < spanZ; o += step) {
        offsetsZ[countZ++] = o;
    }
    if (countZ == 0u || offsetsZ[countZ - 1u] != spanZ) {
        offsetsZ[countZ++] = spanZ;
    }

    TerrainRange range;
    range.firstVertex = static_cast<u32>(mesh_.vertices.size());
    range.firstIndex = static_cast<u32>(mesh_.indices.size());
    const f32 cellsF = static_cast<f32>(cells);
    const f32 half = size_ * 0.5f;
    for (u32 iz = 0; iz < countZ; ++iz) {
        for (u32 ix = 0; ix < countX; ++ix) {
            const u32 gx = startX + offsetsX[ix];
            const u32 gz = startZ + offsetsZ[iz];
            const f32 worldX = origin_.x - half + (static_cast<f32>(gx) / cellsF) * size_;
            const f32 worldZ = origin_.z - half + (static_cast<f32>(gz) / cellsF) * size_;
            const f32 worldY = origin_.y + gridHeight(gx, gz);
            renderer::Vertex vertex;
            vertex.position = Vec3(worldX, worldY, worldZ);
            vertex.normal = normalAt(worldX, worldZ);
            vertex.uv = Vec2(worldX * 0.25f, worldZ * 0.25f);
            vertex.tangent = Vec3(1.0f, 0.0f, 0.0f);
            vertex.tangentSign = 1.0f;
            mesh_.vertices.push_back(vertex);
        }
    }
    for (u32 iz = 0; iz + 1u < countZ; ++iz) {
        for (u32 ix = 0; ix + 1u < countX; ++ix) {
            const u32 i0 = iz * countX + ix;
            const u32 i1 = i0 + 1u;
            const u32 i2 = i0 + countX;
            const u32 i3 = i2 + 1u;
            mesh_.indices.push_back(i0);
            mesh_.indices.push_back(i2);
            mesh_.indices.push_back(i1);
            mesh_.indices.push_back(i1);
            mesh_.indices.push_back(i2);
            mesh_.indices.push_back(i3);
        }
    }
    range.vertexCount = static_cast<u32>(mesh_.vertices.size()) - range.firstVertex;
    range.indexCount = static_cast<u32>(mesh_.indices.size()) - range.firstIndex;
    chunk.ranges[lod] = range;
}

void Terrain::buildMesh() noexcept
{
    mesh_.clear();
    if (!valid()) {
        return;
    }
    const u32 cells = resolution_ - 1u;
    mesh_.chunkCountX = (cells + kTerrainChunkCells - 1u) / kTerrainChunkCells;
    mesh_.chunkCountZ = mesh_.chunkCountX;
    mesh_.chunks.resize(static_cast<usize>(mesh_.chunkCountX) * mesh_.chunkCountZ);
    const f32 cellsF = static_cast<f32>(cells);
    const f32 half = size_ * 0.5f;
    for (u32 cz = 0; cz < mesh_.chunkCountZ; ++cz) {
        for (u32 cx = 0; cx < mesh_.chunkCountX; ++cx) {
            TerrainChunk &chunk = mesh_.chunks[static_cast<usize>(cz) * mesh_.chunkCountX + cx];
            chunk = TerrainChunk{};
            chunk.x = cx;
            chunk.z = cz;
            const u32 startX = cx * kTerrainChunkCells;
            const u32 startZ = cz * kTerrainChunkCells;
            const u32 spanX = std::min(kTerrainChunkCells, cells - startX);
            const u32 spanZ = std::min(kTerrainChunkCells, cells - startZ);
            const f32 centerGx = static_cast<f32>(startX) + static_cast<f32>(spanX) * 0.5f;
            const f32 centerGz = static_cast<f32>(startZ) + static_cast<f32>(spanZ) * 0.5f;
            chunk.centerX = origin_.x - half + (centerGx / cellsF) * size_;
            chunk.centerZ = origin_.z - half + (centerGz / cellsF) * size_;
            bool first = true;
            for (u32 z = startZ; z <= startZ + spanZ; ++z) {
                for (u32 x = startX; x <= startX + spanX; ++x) {
                    const f32 y = origin_.y + gridHeight(x, z);
                    if (first) {
                        chunk.minY = y;
                        chunk.maxY = y;
                        first = false;
                    } else {
                        chunk.minY = std::fmin(chunk.minY, y);
                        chunk.maxY = std::fmax(chunk.maxY, y);
                    }
                }
            }
            for (u32 lod = 0; lod < kTerrainLodCount; ++lod) {
                buildChunkLod(cx, cz, lod, chunk);
            }
            chunk.lod = 0u;
            chunk.active = chunk.ranges[0];
        }
    }
}

f32 Terrain::lodThreshold(u32 lod) noexcept
{
    if (lod == 0u) {
        return 24.0f;
    }
    if (lod == 1u) {
        return 56.0f;
    }
    return 1.0e9f;
}

u32 Terrain::lodForDistance(f32 distance, u32 currentLod, f32 hysteresis) const noexcept
{
    if (currentLod >= kTerrainLodCount) {
        currentLod = kTerrainLodCount - 1u;
    }
    const f32 h = std::fmax(0.0f, hysteresis);
    u32 lod = currentLod;
    // Move down (finer) only after crossing the threshold minus hysteresis.
    while (lod > 0u && distance < lodThreshold(lod - 1u) - h) {
        --lod;
    }
    // Move up (coarser) only after crossing the threshold plus hysteresis.
    while (lod + 1u < kTerrainLodCount && distance > lodThreshold(lod) + h) {
        ++lod;
    }
    return lod;
}

void Terrain::updateLod(Vec3 cameraPosition, f32 hysteresis) noexcept
{
    for (TerrainChunk &chunk : mesh_.chunks) {
        const f32 dx = cameraPosition.x - chunk.centerX;
        const f32 dz = cameraPosition.z - chunk.centerZ;
        const f32 distance = std::sqrt(dx * dx + dz * dz);
        const u32 lod = lodForDistance(distance, chunk.lod, hysteresis);
        if (lod != chunk.lod) {
            chunk.lod = lod;
            chunk.active = chunk.ranges[lod];
        }
    }
}

u32 Terrain::activeChunkCount() const noexcept
{
    return static_cast<u32>(mesh_.chunks.size());
}

const TerrainChunk *Terrain::activeChunk(u32 index) const noexcept
{
    if (index >= mesh_.chunks.size()) {
        return nullptr;
    }
    return &mesh_.chunks[index];
}

} // namespace apex::terrain
