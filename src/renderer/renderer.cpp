#include "renderer/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "backend_cpu/cpu_raster.h"
#include "core/arena.h"
#include "core/world.h"

namespace apex::renderer {

const char *alphaModeName(AlphaMode mode) noexcept
{
    switch (mode) {
    case AlphaMode::Mask:
        return "mask";
    case AlphaMode::Blend:
        return "blend";
    case AlphaMode::Opaque:
    default:
        return "opaque";
    }
}

bool parseAlphaMode(const char *name, AlphaMode &out) noexcept
{
    if (name == nullptr) {
        return false;
    }
    if (std::strcmp(name, "opaque") == 0) {
        out = AlphaMode::Opaque;
    } else if (std::strcmp(name, "mask") == 0) {
        out = AlphaMode::Mask;
    } else if (std::strcmp(name, "blend") == 0) {
        out = AlphaMode::Blend;
    } else {
        return false;
    }
    return true;
}

const char *materialPresetName(MaterialPreset preset) noexcept
{
    switch (preset) {
    case MaterialPreset::Foliage:
        return "foliage";
    case MaterialPreset::Water:
        return "water";
    case MaterialPreset::Emissive:
        return "emissive";
    case MaterialPreset::Glass:
        return "glass";
    case MaterialPreset::DefaultPbr:
    default:
        return "default";
    }
}

bool parseMaterialPreset(const char *name, MaterialPreset &out) noexcept
{
    if (name == nullptr) {
        return false;
    }
    if (std::strcmp(name, "default") == 0 || std::strcmp(name, "pbr") == 0) {
        out = MaterialPreset::DefaultPbr;
    } else if (std::strcmp(name, "foliage") == 0) {
        out = MaterialPreset::Foliage;
    } else if (std::strcmp(name, "water") == 0) {
        out = MaterialPreset::Water;
    } else if (std::strcmp(name, "emissive") == 0) {
        out = MaterialPreset::Emissive;
    } else if (std::strcmp(name, "glass") == 0) {
        out = MaterialPreset::Glass;
    } else {
        return false;
    }
    return true;
}

Material materialPreset(MaterialPreset preset) noexcept
{
    Material m;
    m.preset = preset;
    switch (preset) {
    case MaterialPreset::Foliage:
        m.roughness = 0.82f;
        m.metallic = 0.0f;
        m.alphaMode = AlphaMode::Mask;
        m.alphaCutoff = 0.5f;
        m.opacity = 1.0f;
        m.doubleSided = true;
        m.emissiveIntensity = 1.0f;
        break;
    case MaterialPreset::Water:
        m.roughness = 0.08f;
        m.metallic = 0.15f;
        m.alphaMode = AlphaMode::Blend;
        m.alphaCutoff = 0.5f;
        m.opacity = 0.72f;
        m.doubleSided = true;
        m.emissiveIntensity = 1.0f;
        break;
    case MaterialPreset::Emissive:
        m.roughness = 0.45f;
        m.metallic = 0.0f;
        m.emissive = Vec3(1.0f, 0.72f, 0.32f);
        m.emissiveIntensity = 4.0f;
        m.alphaMode = AlphaMode::Opaque;
        break;
    case MaterialPreset::Glass:
        m.roughness = 0.05f;
        m.metallic = 0.0f;
        m.alphaMode = AlphaMode::Blend;
        m.opacity = 0.35f;
        m.doubleSided = true;
        m.emissiveIntensity = 1.0f;
        break;
    case MaterialPreset::DefaultPbr:
    default:
        m.roughness = 0.65f;
        m.metallic = 0.0f;
        m.alphaMode = AlphaMode::Opaque;
        m.opacity = 1.0f;
        m.emissiveIntensity = 1.0f;
        break;
    }
    return m;
}

void TexturePageRegistry::clear() noexcept
{
    count_ = 0;
    for (TexturePage &page : pages_) {
        page = TexturePage{};
    }
}

bool TexturePageRegistry::add(const TexturePage &page) noexcept
{
    if (page.id == 0u || page.width == 0u || page.height == 0u || page.mipCount == 0u ||
        page.pixels == nullptr) {
        return false;
    }
    for (u32 i = 0; i < count_; ++i) {
        if (pages_[i].id == page.id) {
            pages_[i] = page;
            return true;
        }
    }
    if (count_ >= kMaxTexturePages) {
        return false;
    }
    pages_[count_++] = page;
    return true;
}

const TexturePage *TexturePageRegistry::find(u32 id) const noexcept
{
    for (u32 i = 0; i < count_; ++i) {
        if (pages_[i].id == id) {
            return &pages_[i];
        }
    }
    return nullptr;
}

const TexturePage *TexturePageRegistry::at(u32 index) const noexcept
{
    return index < count_ ? &pages_[index] : nullptr;
}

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

namespace {

bool boxCulledByFrustum(const Vec3 &mn, const Vec3 &mx, const Mat4 &mvp) noexcept
{
    bool outLeft = true;
    bool outRight = true;
    bool outBottom = true;
    bool outTop = true;
    bool outBehind = true;
    for (u32 c = 0u; c < 8u; ++c) {
        const Vec3 p((c & 1u) != 0u ? mx.x : mn.x, (c & 2u) != 0u ? mx.y : mn.y,
                     (c & 4u) != 0u ? mx.z : mn.z);
        const Vec4 clip = transform(mvp, Vec4(p.x, p.y, p.z, 1.0f));
        if (clip.x + clip.w >= 0.0f) {
            outLeft = false;
        }
        if (clip.w - clip.x >= 0.0f) {
            outRight = false;
        }
        if (clip.y + clip.w >= 0.0f) {
            outBottom = false;
        }
        if (clip.w - clip.y >= 0.0f) {
            outTop = false;
        }
        if (clip.w > 0.001f) {
            outBehind = false;
        }
    }
    return outLeft || outRight || outBottom || outTop || outBehind;
}

// Fraction of the screen covered by the projected local bounding box, in
// [0, 1] where 1 covers the full width or height. A box partly behind the eye
// counts as full screen so the highest LOD stays active near the camera.
f32 projectedBoxFraction(const Vec3 &mn, const Vec3 &mx, const Mat4 &mvp) noexcept
{
    f32 minX = 1e30f;
    f32 maxX = -1e30f;
    f32 minY = 1e30f;
    f32 maxY = -1e30f;
    for (u32 c = 0u; c < 8u; ++c) {
        const Vec3 p((c & 1u) != 0u ? mx.x : mn.x, (c & 2u) != 0u ? mx.y : mn.y,
                     (c & 4u) != 0u ? mx.z : mn.z);
        const Vec4 clip = transform(mvp, Vec4(p.x, p.y, p.z, 1.0f));
        if (clip.w <= 0.001f) {
            return 1.0f;
        }
        const f32 nx = clip.x / clip.w;
        const f32 ny = clip.y / clip.w;
        minX = nx < minX ? nx : minX;
        maxX = nx > maxX ? nx : maxX;
        minY = ny < minY ? ny : minY;
        maxY = ny > maxY ? ny : maxY;
    }
    const f32 w = maxX - minX;
    const f32 h = maxY - minY;
    const f32 extent = w > h ? w : h;
    return extent * 0.5f;
}

} // namespace

bool Renderer::init(memory::ArenaAllocator &arena, u32 maxCommands, u32 maxInstances) noexcept
{
    if (maxCommands == 0u) {
        return false;
    }
    if (maxInstances == 0u) {
        maxInstances = maxCommands;
    }
    commands_ = arena.allocateArray<RenderCommand>(maxCommands);
    instances_ = arena.allocateArray<InstanceTransform>(maxInstances);
    hashSize_ = 16u;
    while (hashSize_ < maxCommands * 2u) {
        hashSize_ <<= 1u;
    }
    hashTable_ = arena.allocateArray<u32>(hashSize_);
    batchRep_ = arena.allocateArray<u32>(maxCommands);
    batchCount_ = arena.allocateArray<u32>(maxCommands);
    batchOffset_ = arena.allocateArray<u32>(maxCommands);
    batchCursor_ = arena.allocateArray<u32>(maxCommands);
    commandBatch_ = arena.allocateArray<u32>(maxCommands);
    if (commands_ == nullptr || instances_ == nullptr || hashTable_ == nullptr ||
        batchRep_ == nullptr || batchCount_ == nullptr || batchOffset_ == nullptr ||
        batchCursor_ == nullptr || commandBatch_ == nullptr) {
        return false;
    }
    maxCommands_ = maxCommands;
    maxInstances_ = maxInstances;
    return true;
}

void Renderer::begin(Vec3 clearColor) noexcept
{
    count_ = 0;
    overflowed_ = false;
    clearColor_ = packColor(clearColor);
    stats_ = RenderStats{};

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

    // Box culling: transform the 8 corners of the local mesh bounding box and
    // reject the draw only when the whole box is outside one clip plane (left,
    // right, bottom, top) or fully behind the eye. A centre-only test would
    // reject a huge ground plane whose centre is off screen even when it still
    // covers the view.
    if (boxCulledByFrustum(geometry.meshBoundsMin[meshIndex],
                           geometry.meshBoundsMax[meshIndex], mvp)) {
        ++stats_.culledBoxes;
        return;
    }
    ++stats_.drawsSubmitted;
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
    command.flags = 0;
    command.uvScaleX = (uvScale.x > 0.0f ? uvScale.x : 1.0f) *
                      (material.uvScale.x > 0.0f ? material.uvScale.x : 1.0f);
    command.uvScaleY = (uvScale.y > 0.0f ? uvScale.y : 1.0f) *
                      (material.uvScale.y > 0.0f ? material.uvScale.y : 1.0f);
    command.uvMeters = uvMeters > 0.01f ? uvMeters : 1.0f;
    command.roughness = material.roughness;
    command.metallic = material.metallic;
    command.emissiveR = material.emissive.x;
    command.emissiveG = material.emissive.y;
    command.emissiveB = material.emissive.z;
    command.alphaMode = static_cast<u32>(material.alphaMode);
    command.preset = static_cast<u32>(material.preset);
    command.alphaCutoff = material.alphaCutoff;
    command.opacity = material.opacity;
    command.emissiveIntensity = material.emissiveIntensity;
    command.animTime = material.time;
    if (material.alphaMode == AlphaMode::Mask) {
        command.flags |= kRenderAlphaMask;
    } else if (material.alphaMode == AlphaMode::Blend) {
        command.flags |= kRenderAlphaBlend;
    }
    if (material.doubleSided) {
        command.flags |= kRenderDoubleSided;
    }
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
    ++stats_.drawsSubmitted;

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
    command.flags = 0;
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

void Renderer::drawImported(u32 firstVertex, u32 firstIndex, u32 indexCount, u32 texture,
                            u32 color, const Mat4 &model, const Mat4 &viewProjection,
                            const Material &material, bool doubleSided) noexcept
{
    if (count_ + 2 >= maxCommands_) {
        overflowed_ = true;
        return;
    }
    if (indexCount == 0u) {
        return;
    }
    const Mat4 mvp = viewProjection * model;
    ++stats_.drawsSubmitted;
    RenderCommand &command = commands_[count_++];
    command = RenderCommand{};
    command.type = static_cast<u32>(CommandType::DrawIndexed);
    command.mesh = 0;
    command.texture = texture;
    command.color = color;
    command.indexCount = indexCount;
    command.firstIndex = firstIndex;
    command.firstVertex = firstVertex;
    command.instanceCount = 1;
    command.flags = kRenderImportedMesh | kRenderKeepUv;
    if (doubleSided || material.doubleSided) {
        command.flags |= kRenderDoubleSided;
    }
    if (isRuntimeTexture(texture)) {
        command.flags |= kRenderRuntimeTexture;
    }
    command.uvScaleX = material.uvScale.x > 0.0f ? material.uvScale.x : 1.0f;
    command.uvScaleY = material.uvScale.y > 0.0f ? material.uvScale.y : 1.0f;
    command.uvMeters = 1.0f;
    command.polygonOffsetFactor = 0.0f;
    command.polygonOffsetUnits = 0.0f;
    command.roughness = material.roughness;
    command.metallic = material.metallic;
    command.emissiveR = material.emissive.x;
    command.emissiveG = material.emissive.y;
    command.emissiveB = material.emissive.z;
    command.alphaMode = static_cast<u32>(material.alphaMode);
    command.preset = static_cast<u32>(material.preset);
    command.alphaCutoff = material.alphaCutoff;
    command.opacity = material.opacity;
    command.emissiveIntensity = material.emissiveIntensity;
    command.animTime = material.time;
    if (material.alphaMode == AlphaMode::Mask) {
        command.flags |= kRenderAlphaMask;
    } else if (material.alphaMode == AlphaMode::Blend) {
        command.flags |= kRenderAlphaBlend;
    }
    if (material.doubleSided) {
        command.flags |= kRenderDoubleSided;
    }
    for (u32 i = 0; i < 16; ++i) {
        command.mvp[i] = mvp.m[i];
        command.model[i] = model.m[i];
    }
}

void Renderer::drawImportedLod(const LodRange *lods, u32 lodCount, u32 texture, u32 color,
                               const Mat4 &model, const Mat4 &viewProjection,
                               const Material &material, bool doubleSided) noexcept
{
    if (lods == nullptr || lodCount == 0u) {
        return;
    }
    const Mat4 mvp = viewProjection * model;
    const u32 level = selectLod(lods[0].boundsMin, lods[0].boundsMax, model,
                                viewProjection, lodCount);
    if (boxCulledByFrustum(lods[level].boundsMin, lods[level].boundsMax, mvp)) {
        ++stats_.culledBoxes;
        return;
    }
    ++stats_.lodSelected[level < 4u ? level : 3u];
    if (count_ + 2 >= maxCommands_) {
        overflowed_ = true;
        return;
    }
    const LodRange &range = lods[level];
    if (range.indexCount == 0u) {
        return;
    }
    ++stats_.drawsSubmitted;
    RenderCommand &command = commands_[count_++];
    command = RenderCommand{};
    command.type = static_cast<u32>(CommandType::DrawIndexed);
    command.mesh = 0;
    command.texture = texture;
    command.color = color;
    command.indexCount = range.indexCount;
    command.firstIndex = range.firstIndex;
    command.firstVertex = range.firstVertex;
    command.instanceCount = 1;
    command.flags = kRenderImportedMesh | kRenderKeepUv;
    if (doubleSided || material.doubleSided) {
        command.flags |= kRenderDoubleSided;
    }
    if (isRuntimeTexture(texture)) {
        command.flags |= kRenderRuntimeTexture;
    }
    command.uvScaleX = material.uvScale.x > 0.0f ? material.uvScale.x : 1.0f;
    command.uvScaleY = material.uvScale.y > 0.0f ? material.uvScale.y : 1.0f;
    command.uvMeters = 1.0f;
    command.roughness = material.roughness;
    command.metallic = material.metallic;
    command.emissiveR = material.emissive.x;
    command.emissiveG = material.emissive.y;
    command.emissiveB = material.emissive.z;
    command.alphaMode = static_cast<u32>(material.alphaMode);
    command.preset = static_cast<u32>(material.preset);
    command.alphaCutoff = material.alphaCutoff;
    command.opacity = material.opacity;
    command.emissiveIntensity = material.emissiveIntensity;
    command.animTime = material.time;
    if (material.alphaMode == AlphaMode::Mask) {
        command.flags |= kRenderAlphaMask;
    } else if (material.alphaMode == AlphaMode::Blend) {
        command.flags |= kRenderAlphaBlend;
    }
    for (u32 i = 0; i < 16; ++i) {
        command.mvp[i] = mvp.m[i];
        command.model[i] = model.m[i];
    }
}

u32 Renderer::selectLod(const Vec3 &boundsMin, const Vec3 &boundsMax, const Mat4 &model,
                         const Mat4 &viewProjection, u32 lodCount) noexcept
{
    if (lodCount <= 1u) {
        return 0u;
    }
    const Mat4 mvp = viewProjection * model;
    const f32 fraction = projectedBoxFraction(boundsMin, boundsMax, mvp);
    if (fraction < kLodScreenSize0) {
        if (lodCount > 2u && fraction < kLodScreenSize1) {
            return lodCount > 3u ? 2u : lodCount - 1u;
        }
        return 1u;
    }
    return 0u;
}

bool Renderer::sameBatchState(const RenderCommand &a, const RenderCommand &b) noexcept
{
    return a.mesh == b.mesh && a.texture == b.texture && a.color == b.color &&
           a.indexCount == b.indexCount && a.firstIndex == b.firstIndex &&
           a.firstVertex == b.firstVertex && a.flags == b.flags &&
           a.uvScaleX == b.uvScaleX && a.uvScaleY == b.uvScaleY &&
           a.uvMeters == b.uvMeters && a.polygonOffsetFactor == b.polygonOffsetFactor &&
           a.polygonOffsetUnits == b.polygonOffsetUnits && a.roughness == b.roughness &&
           a.metallic == b.metallic && a.emissiveR == b.emissiveR &&
           a.emissiveG == b.emissiveG && a.emissiveB == b.emissiveB &&
           a.alphaMode == b.alphaMode && a.preset == b.preset &&
           a.materialId == b.materialId && a.alphaCutoff == b.alphaCutoff &&
           a.opacity == b.opacity && a.emissiveIntensity == b.emissiveIntensity &&
           a.animTime == b.animTime;
}

void Renderer::batchCommands() noexcept
{
    if (commands_ == nullptr || hashTable_ == nullptr || maxCommands_ == 0u) {
        return;
    }
    std::memset(hashTable_, 0xFF, static_cast<usize>(hashSize_) * sizeof(u32));
    u32 batchTotal = 0u;
    u32 instanceTotal = 0u;
    auto hashCommand = [](const RenderCommand &c) noexcept -> u32 {
        u32 h = 2166136261u;
        auto mix = [&h](u32 v) noexcept {
            h ^= v;
            h *= 16777619u;
        };
        auto mixFloat = [&mix](f32 v) noexcept {
            u32 bits = 0u;
            std::memcpy(&bits, &v, sizeof(bits));
            mix(bits);
        };
        mix(c.mesh);
        mix(c.texture);
        mix(c.color);
        mix(c.indexCount);
        mix(c.firstIndex);
        mix(c.firstVertex);
        mix(c.flags);
        mixFloat(c.uvScaleX);
        mixFloat(c.uvScaleY);
        mixFloat(c.uvMeters);
        mixFloat(c.polygonOffsetFactor);
        mixFloat(c.polygonOffsetUnits);
        mixFloat(c.roughness);
        mixFloat(c.metallic);
        mixFloat(c.emissiveR);
        mixFloat(c.emissiveG);
        mixFloat(c.emissiveB);
        mix(c.alphaMode);
        mix(c.preset);
        mix(c.materialId);
        mixFloat(c.alphaCutoff);
        mixFloat(c.opacity);
        mixFloat(c.emissiveIntensity);
        mixFloat(c.animTime);
        return h;
    };
    for (u32 i = 0u; i < count_; ++i) {
        RenderCommand &c = commands_[i];
        commandBatch_[i] = 0xFFFFFFFFu;
        if (static_cast<CommandType>(c.type) != CommandType::DrawIndexed ||
            c.indexCount == 0u || c.instanceCount != 1u || c.instances != nullptr ||
            c.alphaMode != static_cast<u32>(AlphaMode::Opaque)) {
            continue;
        }
        if (instanceTotal >= maxInstances_) {
            continue;
        }
        const u32 mask = hashSize_ - 1u;
        u32 slot = hashCommand(c) & mask;
        u32 found = 0xFFFFFFFFu;
        while (hashTable_[slot] != 0xFFFFFFFFu) {
            const u32 b = hashTable_[slot];
            if (sameBatchState(commands_[batchRep_[b]], c)) {
                found = b;
                break;
            }
            slot = (slot + 1u) & mask;
        }
        if (found == 0xFFFFFFFFu) {
            if (batchTotal >= maxCommands_) {
                continue;
            }
            const u32 b = batchTotal++;
            batchRep_[b] = i;
            batchCount_[b] = 1u;
            hashTable_[slot] = b;
            commandBatch_[i] = b;
        } else {
            ++batchCount_[found];
            commandBatch_[i] = found;
        }
        ++instanceTotal;
    }
    u32 offset = 0u;
    for (u32 b = 0u; b < batchTotal; ++b) {
        batchOffset_[b] = offset;
        batchCursor_[b] = 0u;
        offset += batchCount_[b];
    }
    for (u32 i = 0u; i < count_; ++i) {
        const u32 b = commandBatch_[i];
        if (b == 0xFFFFFFFFu) {
            continue;
        }
        const u32 slot = batchOffset_[b] + batchCursor_[b]++;
        std::memcpy(instances_[slot].mvp, commands_[i].mvp, sizeof(instances_[slot].mvp));
        std::memcpy(instances_[slot].model, commands_[i].model, sizeof(instances_[slot].model));
    }
    u32 outCount = 0u;
    u32 drawCalls = 0u;
    u32 submittedInstances = 0u;
    u32 batched = 0u;
    for (u32 i = 0u; i < count_; ++i) {
        const u32 b = commandBatch_[i];
        if (b != 0xFFFFFFFFu && i != batchRep_[b]) {
            continue;
        }
        RenderCommand cmd = commands_[i];
        if (b != 0xFFFFFFFFu) {
            const u32 count = batchCount_[b];
            cmd.instanceCount = count;
            cmd.instances = count > 1u ? &instances_[batchOffset_[b]] : nullptr;
            if (count > 1u) {
                ++batched;
            }
        }
        commands_[outCount++] = cmd;
        if (static_cast<CommandType>(cmd.type) == CommandType::DrawIndexed) {
            ++drawCalls;
            submittedInstances += cmd.instanceCount;
        }
    }
    count_ = outCount;
    stats_.drawCalls = drawCalls;
    stats_.instances = submittedInstances;
    stats_.batches = batched;
}

void Renderer::end() noexcept
{
    batchCommands();
    if (count_ < maxCommands_) {
        RenderCommand &present = commands_[count_++];
        present = RenderCommand{};
        present.type = static_cast<u32>(CommandType::Present);
        return;
    }
    overflowed_ = true;
}

} // namespace apex::renderer

namespace apex::backend {

namespace {

// Low-resolution occlusion map: one cell per 4x4 full-resolution pixels. A cell
// only receives an occluder when a single triangle covers its four corners with
// a small inward margin, and stores the farthest depth of that triangle over
// the cell, so a cell is always fully covered and its depth is a conservative
// upper bound for the whole cell.
constexpr u32 kCullDownsample = 4u;
constexpr f32 kCullFar = std::numeric_limits<f32>::max();
constexpr f32 kCullCoverMargin = 0.02f;
constexpr f32 kCullMinOccluderArea = 0.004f;
constexpr f32 kCullBiasBase = 0.04f;
constexpr f32 kCullBiasRelative = 0.004f;
constexpr u32 kCullMaxOccluderTriangles = 512u;

inline Vec4 cullXform(const Mat4 &m, const Vec3 &p) noexcept
{
    return Vec4(m.m[0] * p.x + m.m[4] * p.y + m.m[8] * p.z + m.m[12],
                m.m[1] * p.x + m.m[5] * p.y + m.m[9] * p.z + m.m[13],
                m.m[2] * p.x + m.m[6] * p.y + m.m[10] * p.z + m.m[14],
                m.m[3] * p.x + m.m[7] * p.y + m.m[11] * p.z + m.m[15]);
}

} // namespace

OcclusionCuller::~OcclusionCuller()
{
    std::free(culled_);
    std::free(boxes_);
    std::free(hiZ_);
    std::free(info_);
}

void OcclusionCuller::reset() noexcept
{
    stats_ = OcclusionStats{};
    count_ = 0;
    occluderCount_ = 0;
    hiZWidth_ = 0;
    hiZHeight_ = 0;
    hiZLevels_ = 0;
}

bool OcclusionCuller::localBounds(const renderer::RenderCommand &command,
                                  const renderer::Geometry &geometry, Vec3 &outMin,
                                  Vec3 &outMax) noexcept
{
    if (command.mesh >= renderer::kMeshCount || command.indexCount == 0u ||
        geometry.vertices == nullptr || geometry.indices == nullptr) {
        return false;
    }
    const renderer::MeshRange &range = geometry.meshes[command.mesh];
    const bool fullMesh = command.firstVertex == 0u &&
                          command.firstIndex == range.firstIndex &&
                          command.indexCount == range.indexCount;
    Vec3 mn(kCullFar, kCullFar, kCullFar);
    Vec3 mx(-kCullFar, -kCullFar, -kCullFar);
    auto add = [&](const Vec3 &p) noexcept {
        if (p.x < mn.x) mn.x = p.x;
        if (p.y < mn.y) mn.y = p.y;
        if (p.z < mn.z) mn.z = p.z;
        if (p.x > mx.x) mx.x = p.x;
        if (p.y > mx.y) mx.y = p.y;
        if (p.z > mx.z) mx.z = p.z;
    };
    if (fullMesh) {
        if (range.vertexCount == 0u ||
            range.firstVertex + range.vertexCount > geometry.vertexCount) {
            return false;
        }
        const u64 key = (static_cast<u64>(range.firstVertex) << 32) |
                        static_cast<u64>(range.vertexCount);
        if (!meshValid_[command.mesh] || meshKey_[command.mesh] != key) {
            for (u32 i = 0; i < range.vertexCount; ++i) {
                add(geometry.vertices[range.firstVertex + i].position);
            }
            meshMin_[command.mesh][0] = mn.x;
            meshMin_[command.mesh][1] = mn.y;
            meshMin_[command.mesh][2] = mn.z;
            meshMax_[command.mesh][0] = mx.x;
            meshMax_[command.mesh][1] = mx.y;
            meshMax_[command.mesh][2] = mx.z;
            meshKey_[command.mesh] = key;
            meshValid_[command.mesh] = true;
        }
        outMin = Vec3(meshMin_[command.mesh][0], meshMin_[command.mesh][1],
                      meshMin_[command.mesh][2]);
        outMax = Vec3(meshMax_[command.mesh][0], meshMax_[command.mesh][1],
                      meshMax_[command.mesh][2]);
    } else {
        if (command.firstIndex + command.indexCount > geometry.indexCount) {
            return false;
        }
        const u32 base = command.firstVertex;
        for (u32 i = 0; i < command.indexCount; ++i) {
            const u32 index = geometry.indices[command.firstIndex + i] + base;
            if (index >= geometry.vertexCount) {
                return false;
            }
            add(geometry.vertices[index].position);
        }
        outMin = mn;
        outMax = mx;
    }
    // Small safety margin around the local box: any projection or rounding
    // error must never shrink the screen box used by the occlusion test.
    outMin.x -= 0.001f;
    outMin.y -= 0.001f;
    outMin.z -= 0.001f;
    outMax.x += 0.001f;
    outMax.y += 0.001f;
    outMax.z += 0.001f;
    return true;
}

bool OcclusionCuller::rectOccluded(u32 x0, u32 x1, u32 y0, u32 y1,
                                   f32 limit) const noexcept
{
    if (hiZ_ == nullptr || hiZLevels_ == 0u || x0 > x1 || y0 > y1) {
        return false;
    }
    struct Node {
        u32 level;
        u32 x;
        u32 y;
    };
    Node stack[256];
    u32 sp = 0;
    stack[sp++] = {hiZLevels_ - 1u, 0u, 0u};
    while (sp > 0u) {
        const Node n = stack[--sp];
        const u32 l = n.level;
        const u32 lw = levelWidth_[l];
        const u32 lh = levelHeight_[l];
        if (n.x >= lw || n.y >= lh) {
            continue;
        }
        const u64 bx0 = static_cast<u64>(n.x) << l;
        u64 bx1 = ((static_cast<u64>(n.x) + 1u) << l) - 1u;
        if (bx1 >= hiZWidth_) {
            bx1 = hiZWidth_ - 1u;
        }
        const u64 by0 = static_cast<u64>(n.y) << l;
        u64 by1 = ((static_cast<u64>(n.y) + 1u) << l) - 1u;
        if (by1 >= hiZHeight_) {
            by1 = hiZHeight_ - 1u;
        }
        if (bx1 < x0 || bx0 > x1 || by1 < y0 || by0 > y1) {
            continue;
        }
        if (bx0 >= x0 && bx1 <= x1 && by0 >= y0 && by1 <= y1) {
            const f32 d = hiZ_[levelOffset_[l] + n.y * lw + n.x];
            if (!(d < limit)) {
                return false;
            }
            continue;
        }
        if (l == 0u) {
            const f32 d = hiZ_[levelOffset_[0] + n.y * lw + n.x];
            if (!(d < limit)) {
                return false;
            }
            continue;
        }
        const u32 childLevel = l - 1u;
        const u32 cw = levelWidth_[childLevel];
        const u32 ch = levelHeight_[childLevel];
        const u32 cx = n.x * 2u;
        const u32 cy = n.y * 2u;
        for (u32 dy = 0; dy < 2u; ++dy) {
            for (u32 dx = 0; dx < 2u; ++dx) {
                const u32 sx = cx + dx;
                const u32 sy = cy + dy;
                if (sx < cw && sy < ch) {
                    if (sp >= 256u) {
                        return false;
                    }
                    stack[sp++] = {childLevel, sx, sy};
                }
            }
        }
    }
    return true;
}

void OcclusionCuller::cull(const renderer::RenderCommand *commands, u32 count,
                           const renderer::Geometry &geometry, const ViewInfo &view,
                           u32 width, u32 height) noexcept
{
    stats_ = OcclusionStats{};
    occluderCount_ = 0;
    count_ = 0;
    hiZWidth_ = 0;
    hiZHeight_ = 0;
    hiZLevels_ = 0;
    if (commands == nullptr || count == 0u || width == 0u || height == 0u) {
        return;
    }
    if (count > culledCap_) {
        auto *grown = static_cast<u8 *>(std::realloc(culled_, count));
        if (grown == nullptr) {
            return;
        }
        culled_ = grown;
        culledCap_ = count;
    }
    if (count > boxCap_) {
        auto *grown = static_cast<OcclusionBox *>(
            std::realloc(boxes_, static_cast<usize>(count) * sizeof(OcclusionBox)));
        if (grown == nullptr) {
            return;
        }
        boxes_ = grown;
        boxCap_ = count;
    }
    if (count > infoCap_) {
        auto *grown = static_cast<CullInfo *>(
            std::realloc(info_, static_cast<usize>(count) * sizeof(CullInfo)));
        if (grown == nullptr) {
            return;
        }
        info_ = grown;
        infoCap_ = count;
    }
    count_ = count;
    std::memset(culled_, 0, count);
    for (u32 i = 0; i < count; ++i) {
        boxes_[i] = OcclusionBox{};
        info_[i] = CullInfo{};
    }
    // Orthographic cameras use a constant clip w in this rasterizer; occlusion
    // culling does not apply to them, so keep every draw.
    if (view.orthographic) {
        return;
    }
    const f32 nearPlane = view.nearPlane > 0.0f ? view.nearPlane : 0.1f;
    const f32 nearClip = std::fmax(nearPlane, 0.02f);
    const f32 fw = static_cast<f32>(width);
    const f32 fh = static_cast<f32>(height);

    for (u32 ci = 0; ci < count; ++ci) {
        const renderer::RenderCommand &command = commands[ci];
        if (static_cast<renderer::CommandType>(command.type) !=
            renderer::CommandType::DrawIndexed) {
            continue;
        }
        if (command.indexCount < 3u) {
            continue;
        }
        Vec3 mn;
        Vec3 mx;
        if (!localBounds(command, geometry, mn, mx)) {
            continue;
        }
        const Mat4 model = *reinterpret_cast<const Mat4 *>(command.model);
        const Mat4 mvp = *reinterpret_cast<const Mat4 *>(command.mvp);
        f32 minX = kCullFar;
        f32 maxX = -kCullFar;
        f32 minY = kCullFar;
        f32 maxY = -kCullFar;
        f32 minZ = kCullFar;
        bool ok = true;
        for (u32 corner = 0; corner < 8u && ok; ++corner) {
            const Vec3 p((corner & 1u) != 0u ? mx.x : mn.x,
                         (corner & 2u) != 0u ? mx.y : mn.y,
                         (corner & 4u) != 0u ? mx.z : mn.z);
            const Vec4 clip = cullXform(mvp, p);
            const Vec4 world = cullXform(model, p);
            const f32 viewZ = (world.x - view.position.x) * view.forward.x +
                              (world.y - view.position.y) * view.forward.y +
                              (world.z - view.position.z) * view.forward.z;
            if (!(clip.w > 0.0001f) || !(viewZ > nearPlane + 0.0001f)) {
                ok = false;
                break;
            }
            const f32 invW = 1.0f / clip.w;
            const f32 sx = (clip.x * invW * 0.5f + 0.5f) * fw;
            const f32 sy = (0.5f - clip.y * invW * 0.5f) * fh;
            if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(viewZ)) {
                ok = false;
                break;
            }
            if (sx < minX) minX = sx;
            if (sx > maxX) maxX = sx;
            if (sy < minY) minY = sy;
            if (sy > maxY) maxY = sy;
            if (viewZ < minZ) minZ = viewZ;
        }
        if (!ok || maxX < minX || maxY < minY) {
            continue;
        }
        CullInfo &inf = info_[ci];
        inf.valid = 1u;
        inf.fullyInside = (minX >= 0.0f && maxX <= fw && minY >= 0.0f && maxY <= fh) ? 1u : 0u;
        inf.x0 = minX;
        inf.x1 = maxX;
        inf.y0 = minY;
        inf.y1 = maxY;
        inf.zNear = minZ;
        OcclusionBox &box = boxes_[ci];
        const f32 cminX = clampf(minX, 0.0f, fw - 1.0f);
        const f32 cmaxX = clampf(maxX, 0.0f, fw - 1.0f);
        const f32 cminY = clampf(minY, 0.0f, fh - 1.0f);
        const f32 cmaxY = clampf(maxY, 0.0f, fh - 1.0f);
        box.x0 = static_cast<i32>(std::floor(cminX));
        box.x1 = static_cast<i32>(std::ceil(cmaxX));
        box.y0 = static_cast<i32>(std::floor(cminY));
        box.y1 = static_cast<i32>(std::ceil(cmaxY));
        box.state = 2u;
        const f32 clipW = clampf(maxX, 0.0f, fw) - clampf(minX, 0.0f, fw);
        const f32 clipH = clampf(maxY, 0.0f, fh) - clampf(minY, 0.0f, fh);
        const f32 area = clipW > 0.0f && clipH > 0.0f ? clipW * clipH : 0.0f;
        if (area >= fw * fh * kCullMinOccluderArea) {
            // Prefer big screen boxes made of few triangles (walls, facades,
            // boxes) over dense curved meshes: the occluder pass is depth-only
            // and must stay much cheaper than the draws it removes.
            const f32 tris = static_cast<f32>(command.indexCount / 3u);
            const f32 score = area / (tris > 1.0f ? tris : 1.0f);
            u32 pos = occluderCount_;
            if (pos < kMaxOccluders) {
                ++occluderCount_;
            } else if (score <= occluderArea_[kMaxOccluders - 1u]) {
                continue;
            } else {
                pos = kMaxOccluders - 1u;
            }
            while (pos > 0u && occluderArea_[pos - 1u] < score) {
                occluderArea_[pos] = occluderArea_[pos - 1u];
                occluderIndex_[pos] = occluderIndex_[pos - 1u];
                --pos;
            }
            occluderArea_[pos] = score;
            occluderIndex_[pos] = ci;
        }
    }
    if (occluderCount_ == 0u) {
        return;
    }
    // Keep the occluder pass triangle budget bounded; the list is already
    // sorted by benefit per triangle.
    u32 accepted = 0u;
    u32 budgetUsed = 0u;
    for (u32 i = 0; i < occluderCount_; ++i) {
        const u32 ci = occluderIndex_[i];
        const u32 tris = commands[ci].indexCount / 3u;
        if (budgetUsed + tris > kCullMaxOccluderTriangles) {
            break;
        }
        budgetUsed += tris;
        occluderIndex_[accepted++] = ci;
    }
    occluderCount_ = accepted;
    if (occluderCount_ == 0u) {
        return;
    }

