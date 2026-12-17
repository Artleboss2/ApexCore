#include "assets/runtime.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "assets/cooked.h"
#include "core/math.h"

namespace apex::assets {

namespace {

f32 srgbToLinear(f32 c) noexcept
{
    return c <= 0.04045f ? c * (1.0f / 12.92f)
                         : std::pow((c + 0.055f) * (1.0f / 1.055f), 2.4f);
}

void copyPath(char *dst, usize capacity, const char *src) noexcept
{
    if (dst == nullptr || capacity == 0u) {
        return;
    }
    usize i = 0u;
    if (src != nullptr) {
        for (; src[i] != '\0' && i + 1u < capacity; ++i) {
            dst[i] = src[i];
        }
    }
    dst[i] = '\0';
}

void freePixels(std::vector<f32 *> &pixels) noexcept
{
    for (f32 *p : pixels) {
        std::free(p);
    }
    pixels.clear();
}

void freeNormalPixels(std::vector<f32 *> &pixels) noexcept
{
    for (f32 *p : pixels) {
        std::free(p);
    }
    pixels.clear();
}

} // namespace

RuntimeAssets::RuntimeAssets()
{
    table_.items = tableTextures_;
    table_.count = kMaxRuntimeTextures;
}

RuntimeAssets::~RuntimeAssets()
{
    shutdown();
}

void RuntimeAssets::attachGeometry(renderer::Geometry &geometry) noexcept
{
    geometry_ = &geometry;
    geometry.runtimeVertexCount = 0u;
    geometry.runtimeIndexCount = 0u;
    writeGeometry();
}

void RuntimeAssets::shutdown() noexcept
{
    for (u32 i = 0; i < kMaxRuntimeModels; ++i) {
        if (models_[i].alive) {
            releaseModelTextures(i);
            releaseModelSlot(i);
        }
    }
    for (u32 i = 0; i < kMaxRuntimeTextures; ++i) {
        if (textures_[i].alive) {
            releaseTextureSlot(i);
        }
    }
    if (geometry_ != nullptr) {
        geometry_->runtimeVertexCount = 0u;
        geometry_->runtimeIndexCount = 0u;
    }
    geometry_ = nullptr;
    pages_.clear();
}

u32 RuntimeAssets::findFreeTextureSlot() const noexcept
{
    for (u32 i = 0; i < kMaxRuntimeTextures; ++i) {
        if (!textures_[i].alive) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

u32 RuntimeAssets::findFreeModelSlot() const noexcept
{
    for (u32 i = 0; i < kMaxRuntimeModels; ++i) {
        if (!models_[i].alive) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

void RuntimeAssets::clearModelData(u32 index) noexcept
{
    if (index >= kMaxRuntimeModels) {
        return;
    }
    ModelSlot &slot = models_[index];
    slot.alive = false;
    slot.refCount = 0u;
    slot.path.clear();
    slot.data = ModelData{};
    slot.parts.clear();
    slot.embeddedTextures.clear();
    slot.materialCount = 0u;
    slot.radius = 0.0f;
}

void RuntimeAssets::releaseTextureSlot(u32 textureIndex) noexcept
{
    if (textureIndex >= kMaxRuntimeTextures) {
        return;
    }
    TextureSlot &slot = textures_[textureIndex];
    std::free(slot.pixels);
    std::free(slot.normalPixels);
    slot = TextureSlot{};
    tableTextures_[textureIndex] = renderer::RuntimeTexture{};
    rebuildPages();
}

void RuntimeAssets::rebuildPages() noexcept
{
    pages_.clear();
    for (u32 i = 0u; i < kMaxRuntimeTextures; ++i) {
        const TextureSlot &slot = textures_[i];
        if (!slot.alive || slot.pixels == nullptr) {
            continue;
        }
        renderer::TexturePage page;
        page.id = renderer::kRuntimeTextureBase + i;
        page.materialId = slot.texture.materialId;
        page.width = slot.texture.width;
        page.height = slot.texture.height;
        page.mipCount = slot.texture.mipCount;
        page.hasNormal = slot.normalPixels != nullptr;
        page.pixels = slot.pixels;
        page.normalPixels = slot.normalPixels;
        if (!pages_.add(page)) {
            break;
        }
    }
}

void RuntimeAssets::releaseModelTextures(u32 modelIndex) noexcept
{
    if (modelIndex >= kMaxRuntimeModels) {
        return;
    }
    ModelSlot &slot = models_[modelIndex];
    for (u32 tex : slot.embeddedTextures) {
        if (tex < kMaxRuntimeTextures && textures_[tex].alive &&
            textures_[tex].modelOwned) {
            releaseTextureSlot(tex);
        }
    }
    slot.embeddedTextures.clear();
}

void RuntimeAssets::releaseModelSlot(u32 modelIndex) noexcept
{
    if (modelIndex >= kMaxRuntimeModels) {
        return;
    }
    clearModelData(modelIndex);
}

bool RuntimeAssets::validModelSlot(RuntimeModelHandle handle) const noexcept
{
    if (!handle.valid() || handle.index >= kMaxRuntimeModels) {
        return false;
    }
    const ModelSlot &slot = models_[handle.index];
    return slot.alive && slot.generation == (handle.generation & 0xFFFFu);
}

bool RuntimeAssets::validTextureSlot(RuntimeTextureHandle handle) const noexcept
{
    if (!handle.valid() || handle.index >= kMaxRuntimeTextures) {
        return false;
    }
    const TextureSlot &slot = textures_[handle.index];
    return slot.alive && !slot.modelOwned && slot.generation == handle.generation;
}

bool RuntimeAssets::prepareTexture(const TextureData &source,
                                   renderer::RuntimeTexture &outTexture, f32 *&outPixels,
                                   f32 *&outNormals, AssetError *error,
                                   const char *path) noexcept
{
    if (source.mips.empty() || source.mips[0].width == 0u || source.mips[0].height == 0u ||
        source.mips[0].pixels.size() !=
            static_cast<usize>(source.mips[0].width) * source.mips[0].height * 4u) {
        setAssetError(error, AssetErrorCode::Validation, path, "runtime: invalid texture data");
        return false;
    }

    const u32 srcW = source.mips[0].width;
    const u32 srcH = source.mips[0].height;
    const u32 maxDim = srcW > srcH ? srcW : srcH;
    u32 size = 1u;
    while (size < maxDim && size < 512u) {
        size <<= 1u;
    }
    if (size > 512u) {
        size = 512u;
    }

    u32 levels = 1u;
    for (u32 s = size; s > 1u; s >>= 1u) {
        ++levels;
    }
    if (levels > renderer::kMaxRuntimeMips) {
        levels = renderer::kMaxRuntimeMips;
    }

    u32 totalTexels = 0u;
    for (u32 level = 0; level < levels; ++level) {
        const u32 side = size >> level;
        totalTexels += side * side;
    }
    f32 *pixels = static_cast<f32 *>(
        std::malloc(static_cast<usize>(totalTexels) * 4u * sizeof(f32)));
    f32 *normals = static_cast<f32 *>(
        std::malloc(static_cast<usize>(totalTexels) * 4u * sizeof(f32)));
    if (pixels == nullptr || normals == nullptr) {
        std::free(pixels);
        std::free(normals);
        setAssetError(error, AssetErrorCode::OutOfMemory, path,
                      "runtime: texture allocation failed");
        return false;
    }

    f32 decode[256];
    for (u32 i = 0u; i < 256u; ++i) {
        decode[i] = srgbToLinear(static_cast<f32>(i) * (1.0f / 255.0f));
    }

    outTexture = renderer::RuntimeTexture{};
    outTexture.pixels = pixels;
    outTexture.normalPixels = normals;
    outTexture.width = size;
    outTexture.height = size;
    outTexture.mipCount = levels;
    outTexture.texelSize = static_cast<f32>(size);
    u32 logSize = 0u;
    for (u32 s = size; s > 1u; s >>= 1u) {
        ++logSize;
    }
    outTexture.lodOffsetBits = (127 - static_cast<i32>(2u * logSize)) << 23;

    u32 offset = 0u;
    for (u32 level = 0; level < levels; ++level) {
        const u32 side = size >> level;
        outTexture.mipSize[level] = side;
        outTexture.mipOffset[level] = offset;
        f32 *dst = pixels + static_cast<usize>(offset) * 4u;
        const u8 *srcBase = source.mips[0].pixels.data();
        bool decoded = false;

        if (level < source.mips.size() && source.mips[level].width == side &&
            source.mips[level].height == side &&
            source.mips[level].pixels.size() == static_cast<usize>(side) * side * 4u) {
            const u8 *src = source.mips[level].pixels.data();
            const usize texels = static_cast<usize>(side) * side;
            for (usize i = 0u; i < texels; ++i) {
                dst[i * 4u + 0u] = decode[src[i * 4u + 0u]];
                dst[i * 4u + 1u] = decode[src[i * 4u + 1u]];
                dst[i * 4u + 2u] = decode[src[i * 4u + 2u]];
                dst[i * 4u + 3u] = static_cast<f32>(src[i * 4u + 3u]) * (1.0f / 255.0f);
            }
            decoded = true;
        } else if (level == 0u) {
            for (u32 y = 0u; y < side; ++y) {
                const u32 sy = static_cast<u32>((static_cast<u64>(y) * srcH) / side);
                for (u32 x = 0u; x < side; ++x) {
                    const u32 sx = static_cast<u32>((static_cast<u64>(x) * srcW) / side);
                    const usize si = (static_cast<usize>(sy) * srcW + sx) * 4u;
                    const usize di = (static_cast<usize>(y) * side + x) * 4u;
                    dst[di + 0u] = decode[srcBase[si + 0u]];
                    dst[di + 1u] = decode[srcBase[si + 1u]];
                    dst[di + 2u] = decode[srcBase[si + 2u]];
                    dst[di + 3u] = static_cast<f32>(srcBase[si + 3u]) * (1.0f / 255.0f);
                }
            }
            decoded = true;
        } else {
            const u32 prevSide = side << 1u;
            const u32 prevOffset = outTexture.mipOffset[level - 1u];
            const f32 *src = pixels + static_cast<usize>(prevOffset) * 4u;
            for (u32 y = 0u; y < side; ++y) {
                for (u32 x = 0u; x < side; ++x) {
                    const usize i00 = (static_cast<usize>(y * 2u) * prevSide + x * 2u) * 4u;
                    const usize i10 = (static_cast<usize>(y * 2u) * prevSide + x * 2u + 1u) * 4u;
                    const usize i01 = (static_cast<usize>(y * 2u + 1u) * prevSide + x * 2u) * 4u;
                    const usize i11 =
                        (static_cast<usize>(y * 2u + 1u) * prevSide + x * 2u + 1u) * 4u;
                    const usize di = (static_cast<usize>(y) * side + x) * 4u;
                    for (u32 c = 0u; c < 4u; ++c) {
                        dst[di + c] = (src[i00 + c] + src[i10 + c] + src[i01 + c] +
                                       src[i11 + c]) * 0.25f;
                    }
                }
            }
            decoded = true;
        }
        if (!decoded) {
            std::free(pixels);
            std::free(normals);
            setAssetError(error, AssetErrorCode::Validation, path,
                          "runtime: texture mip conversion failed");
            return false;
        }
        offset += side * side;
    }

    // Optional tangent-space normal page derived from the luminance height
    // field, with the same mip layout as the colour page.
    const u32 baseSide = outTexture.mipSize[0];
    for (u32 y = 0u; y < baseSide; ++y) {
        for (u32 x = 0u; x < baseSide; ++x) {
            auto height = [&](u32 lx, u32 ly) noexcept {
                const u32 px = lx & (baseSide - 1u);
                const u32 py = ly & (baseSide - 1u);
                const f32 *p = pixels + (static_cast<usize>(py) * baseSide + px) * 4u;
                return 1.0f - (0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]);
            };
            const f32 hL = height(x + baseSide - 1u, y);
            const f32 hR = height(x + 1u, y);
            const f32 hU = height(x, y + baseSide - 1u);
            const f32 hD = height(x, y + 1u);
            const Vec3 n = normalize(Vec3(-(hR - hL) * 4.0f, -(hD - hU) * 4.0f, 1.0f));
            const usize o = (static_cast<usize>(y) * baseSide + x) * 4u;
            normals[o + 0u] = n.x;
            normals[o + 1u] = n.y;
            normals[o + 2u] = n.z;
            normals[o + 3u] = 0.0f;
        }
    }
    for (u32 level = 1u; level < levels; ++level) {
        const u32 side = outTexture.mipSize[level];
        const u32 prevSide = side << 1u;
        const u32 prevOffset = outTexture.mipOffset[level - 1u];
        const u32 dstOffset = outTexture.mipOffset[level];
        const f32 *src = normals + static_cast<usize>(prevOffset) * 4u;
        f32 *dst = normals + static_cast<usize>(dstOffset) * 4u;
        for (u32 y = 0u; y < side; ++y) {
            for (u32 x = 0u; x < side; ++x) {
                const usize i00 = (static_cast<usize>(y * 2u) * prevSide + x * 2u) * 4u;
                const usize i10 = (static_cast<usize>(y * 2u) * prevSide + x * 2u + 1u) * 4u;
                const usize i01 = (static_cast<usize>(y * 2u + 1u) * prevSide + x * 2u) * 4u;
                const usize i11 =
                    (static_cast<usize>(y * 2u + 1u) * prevSide + x * 2u + 1u) * 4u;
                const usize di = (static_cast<usize>(y) * side + x) * 4u;
                for (u32 c = 0u; c < 3u; ++c) {
                    dst[di + c] = (src[i00 + c] + src[i10 + c] + src[i01 + c] +
                                   src[i11 + c]) * 0.25f;
                }
                dst[di + 3u] = 0.0f;
            }
        }
    }
    outPixels = pixels;
    outNormals = normals;
    return true;
}

bool RuntimeAssets::convertModelTextures(
    const ModelData &data, std::vector<renderer::RuntimeTexture> &outTextures,
    std::vector<f32 *> &outPixels, std::vector<f32 *> &outNormals, AssetError *error,
    const char *path) noexcept
{
    outTextures.clear();
    outPixels.clear();
    outNormals.clear();
    outTextures.reserve(data.textures.size());
    outPixels.reserve(data.textures.size());
    outNormals.reserve(data.textures.size());
    for (const TextureData &tex : data.textures) {
        renderer::RuntimeTexture converted;
        f32 *pixels = nullptr;
        f32 *normals = nullptr;
        if (!prepareTexture(tex, converted, pixels, normals, error, path)) {
            freePixels(outPixels);
            freeNormalPixels(outNormals);
            outTextures.clear();
            return false;
        }
        outTextures.push_back(converted);
        outPixels.push_back(pixels);
        outNormals.push_back(normals);
    }
    return true;
}

bool RuntimeAssets::capacityAllows(const ModelData &addition, u32 replaceIndex) const noexcept
{
    if (geometry_ == nullptr) {
        return true;
    }
    u64 verts = 0u;
    u64 indices = 0u;
    auto addModel = [&](const ModelData &m) noexcept {
        for (const Mesh &mesh : m.meshes) {
            for (const MeshPrimitive &primitive : mesh.primitives) {
                verts += primitive.vertices.size();
                indices += primitive.indices.size();
                for (const MeshLod &lod : primitive.lods) {
                    verts += lod.vertices.size();
                    indices += lod.indices.size();
                }
            }
        }
    };
    for (u32 i = 0u; i < kMaxRuntimeModels; ++i) {
        if (models_[i].alive && i != replaceIndex) {
            addModel(models_[i].data);
        }
    }
    addModel(addition);
    return verts <= geometry_->runtimeVertexCapacity &&
           indices <= geometry_->runtimeIndexCapacity;
}

void RuntimeAssets::writeGeometry() noexcept
{
    if (geometry_ != nullptr) {
        geometry_->runtimeVertexCount = 0u;
        geometry_->runtimeIndexCount = 0u;
        if (geometry_->vertices == nullptr || geometry_->indices == nullptr) {
            geometry_ = nullptr;
        }
    }

    for (u32 mi = 0u; mi < kMaxRuntimeModels; ++mi) {
        ModelSlot &slot = models_[mi];
        if (!slot.alive) {
            continue;
        }
        slot.parts.clear();
        slot.primitiveCount = 0u;
        f32 radius = 0.0f;
        u32 lodGroup = 0u;
        for (const Mesh &mesh : slot.data.meshes) {
            for (const MeshPrimitive &primitive : mesh.primitives) {
                const u32 lodCount = 1u + static_cast<u32>(primitive.lods.size());
                u64 chainVertices = primitive.vertices.size();
                u64 chainIndices = primitive.indices.size();
                for (const MeshLod &lod : primitive.lods) {
                    chainVertices += lod.vertices.size();
                    chainIndices += lod.indices.size();
                }
                if (geometry_ != nullptr &&
                    (geometry_->runtimeVertexCount + chainVertices >
                         geometry_->runtimeVertexCapacity ||
                     geometry_->runtimeIndexCount + chainIndices > geometry_->runtimeIndexCapacity)) {
                    ++lodGroup;
                    continue;
                }
                RuntimeDrawPart basePart;
                if (primitive.material >= 0 &&
                    static_cast<usize>(primitive.material) < slot.data.materials.size()) {
                    const Material &mat = slot.data.materials[static_cast<usize>(primitive.material)];
                    basePart.baseColor = mat.baseColor;
                    basePart.metallic = mat.metallic;
                    basePart.roughness = mat.roughness;
                    basePart.emissive = mat.emissive;
                    basePart.doubleSided = mat.doubleSided;
                    basePart.alphaMode = static_cast<renderer::AlphaMode>(mat.alphaMode);
                    basePart.alphaCutoff = mat.alphaCutoff;
                    basePart.opacity = mat.opacity;
                    basePart.emissiveIntensity = mat.emissiveIntensity;
                    basePart.uvScale = Vec2(mat.uvScaleX, mat.uvScaleY);
                    basePart.preset = static_cast<renderer::MaterialPreset>(mat.preset);
                    basePart.materialId = static_cast<u32>(primitive.material);
                    if (mat.baseColorTexture >= 0 &&
                        static_cast<usize>(mat.baseColorTexture) <
                            slot.embeddedTextures.size()) {
                        const u32 texSlot =
                            slot.embeddedTextures[static_cast<usize>(mat.baseColorTexture)];
                        if (texSlot < kMaxRuntimeTextures && textures_[texSlot].alive) {
                            basePart.texture = renderer::kRuntimeTextureBase + texSlot;
                        }
                    }
                }
                if (basePart.texture == 0u) {
                    basePart.texture = static_cast<u32>(renderer::TextureId::White);
                }
                auto uploadLevel = [&](const std::vector<MeshVertex> &vertices,
                                       const std::vector<u32> &indices, u32 lodLevel) noexcept {
                    RuntimeDrawPart part = basePart;
                    const u32 vertexCount = static_cast<u32>(vertices.size());
                    const u32 indexCount = static_cast<u32>(indices.size());
                    part.indexCount = indexCount;
                    part.lodGroup = lodGroup;
                    part.lodLevel = lodLevel;
                    part.lodCount = lodCount;
                    Vec3 mn = vertices.empty() ? Vec3(0.0f) : vertices[0].position;
                    Vec3 mx = mn;
                    for (const MeshVertex &v : vertices) {
                        const f32 l = length(v.position);
                        if (l > radius) {
                            radius = l;
                        }
                        mn.x = v.position.x < mn.x ? v.position.x : mn.x;
                        mn.y = v.position.y < mn.y ? v.position.y : mn.y;
                        mn.z = v.position.z < mn.z ? v.position.z : mn.z;
                        mx.x = v.position.x > mx.x ? v.position.x : mx.x;
                        mx.y = v.position.y > mx.y ? v.position.y : mx.y;
                        mx.z = v.position.z > mx.z ? v.position.z : mx.z;
                    }
                    part.boundsMin = mn;
                    part.boundsMax = mx;
                    if (geometry_ != nullptr) {
                        part.firstVertex =
                            geometry_->runtimeVertexBase + geometry_->runtimeVertexCount;
                        part.firstIndex =
                            geometry_->runtimeIndexBase + geometry_->runtimeIndexCount;
                        for (u32 vi = 0u; vi < vertexCount; ++vi) {
                            const MeshVertex &src = vertices[vi];
                            renderer::Vertex &dst = geometry_->vertices[part.firstVertex + vi];
                            dst.position = src.position;
                            dst.normal = src.normal;
                            dst.uv = src.uv;
                            dst.tangent = src.tangent;
                            dst.tangentSign = src.tangentSign >= 0.0f ? 1.0f : -1.0f;
                        }
                        for (u32 ii = 0u; ii < indexCount; ++ii) {
                            geometry_->indices[part.firstIndex + ii] = indices[ii];
                        }
                        geometry_->runtimeVertexCount += vertexCount;
                        geometry_->runtimeIndexCount += indexCount;
                    }
                    slot.parts.push_back(part);
                };
                uploadLevel(primitive.vertices, primitive.indices, 0u);
                for (u32 l = 0u; l < primitive.lods.size(); ++l) {
                    uploadLevel(primitive.lods[l].vertices, primitive.lods[l].indices, l + 1u);
                }
                ++slot.primitiveCount;
                ++lodGroup;
            }
        }
        slot.materialCount = static_cast<u32>(slot.data.materials.size());
        slot.radius = radius;
    }
    rebuildPages();
}

bool RuntimeAssets::allocateModelSlot(const char *path, ModelData &&data,
                                      const std::vector<renderer::RuntimeTexture> &textures,
                                      std::vector<f32 *> &pixels,
                                      std::vector<f32 *> &normals, bool reloadExisting,
                                      u32 existingIndex, RuntimeModelHandle &outHandle,
                                      AssetError *error) noexcept
{
    u32 index = existingIndex;
    if (!reloadExisting) {
        index = findFreeModelSlot();
        if (index == 0xFFFFFFFFu) {
            freePixels(pixels);
            freeNormalPixels(normals);
            setAssetError(error, AssetErrorCode::OutOfMemory, path,
                          "runtime: model registry is full");
            return false;
        }
    } else if (index >= kMaxRuntimeModels || !models_[index].alive) {
        freePixels(pixels);
        freeNormalPixels(normals);
        setAssetError(error, AssetErrorCode::InvalidArgument, path,
                      "runtime: invalid model handle");
        return false;
    }

    if (reloadExisting) {
        releaseModelTextures(index);
    }

    std::vector<u32> newTextures;
    newTextures.reserve(textures.size());
    for (usize i = 0u; i < textures.size(); ++i) {
        const u32 texSlot = findFreeTextureSlot();
        if (texSlot == 0xFFFFFFFFu) {
            for (u32 used : newTextures) {
                releaseTextureSlot(used);
            }
            freePixels(pixels);
            freeNormalPixels(normals);
            if (reloadExisting) {
                // The old textures were freed; leave the old model data intact
                // but without texture bindings to avoid dangling slot indices.
                models_[index].embeddedTextures.clear();
                writeGeometry();
            }
            setAssetError(error, AssetErrorCode::OutOfMemory, path,
                          "runtime: texture registry is full");
            return false;
        }
        TextureSlot &slot = textures_[texSlot];
        slot = TextureSlot{};
        slot.alive = true;
        slot.generation = nextGeneration_++;
        if (nextGeneration_ == 0u || nextGeneration_ > 0xFFFFu) {
            nextGeneration_ = 1u;
        }
        slot.refCount = 1u;
        slot.modelOwned = true;
        slot.texture = textures[i];
        slot.texture.pageId = renderer::kRuntimeTextureBase + texSlot;
        slot.texture.materialId = 0u;
        for (usize mi = 0u; mi < data.materials.size(); ++mi) {
            if (data.materials[mi].baseColorTexture == static_cast<i32>(i)) {
                slot.texture.materialId = static_cast<u32>(mi);
                break;
            }
        }
        slot.pixels = pixels[i];
        slot.normalPixels = normals[i];
        tableTextures_[texSlot] = slot.texture;
        pixels[i] = nullptr;
        normals[i] = nullptr;
        newTextures.push_back(texSlot);
    }

    ModelSlot &slot = models_[index];
    if (!reloadExisting) {
        slot = ModelSlot{};
        slot.alive = true;
        slot.generation = nextGeneration_++;
        if (nextGeneration_ == 0u || nextGeneration_ > 0xFFFFu) {
            nextGeneration_ = 1u;
        }
        slot.refCount = 1u;
    }
    slot.path = path != nullptr ? path : "";
    slot.data = std::move(data);
    slot.embeddedTextures = std::move(newTextures);
    writeGeometry();
    outHandle.index = index;
    outHandle.generation = slot.generation;
    return true;
}

RuntimeModelHandle RuntimeAssets::loadModel(const char *path, AssetError *error) noexcept
{
    AssetError localError;
    clearAssetError(&localError);
    if (error != nullptr) {
        clearAssetError(error);
    }
    if (path == nullptr || path[0] == '\0') {
        localError.code = AssetErrorCode::InvalidArgument;
        copyPath(localError.file, sizeof(localError.file), path);
        std::snprintf(localError.message, sizeof(localError.message), "%s",
                      "runtime: empty model path");
        if (error != nullptr) {
            *error = localError;
        }
        return RuntimeModelHandle{};
    }

    const RuntimeModelHandle cached = findModel(path);
    if (cached.valid()) {
        ModelSlot &slot = models_[cached.index];
        ++slot.refCount;
        return cached;
    }

    ModelData data;
    if (!loadCookedModel(path, data, &localError)) {
        if (error != nullptr) {
            *error = localError;
        }
        return RuntimeModelHandle{};
    }

    if (!capacityAllows(data, 0xFFFFFFFFu)) {
        setAssetError(&localError, AssetErrorCode::Validation, path,
                      "runtime: geometry capacity exceeded by model");
        if (error != nullptr) {
            *error = localError;
        }
        return RuntimeModelHandle{};
    }

    std::vector<renderer::RuntimeTexture> textures;
    std::vector<f32 *> pixels;
    std::vector<f32 *> normals;
    if (!convertModelTextures(data, textures, pixels, normals, &localError, path)) {
        if (error != nullptr) {
            *error = localError;
        }
        return RuntimeModelHandle{};
    }

    RuntimeModelHandle handle;
    if (!allocateModelSlot(path, std::move(data), textures, pixels, normals, false, 0u,
                           handle, &localError)) {
        if (error != nullptr) {
            *error = localError;
        }
        return RuntimeModelHandle{};
    }
    return handle;
}

bool RuntimeAssets::reloadModel(RuntimeModelHandle handle, AssetError *error) noexcept
{
    AssetError localError;
    clearAssetError(&localError);
    if (error != nullptr) {
        clearAssetError(error);
    }
    if (!validModelSlot(handle)) {
        setAssetError(&localError, AssetErrorCode::InvalidArgument, "",
                      "runtime: invalid model handle");
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    ModelSlot &slot = models_[handle.index];
    const std::string path = slot.path;

    ModelData data;
    if (!loadCookedModel(path.c_str(), data, &localError)) {
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    if (!capacityAllows(data, handle.index)) {
        setAssetError(&localError, AssetErrorCode::Validation, path.c_str(),
                      "runtime: geometry capacity exceeded by model");
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }

    std::vector<renderer::RuntimeTexture> textures;
    std::vector<f32 *> pixels;
    std::vector<f32 *> normals;
    if (!convertModelTextures(data, textures, pixels, normals, &localError, path.c_str())) {
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }

    u32 freeTextures = 0u;
    for (u32 i = 0u; i < kMaxRuntimeTextures; ++i) {
        if (!textures_[i].alive) {
            ++freeTextures;
        }
    }
    if (freeTextures + static_cast<u32>(slot.embeddedTextures.size()) <
        static_cast<u32>(textures.size())) {
        freePixels(pixels);
        freeNormalPixels(normals);
        setAssetError(&localError, AssetErrorCode::OutOfMemory, path.c_str(),
                      "runtime: texture registry is full");
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }

    const u32 oldGeneration = slot.generation;
    RuntimeModelHandle reloaded;
    if (!allocateModelSlot(path.c_str(), std::move(data), textures, pixels, normals, true,
                           handle.index, reloaded, &localError)) {
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    return reloaded.index == handle.index && reloaded.generation == oldGeneration;
}

bool RuntimeAssets::reload(const char *path, AssetError *error) noexcept
{
    clearAssetError(error);
    if (path == nullptr || path[0] == '\0') {
        setAssetError(error, AssetErrorCode::InvalidArgument, path,
                      "runtime: empty asset path");
        return false;
    }
    const RuntimeModelHandle model = findModel(path);
    if (model.valid()) {
        return reloadModel(model, error);
    }
    const RuntimeTextureHandle texture = findTexture(path);
    if (texture.valid()) {
        return reloadTexture(texture, error);
    }
    setAssetError(error, AssetErrorCode::MissingReference, path,
                  "runtime: asset is not loaded");
    return false;
}

namespace {

const char *baseNameOf(const char *path) noexcept
{
    if (path == nullptr) {
        return "";
    }
    const char *base = path;
    for (const char *p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return base;
}

bool sameFileName(const std::string &a, const char *b) noexcept
{
    const char *baseA = baseNameOf(a.c_str());
    const char *baseB = baseNameOf(b);
    while (*baseA != '\0' && *baseB != '\0') {
        char ca = *baseA;
        char cb = *baseB;
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) {
            return false;
        }
        ++baseA;
        ++baseB;
    }
    return *baseA == '\0' && *baseB == '\0';
}

} // namespace

u32 RuntimeAssets::reloadProduct(const char *productPath, AssetError *error) noexcept
{
    clearAssetError(error);
    if (productPath == nullptr || productPath[0] == '\0') {
        return 0u;
    }
    u32 reloaded = 0u;
    for (u32 i = 0u; i < kMaxRuntimeModels; ++i) {
        ModelSlot &slot = models_[i];
        if (!slot.alive || slot.path.empty()) {
            continue;
        }
        if (slot.path == productPath || sameFileName(slot.path, productPath)) {
            RuntimeModelHandle handle;
            handle.index = i;
            handle.generation = slot.generation;
            if (reloadModel(handle, error)) {
                ++reloaded;
            } else {
                return reloaded;
            }
        }
    }
    for (u32 i = 0u; i < kMaxRuntimeTextures; ++i) {
        TextureSlot &slot = textures_[i];
        if (!slot.alive || slot.modelOwned || slot.path.empty()) {
            continue;
        }
        if (slot.path == productPath || sameFileName(slot.path, productPath)) {
            RuntimeTextureHandle handle;
            handle.index = i;
            handle.generation = slot.generation;
            if (reloadTexture(handle, error)) {
                ++reloaded;
            } else {
                return reloaded;
            }
        }
    }
    return reloaded;
}

bool RuntimeAssets::addRefModel(RuntimeModelHandle handle) noexcept
{
    if (!validModelSlot(handle)) {
        return false;
    }
    ++models_[handle.index].refCount;
    return true;
}

bool RuntimeAssets::releaseModel(RuntimeModelHandle handle) noexcept
{
    if (!validModelSlot(handle)) {
        return false;
    }
    ModelSlot &slot = models_[handle.index];
    if (slot.refCount > 0u) {
        --slot.refCount;
    }
    if (slot.refCount == 0u) {
        releaseModelTextures(handle.index);
        clearModelData(handle.index);
        writeGeometry();
    }
    return true;
}

u32 RuntimeAssets::modelRefCount(RuntimeModelHandle handle) const noexcept
{
    return validModelSlot(handle) ? models_[handle.index].refCount : 0u;
}

RuntimeModelHandle RuntimeAssets::findModel(const char *path) const noexcept
{
    if (path == nullptr) {
        return RuntimeModelHandle{};
    }
    for (u32 i = 0u; i < kMaxRuntimeModels; ++i) {
        if (models_[i].alive && models_[i].path == path) {
            RuntimeModelHandle handle;
            handle.index = i;
            handle.generation = models_[i].generation;
            return handle;
        }
    }
    return RuntimeModelHandle{};
}

const char *RuntimeAssets::modelPath(RuntimeModelHandle handle) const noexcept
{
    return validModelSlot(handle) ? models_[handle.index].path.c_str() : "";
}

RuntimeModelInfo RuntimeAssets::modelInfo(RuntimeModelHandle handle) const noexcept
{
    RuntimeModelInfo info;
    if (!validModelSlot(handle)) {
        return info;
    }
    const ModelSlot &slot = models_[handle.index];
    info.primitiveCount = slot.primitiveCount;
    info.materialCount = slot.materialCount;
    info.textureCount = static_cast<u32>(slot.embeddedTextures.size());
    info.radius = slot.radius;
    return info;
}

const RuntimeDrawPart *RuntimeAssets::parts(RuntimeModelHandle handle,
                                           u32 &outCount) const noexcept
{
    outCount = 0u;
    if (!validModelSlot(handle)) {
        return nullptr;
    }
    const ModelSlot &slot = models_[handle.index];
    outCount = static_cast<u32>(slot.parts.size());
    return slot.parts.empty() ? nullptr : slot.parts.data();
}

u32 RuntimeAssets::partCountForToken(u32 token) const noexcept
{
    const RuntimeModelHandle handle = RuntimeModelHandle::fromToken(token);
    if (!validModelSlot(handle)) {
        return 0u;
    }
    return static_cast<u32>(models_[handle.index].parts.size());
}

const ModelData *RuntimeAssets::modelData(RuntimeModelHandle handle) const noexcept
{
    return validModelSlot(handle) ? &models_[handle.index].data : nullptr;
}

const ModelData *RuntimeAssets::modelDataForToken(u32 token) const noexcept
{
    return modelData(RuntimeModelHandle::fromToken(token));
}

const RuntimeDrawPart *RuntimeAssets::partAt(u32 token, u32 index) const noexcept
{
    const RuntimeModelHandle handle = RuntimeModelHandle::fromToken(token);
    if (!validModelSlot(handle)) {
        return nullptr;
    }
    const ModelSlot &slot = models_[handle.index];
    return index < slot.parts.size() ? &slot.parts[index] : nullptr;
}

RuntimeTextureHandle RuntimeAssets::loadTexture(const char *path,
                                                AssetError *error) noexcept
{
    AssetError localError;
    clearAssetError(&localError);
    if (error != nullptr) {
        clearAssetError(error);
    }
    if (path == nullptr || path[0] == '\0') {
        setAssetError(&localError, AssetErrorCode::InvalidArgument, path,
                      "runtime: empty texture path");
        if (error != nullptr) {
            *error = localError;
        }
        return RuntimeTextureHandle{};
    }
    const RuntimeTextureHandle cached = findTexture(path);
    if (cached.valid()) {
        ++textures_[cached.index].refCount;
        return cached;
    }
    const u32 index = findFreeTextureSlot();
    if (index == 0xFFFFFFFFu) {
        setAssetError(&localError, AssetErrorCode::OutOfMemory, path,
                      "runtime: texture registry is full");
        if (error != nullptr) {
            *error = localError;
        }
        return RuntimeTextureHandle{};
    }
    TextureData data;
    if (!loadCookedTexture(path, data, &localError)) {
        if (error != nullptr) {
            *error = localError;
        }
        return RuntimeTextureHandle{};
    }
    renderer::RuntimeTexture converted;
    f32 *pixels = nullptr;
    f32 *normals = nullptr;
    if (!prepareTexture(data, converted, pixels, normals, &localError, path)) {
        if (error != nullptr) {
            *error = localError;
        }
        return RuntimeTextureHandle{};
    }
    converted.pageId = renderer::kRuntimeTextureBase + index;
    converted.materialId = index;
    TextureSlot &slot = textures_[index];
    slot = TextureSlot{};
    slot.alive = true;
    slot.generation = nextGeneration_++;
    if (nextGeneration_ == 0u || nextGeneration_ > 0xFFFFu) {
        nextGeneration_ = 1u;
    }
    slot.refCount = 1u;
    slot.modelOwned = false;
    slot.path = path;
    slot.texture = converted;
    slot.pixels = pixels;
    slot.normalPixels = normals;
    tableTextures_[index] = converted;
    rebuildPages();
    RuntimeTextureHandle handle;
    handle.index = index;
    handle.generation = slot.generation;
    return handle;
}

bool RuntimeAssets::reloadTexture(RuntimeTextureHandle handle, AssetError *error) noexcept
{
    AssetError localError;
    clearAssetError(&localError);
    if (error != nullptr) {
        clearAssetError(error);
    }
    if (!validTextureSlot(handle)) {
        setAssetError(&localError, AssetErrorCode::InvalidArgument, "",
                      "runtime: invalid texture handle");
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    TextureSlot &slot = textures_[handle.index];
    TextureData data;
    if (!loadCookedTexture(slot.path.c_str(), data, &localError)) {
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    renderer::RuntimeTexture converted;
    f32 *pixels = nullptr;
    f32 *normals = nullptr;
    if (!prepareTexture(data, converted, pixels, normals, &localError, slot.path.c_str())) {
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    converted.pageId = renderer::kRuntimeTextureBase + handle.index;
    converted.materialId = handle.index;
    std::free(slot.pixels);
    std::free(slot.normalPixels);
    slot.texture = converted;
    slot.pixels = pixels;
    slot.normalPixels = normals;
    tableTextures_[handle.index] = converted;
    rebuildPages();
    return true;
}

bool RuntimeAssets::addRefTexture(RuntimeTextureHandle handle) noexcept
{
    if (!validTextureSlot(handle)) {
        return false;
    }
    ++textures_[handle.index].refCount;
    return true;
}

bool RuntimeAssets::releaseTexture(RuntimeTextureHandle handle) noexcept
{
    if (!validTextureSlot(handle)) {
        return false;
    }
    TextureSlot &slot = textures_[handle.index];
    if (slot.refCount > 0u) {
        --slot.refCount;
    }
    if (slot.refCount == 0u) {
        releaseTextureSlot(handle.index);
    }
    return true;
}

u32 RuntimeAssets::textureRefCount(RuntimeTextureHandle handle) const noexcept
{
    return validTextureSlot(handle) ? textures_[handle.index].refCount : 0u;
}

RuntimeTextureHandle RuntimeAssets::findTexture(const char *path) const noexcept
{
    if (path == nullptr) {
        return RuntimeTextureHandle{};
    }
    for (u32 i = 0u; i < kMaxRuntimeTextures; ++i) {
        if (textures_[i].alive && !textures_[i].modelOwned &&
            textures_[i].path == path) {
            RuntimeTextureHandle handle;
            handle.index = i;
            handle.generation = textures_[i].generation;
            return handle;
        }
    }
    return RuntimeTextureHandle{};
}

const renderer::RuntimeTexture *RuntimeAssets::runtimeTexture(
    RuntimeTextureHandle handle) const noexcept
{
    return validTextureSlot(handle) ? &textures_[handle.index].texture : nullptr;
}

u32 RuntimeAssets::modelCount() const noexcept
{
    u32 count = 0u;
    for (u32 i = 0u; i < kMaxRuntimeModels; ++i) {
        if (models_[i].alive) {
            ++count;
        }
    }
    return count;
}

u32 RuntimeAssets::textureCount() const noexcept
{
    u32 count = 0u;
    for (u32 i = 0u; i < kMaxRuntimeTextures; ++i) {
        if (textures_[i].alive) {
            ++count;
        }
    }
    return count;
}

bool RuntimeAssets::hasRenderableAssets() const noexcept
{
    for (u32 i = 0u; i < kMaxRuntimeModels; ++i) {
        if (models_[i].alive && !models_[i].parts.empty()) {
            return true;
        }
    }
    return false;
}

const renderer::RuntimeTextureTable *RuntimeAssets::textureTable() const noexcept
{
    return &table_;
}

} // namespace apex::assets
