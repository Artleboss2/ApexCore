#include "renderer/renderer.h"

#include <cmath>

#include "core/arena.h"
#include "core/world.h"

namespace apex::renderer {

namespace {

// Exact sRGB transfer function, input side: 8-bit sRGB in, linear light out.
f32 srgbToLinear(f32 c) noexcept
{
    return c <= 0.04045f ? c * (1.0f / 12.92f)
                         : std::pow((c + 0.055f) * (1.0f / 1.055f), 2.4f);
}

} // namespace

LinearAtlas *buildLinearAtlas(memory::ArenaAllocator &arena, const u32 *srgbAtlas) noexcept
{
    if (srgbAtlas == nullptr) {
        return nullptr;
    }

    // Total texels of the chain: 256^2 + 128^2 + ... + 4^2.
    u32 totalTexels = 0;
    for (u32 level = 0; level < kAtlasMipCount; ++level) {
        totalTexels += (kAtlasSize >> level) * (kAtlasSize >> level);
    }

    LinearAtlas *atlas = arena.allocateArray<LinearAtlas>(1);
    f32 *pixels = arena.allocateArray<f32>(static_cast<usize>(totalTexels) * 4u);
    f32 *normalPixels = arena.allocateArray<f32>(static_cast<usize>(totalTexels) * 4u);
    if (atlas == nullptr || pixels == nullptr || normalPixels == nullptr) {
        return nullptr;
    }
    *atlas = LinearAtlas{};
    atlas->pixels = pixels;
    atlas->normalPixels = normalPixels;

    // 8-bit input table: one decode per possible texel value.
    f32 decode[256];
    for (u32 i = 0; i < 256u; ++i) {
        decode[i] = srgbToLinear(static_cast<f32>(i) * (1.0f / 255.0f));
    }

    u32 offset = 0;
    for (u32 level = 0; level < kAtlasMipCount; ++level) {
        atlas->levelOffset[level] = offset;
        atlas->levelSize[level] = kAtlasSize >> level;
        offset += (kAtlasSize >> level) * (kAtlasSize >> level);
    }

    // Level 0: decode every texel of the 8-bit sRGB atlas to linear.
    const u32 texels0 = kAtlasSize * kAtlasSize;
    for (u32 i = 0; i < texels0; ++i) {
        const u32 texel = srgbAtlas[i];
        // RGBA f32: 16 bytes per texel, so SSE loads one texel in one move.
        pixels[i * 4u + 0u] = decode[(texel >> 16) & 0xFFu];
        pixels[i * 4u + 1u] = decode[(texel >> 8) & 0xFFu];
        pixels[i * 4u + 2u] = decode[texel & 0xFFu];
        pixels[i * 4u + 3u] = 1.0f;
    }

    // Mip chain: each level is the 2x2 box average of the level above, in
    // linear light. Tiles stay separate so sampling wraps inside one tile.
    for (u32 level = 1; level < kAtlasMipCount; ++level) {
        const u32 size = kAtlasSize >> level;
        const u32 tile = kTileSize >> level;
        const u32 prevSize = kAtlasSize >> (level - 1u);
        const u32 prevTile = kTileSize >> (level - 1u);
        const f32 *src = pixels + static_cast<usize>(atlas->levelOffset[level - 1u]) * 4u;
        f32 *dst = pixels + static_cast<usize>(atlas->levelOffset[level]) * 4u;
        for (u32 ty = 0; ty < size; ++ty) {
            for (u32 tx = 0; tx < size; ++tx) {
                const u32 tileId = (ty / tile) * 4u + (tx / tile);
                const u32 localY = (ty % tile) * 2u;
                const u32 localX = (tx % tile) * 2u;
                const u32 baseX = (tileId % 4u) * prevTile;
                const u32 baseY = (tileId / 4u) * prevTile;
                f32 r = 0.0f;
                f32 g = 0.0f;
                f32 b = 0.0f;
                for (u32 oy = 0; oy < 2u; ++oy) {
                    for (u32 ox = 0; ox < 2u; ++ox) {
                        const usize i = static_cast<usize>((baseY + localY + oy) * prevSize +
                                                           baseX + localX + ox) * 4u;
                        r += src[i + 0u];
                        g += src[i + 1u];
                        b += src[i + 2u];
                    }
                }
                const usize o = static_cast<usize>(ty * size + tx) * 4u;
                dst[o + 0u] = r * 0.25f;
                dst[o + 1u] = g * 0.25f;
                dst[o + 2u] = b * 0.25f;
                dst[o + 3u] = 1.0f;
            }
        }
    }

    // Tangent-space normal atlas: derived from the luminance of each tile as a
    // height field, then a tile-aware box-filtered mip chain (signed xyz, the
    // shader renormalizes after filtering). Level 0 uses finite differences
    // inside the tile with wrapping, so brick mortar, wood grain, grass and
    // asphalt get bumps without an image file.
    for (u32 tileId = 0; tileId < 16u; ++tileId) {
        const u32 tileX = (tileId % 4u) * kTileSize;
        const u32 tileY = (tileId / 4u) * kTileSize;
        for (u32 y = 0; y < kTileSize; ++y) {
            for (u32 x = 0; x < kTileSize; ++x) {
                f32 nx = 0.0f;
                f32 ny = 0.0f;
                f32 nz = 1.0f;
                if (tileId < kTextureCount) {
                    auto height = [&](u32 lx, u32 ly) noexcept {
                        const u32 px = tileX + (lx & (kTileSize - 1u));
                        const u32 py = tileY + (ly & (kTileSize - 1u));
                        const f32 *p = pixels + static_cast<usize>(py * kAtlasSize + px) * 4u;
                        const f32 luma = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
                        return 1.0f - luma;
                    };
                    const f32 hL = height(x + kTileSize - 1u, y);
                    const f32 hR = height(x + 1u, y);
                    const f32 hU = height(x, y + kTileSize - 1u);
                    const f32 hD = height(x, y + 1u);
                    const f32 scale = 4.0f;
                    const Vec3 n = normalize(Vec3(-(hR - hL) * scale,
                                                  -(hD - hU) * scale, 1.0f));
                    nx = n.x;
                    ny = n.y;
                    nz = n.z;
                }
                const usize o = static_cast<usize>((tileY + y) * kAtlasSize + tileX + x) * 4u;
                normalPixels[o + 0u] = nx;
                normalPixels[o + 1u] = ny;
                normalPixels[o + 2u] = nz;
                normalPixels[o + 3u] = 0.0f;
            }
        }
    }
    for (u32 level = 1; level < kAtlasMipCount; ++level) {
        const u32 size = kAtlasSize >> level;
        const u32 tile = kTileSize >> level;
        const u32 prevSize = kAtlasSize >> (level - 1u);
        const u32 prevTile = kTileSize >> (level - 1u);
        const f32 *src =
            normalPixels + static_cast<usize>(atlas->levelOffset[level - 1u]) * 4u;
        f32 *dst = normalPixels + static_cast<usize>(atlas->levelOffset[level]) * 4u;
        for (u32 ty = 0; ty < size; ++ty) {
            for (u32 tx = 0; tx < size; ++tx) {
                const u32 tileId = (ty / tile) * 4u + (tx / tile);
                const u32 localY = (ty % tile) * 2u;
                const u32 localX = (tx % tile) * 2u;
                const u32 baseX = (tileId % 4u) * prevTile;
                const u32 baseY = (tileId / 4u) * prevTile;
                f32 r = 0.0f;
                f32 g = 0.0f;
                f32 b = 0.0f;
                for (u32 oy = 0; oy < 2u; ++oy) {
                    for (u32 ox = 0; ox < 2u; ++ox) {
                        const usize i = static_cast<usize>((baseY + localY + oy) * prevSize +
                                                           baseX + localX + ox) * 4u;
                        r += src[i + 0u];
                        g += src[i + 1u];
                        b += src[i + 2u];
                    }
                }
                const usize o = static_cast<usize>(ty * size + tx) * 4u;
                dst[o + 0u] = r * 0.25f;
                dst[o + 1u] = g * 0.25f;
                dst[o + 2u] = b * 0.25f;
                dst[o + 3u] = 0.0f;
            }
        }
    }

    return atlas;
}

bool Renderer::init(memory::ArenaAllocator &arena, u32 maxCommands) noexcept
{
    commands_ = arena.allocateArray<RenderCommand>(maxCommands);
    if (commands_ == nullptr) {
        return false;
    }
    maxCommands_ = maxCommands;
    return true;
}

void Renderer::begin(Vec3 clearColor) noexcept
{
    count_ = 0;
    overflowed_ = false;
    clearColor_ = packColor(clearColor);

    RenderCommand &clear = commands_[count_++];
    clear = RenderCommand{};
    clear.type = static_cast<u32>(CommandType::Clear);
    clear.color = clearColor_;

    RenderCommand &pipeline = commands_[count_++];
    pipeline = RenderCommand{};
    pipeline.type = static_cast<u32>(CommandType::SetPipeline);
    pipeline.mesh = 0; // the only pipeline: lit, textured, opaque
}

void Renderer::draw(const Geometry &geometry, MeshId mesh, TextureId texture, u32 color,
                    const Mat4 &model, const Mat4 &viewProjection, Vec2 uvScale,
                    f32 uvMeters, const Material &material) noexcept
{
    // Two commands are reserved for the frame markers, one for the present.
    if (count_ + 2 >= maxCommands_) {
        overflowed_ = true;
        return;
    }

    const u32 meshIndex = static_cast<u32>(mesh);
    if (meshIndex >= kMeshCount) {
        return;
    }
    const MeshRange &range = geometry.meshes[meshIndex];
    if (range.indexCount == 0) {
        return;
    }

    const Mat4 mvp = viewProjection * model;

    // View culling: the entity centre must land inside the clip volume. Huge
    // objects (a 400 m ground plane) skip the test: their centre is usually far
    // outside the view even when they cover the screen.
    const f32 columnX = std::sqrt(model.m[0] * model.m[0] + model.m[1] * model.m[1] +
                                  model.m[2] * model.m[2]);
    const f32 columnY = std::sqrt(model.m[4] * model.m[4] + model.m[5] * model.m[5] +
                                  model.m[6] * model.m[6]);
    const f32 columnZ = std::sqrt(model.m[8] * model.m[8] + model.m[9] * model.m[9] +
                                  model.m[10] * model.m[10]);
    const f32 maxScale = std::fmax(columnX, std::fmax(columnY, columnZ));

    // The mesh knows its own size: the entity scale alone says nothing about a
    // baked mesh (the track is 50 m across and has a scale of 1).
    const f32 meshRadius = geometry.meshRadius[meshIndex] > 0.0f
                               ? geometry.meshRadius[meshIndex]
                               : 1.0f;
    const f32 extent = maxScale * meshRadius;
    if (extent <= 24.0f) {
        const Vec4 centre = transform(mvp, Vec4(0.0f, 0.0f, 0.0f, 1.0f));
        // Margin in clip space: the full bounding radius, so an object near the
        // edge of the screen is never rejected before its pixels are tested.
        const f32 radius = extent;
        if (centre.w <= 0.001f || centre.x < -(centre.w + radius) ||
            centre.x > (centre.w + radius) || centre.y < -(centre.w + radius) ||
            centre.y > (centre.w + radius) || centre.z < -(centre.w + radius) ||
            centre.z > (centre.w + radius)) {
            return;
        }
    }

    RenderCommand &command = commands_[count_++];
    command = RenderCommand{};
    command.type = static_cast<u32>(CommandType::DrawIndexed);
    command.mesh = meshIndex;
    command.texture = static_cast<u32>(texture);
    command.color = color;
    command.indexCount = range.indexCount;
    command.firstIndex = range.firstIndex;
    // Baked indices are absolute into the shared array: no base vertex.
    command.firstVertex = 0;
    command.instanceCount = 1;
    command.uvScaleX = uvScale.x > 0.0f ? uvScale.x : 1.0f;
    command.uvScaleY = uvScale.y > 0.0f ? uvScale.y : 1.0f;
    command.uvMeters = uvMeters > 0.01f ? uvMeters : 1.0f;
    command.roughness = material.roughness;
    command.metallic = material.metallic;
    command.emissiveR = material.emissive.x;
    command.emissiveG = material.emissive.y;
    command.emissiveB = material.emissive.z;
    materialPolygonOffset(texture, command.polygonOffsetFactor, command.polygonOffsetUnits);
    for (u32 i = 0; i < 16; ++i) {
        command.mvp[i] = mvp.m[i];
        command.model[i] = model.m[i];
    }
}

void Renderer::drawRange(u32 firstVertex, u32 firstIndex, u32 indexCount, TextureId texture,
                         u32 color, const Mat4 &model, const Mat4 &viewProjection,
                         Vec2 uvScale) noexcept
{
    if (count_ + 2 >= maxCommands_ || indexCount == 0) {
        if (count_ + 2 >= maxCommands_) {
            overflowed_ = true;
        }
        return;
    }

    const Mat4 mvp = viewProjection * model;

    RenderCommand &command = commands_[count_++];
    command = RenderCommand{};
    command.type = static_cast<u32>(CommandType::DrawIndexed);
    command.mesh = 0;
    command.texture = static_cast<u32>(texture);
    command.color = color;
    command.indexCount = indexCount;
    command.firstIndex = firstIndex;
    command.firstVertex = firstVertex;
    command.instanceCount = 1;
    command.uvScaleX = uvScale.x > 0.0f ? uvScale.x : 1.0f;
    command.uvScaleY = uvScale.y > 0.0f ? uvScale.y : 1.0f;
    command.roughness = materialRoughness(texture);
    command.metallic = materialMetallic(texture);
    const Vec3 emissive = materialEmissive(texture);
    command.emissiveR = emissive.x;
    command.emissiveG = emissive.y;
    command.emissiveB = emissive.z;
    materialPolygonOffset(texture, command.polygonOffsetFactor, command.polygonOffsetUnits);
    for (u32 i = 0; i < 16; ++i) {
        command.mvp[i] = mvp.m[i];
        command.model[i] = model.m[i];
    }
}

void Renderer::end() noexcept
{
    if (count_ < maxCommands_) {
        RenderCommand &present = commands_[count_++];
        present = RenderCommand{};
        present.type = static_cast<u32>(CommandType::Present);
        return;
    }
    overflowed_ = true;
}

} // namespace apex::renderer