    const u32 hzW = (width + kCullDownsample - 1u) / kCullDownsample;
    const u32 hzH = (height + kCullDownsample - 1u) / kCullDownsample;
    u32 levels = 0u;
    u32 w = hzW;
    u32 h = hzH;
    usize totalCells = 0u;
    while (levels < kMaxLevels) {
        levelOffset_[levels] = static_cast<u32>(totalCells);
        levelWidth_[levels] = w;
        levelHeight_[levels] = h;
        totalCells += static_cast<usize>(w) * h;
        ++levels;
        if (w == 1u && h == 1u) {
            break;
        }
        w = (w + 1u) / 2u;
        h = (h + 1u) / 2u;
    }
    hiZWidth_ = hzW;
    hiZHeight_ = hzH;
    hiZLevels_ = levels;
    stats_.hiZWidth = hzW;
    stats_.hiZHeight = hzH;
    stats_.hiZLevels = levels;
    if (totalCells > hiZCap_) {
        auto *grown = static_cast<f32 *>(std::realloc(hiZ_, totalCells * sizeof(f32)));
        if (grown == nullptr) {
            hiZLevels_ = 0u;
            return;
        }
        hiZ_ = grown;
        hiZCap_ = totalCells;
    }
    f32 *level0 = hiZ_ + levelOffset_[0];
    for (usize i = 0; i < static_cast<usize>(hzW) * hzH; ++i) {
        level0[i] = kCullFar;
    }
    stats_.occluderDraws = occluderCount_;
    stats_.occluderTriangles = budgetUsed;

    const f32 invDown = 1.0f / static_cast<f32>(kCullDownsample);
    const f32 lowScaleX = fw * invDown;
    const f32 lowScaleY = fh * invDown;
    for (u32 oi = 0; oi < occluderCount_; ++oi) {
        const u32 ci = occluderIndex_[oi];
        boxes_[ci].state = 1u;
        const renderer::RenderCommand &command = commands[ci];
        const Mat4 mvp = *reinterpret_cast<const Mat4 *>(command.mvp);
        const u32 base = command.firstVertex;
        for (u32 i = 0; i + 2u < command.indexCount; i += 3u) {
            const u32 i0 = geometry.indices[command.firstIndex + i + 0u] + base;
            const u32 i1 = geometry.indices[command.firstIndex + i + 1u] + base;
            const u32 i2 = geometry.indices[command.firstIndex + i + 2u] + base;
            if (i0 >= geometry.vertexCount || i1 >= geometry.vertexCount ||
                i2 >= geometry.vertexCount) {
                continue;
            }
            const Vec3 p0 = geometry.vertices[i0].position;
            const Vec3 p1 = geometry.vertices[i1].position;
            const Vec3 p2 = geometry.vertices[i2].position;
            const Vec4 c0 = cullXform(mvp, p0);
            const Vec4 c1 = cullXform(mvp, p1);
            const Vec4 c2 = cullXform(mvp, p2);
            if (c0.w <= nearClip || c1.w <= nearClip || c2.w <= nearClip) {
                continue;
            }
            const f32 inv0 = 1.0f / c0.w;
            const f32 inv1 = 1.0f / c1.w;
            const f32 inv2 = 1.0f / c2.w;
            struct LV {
                f32 x;
                f32 y;
                f32 iw;
            };
            const LV v0{(c0.x * inv0 * 0.5f + 0.5f) * lowScaleX,
                        (0.5f - c0.y * inv0 * 0.5f) * lowScaleY, inv0};
            const LV v1{(c1.x * inv1 * 0.5f + 0.5f) * lowScaleX,
                        (0.5f - c1.y * inv1 * 0.5f) * lowScaleY, inv1};
            const LV v2{(c2.x * inv2 * 0.5f + 0.5f) * lowScaleX,
                        (0.5f - c2.y * inv2 * 0.5f) * lowScaleY, inv2};
            const f32 area = (v1.x - v0.x) * (v2.y - v0.y) -
                             (v2.x - v0.x) * (v1.y - v0.y);
            if (std::fabs(area) < 1e-6f) {
                continue;
            }
            const f32 sign = area > 0.0f ? 1.0f : -1.0f;
            const f32 e0x = v2.x - v1.x;
            const f32 e0y = v2.y - v1.y;
            const f32 e1x = v0.x - v2.x;
            const f32 e1y = v0.y - v2.y;
            const f32 e2x = v1.x - v0.x;
            const f32 e2y = v1.y - v0.y;
            const f32 l0 = std::sqrt(e0x * e0x + e0y * e0y);
            const f32 l1 = std::sqrt(e1x * e1x + e1y * e1y);
            const f32 l2 = std::sqrt(e2x * e2x + e2y * e2y);
            if (l0 < 1e-6f || l1 < 1e-6f || l2 < 1e-6f) {
                continue;
            }
            const f32 minLX = std::fmin(v0.x, std::fmin(v1.x, v2.x));
            const f32 maxLX = std::fmax(v0.x, std::fmax(v1.x, v2.x));
            const f32 minLY = std::fmin(v0.y, std::fmin(v1.y, v2.y));
            const f32 maxLY = std::fmax(v0.y, std::fmax(v1.y, v2.y));
            i32 cx0 = static_cast<i32>(std::floor(minLX));
            i32 cx1 = static_cast<i32>(std::floor(maxLX));
            i32 cy0 = static_cast<i32>(std::floor(minLY));
            i32 cy1 = static_cast<i32>(std::floor(maxLY));
            if (cx0 < 0) cx0 = 0;
            if (cy0 < 0) cy0 = 0;
            if (cx1 >= static_cast<i32>(hzW)) cx1 = static_cast<i32>(hzW) - 1;
            if (cy1 >= static_cast<i32>(hzH)) cy1 = static_cast<i32>(hzH) - 1;
            if (cx0 > cx1 || cy0 > cy1) {
                continue;
            }
            auto insideDist = [&](f32 px, f32 py, f32 ex, f32 ey, f32 len,
                                  const LV &a) noexcept -> f32 {
                const f32 cr = ex * (py - a.y) - ey * (px - a.x);
                return sign * cr / len;
            };
            for (i32 cy = cy0; cy <= cy1; ++cy) {
                for (i32 cx = cx0; cx <= cx1; ++cx) {
                    const f32 px[4] = {static_cast<f32>(cx), static_cast<f32>(cx + 1),
                                       static_cast<f32>(cx), static_cast<f32>(cx + 1)};
                    const f32 py[4] = {static_cast<f32>(cy), static_cast<f32>(cy),
                                       static_cast<f32>(cy + 1), static_cast<f32>(cy + 1)};
                    bool covered = true;
                    f32 minIw = kCullFar;
                    for (u32 k = 0; k < 4u; ++k) {
                        const f32 d0 = insideDist(px[k], py[k], e0x, e0y, l0, v1);
                        const f32 d1 = insideDist(px[k], py[k], e1x, e1y, l1, v2);
                        const f32 d2 = insideDist(px[k], py[k], e2x, e2y, l2, v0);
                        if (d0 < kCullCoverMargin || d1 < kCullCoverMargin ||
                            d2 < kCullCoverMargin) {
                            covered = false;
                            break;
                        }
                        const f32 w0 = (e0x * (py[k] - v1.y) - e0y * (px[k] - v1.x)) / area;
                        const f32 w1 = (e1x * (py[k] - v2.y) - e1y * (px[k] - v2.x)) / area;
                        const f32 w2 = 1.0f - w0 - w1;
                        const f32 iw = w0 * v0.iw + w1 * v1.iw + w2 * v2.iw;
                        if (iw < minIw) minIw = iw;
                    }
                    if (!covered || !(minIw > 1e-9f)) {
                        continue;
                    }
                    const f32 depth = 1.0f / minIw;
                    f32 &cell = level0[static_cast<usize>(cy) * hzW + static_cast<usize>(cx)];
                    if (depth < cell) {
                        cell = depth;
                    }
                }
            }
        }
    }

    for (u32 l = 1u; l < hiZLevels_; ++l) {
        const u32 pw = levelWidth_[l - 1u];
        const u32 ph = levelHeight_[l - 1u];
        const u32 cw = levelWidth_[l];
        const u32 ch = levelHeight_[l];
        const f32 *src = hiZ_ + levelOffset_[l - 1u];
        f32 *dst = hiZ_ + levelOffset_[l];
        for (u32 y = 0; y < ch; ++y) {
            for (u32 x = 0; x < cw; ++x) {
                f32 m = 0.0f;
                bool any = false;
                for (u32 dy = 0; dy < 2u; ++dy) {
                    for (u32 dx = 0; dx < 2u; ++dx) {
                        const u32 sx = x * 2u + dx;
                        const u32 sy = y * 2u + dy;
                        if (sx < pw && sy < ph) {
                            const f32 v = src[sy * pw + sx];
                            if (!any || v > m) {
                                m = v;
                                any = true;
                            }
                        }
                    }
                }
                dst[y * cw + x] = any ? m : kCullFar;
            }
        }
    }

    for (u32 ci = 0; ci < count; ++ci) {
        const CullInfo &inf = info_[ci];
        if (inf.valid == 0u || inf.fullyInside == 0u) {
            continue;
        }
        const renderer::RenderCommand &command = commands[ci];
        const u32 tris = command.indexCount / 3u;
        ++stats_.testedDraws;
        stats_.testedTriangles += tris;
        const f32 bx0 = clampf(inf.x0 - 1.0f, 0.0f, fw);
        const f32 bx1 = clampf(inf.x1 + 1.0f, 0.0f, fw);
        const f32 by0 = clampf(inf.y0 - 1.0f, 0.0f, fh);
        const f32 by1 = clampf(inf.y1 + 1.0f, 0.0f, fh);
        i32 lx0 = static_cast<i32>(std::floor(bx0 / static_cast<f32>(kCullDownsample)));
        i32 lx1 = static_cast<i32>(std::floor(bx1 / static_cast<f32>(kCullDownsample)));
        i32 ly0 = static_cast<i32>(std::floor(by0 / static_cast<f32>(kCullDownsample)));
        i32 ly1 = static_cast<i32>(std::floor(by1 / static_cast<f32>(kCullDownsample)));
        if (lx0 < 0) lx0 = 0;
        if (ly0 < 0) ly0 = 0;
        if (lx1 >= static_cast<i32>(hzW)) lx1 = static_cast<i32>(hzW) - 1;
        if (ly1 >= static_cast<i32>(hzH)) ly1 = static_cast<i32>(hzH) - 1;
        if (lx0 > lx1 || ly0 > ly1) {
            continue;
        }
        const f32 bias = kCullBiasBase + inf.zNear * kCullBiasRelative;
        const f32 limit = inf.zNear - bias;
        if (limit > nearPlane + 0.001f &&
            rectOccluded(static_cast<u32>(lx0), static_cast<u32>(lx1),
                         static_cast<u32>(ly0), static_cast<u32>(ly1), limit)) {
            culled_[ci] = 1u;
            boxes_[ci].state = 3u;
            ++stats_.culledDraws;
            stats_.culledTriangles += tris;
        }
    }
    stats_.keptDraws = stats_.testedDraws - stats_.culledDraws;
}

} // namespace apex::backend
