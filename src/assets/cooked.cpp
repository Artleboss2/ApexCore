#include "assets/cooked.h"

#include <cstring>

#include "assets/io.h"

namespace apex::assets {

namespace {

void appendU32(std::vector<u8> &out, u32 value) noexcept
{
    out.push_back(static_cast<u8>(value & 0xFFu));
    out.push_back(static_cast<u8>((value >> 8) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 16) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 24) & 0xFFu));
}

void appendI32(std::vector<u8> &out, i32 value) noexcept
{
    appendU32(out, static_cast<u32>(value));
}

void appendF32(std::vector<u8> &out, f32 value) noexcept
{
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    appendU32(out, bits);
}

void appendBytes(std::vector<u8> &out, const void *data, usize size) noexcept
{
    if (size == 0) {
        return;
    }
    const u8 *bytes = static_cast<const u8 *>(data);
    out.insert(out.end(), bytes, bytes + size);
}

void appendName(std::vector<u8> &out, const char *name) noexcept
{
    char buffer[64]{};
    std::snprintf(buffer, sizeof(buffer), "%s", name != nullptr ? name : "");
    appendBytes(out, buffer, sizeof(buffer));
}

struct Reader {
    const u8 *data = nullptr;
    usize size = 0;
    usize at = 0;

    bool readBytes(void *out, usize count) noexcept
    {
        if (count > size - at) {
            return false;
        }
        if (count > 0) {
            std::memcpy(out, data + at, count);
        }
        at += count;
        return true;
    }

    bool readU32(u32 &out) noexcept
    {
        u8 bytes[4]{};
        if (!readBytes(bytes, 4)) {
            return false;
        }
        out = static_cast<u32>(bytes[0]) | (static_cast<u32>(bytes[1]) << 8) |
              (static_cast<u32>(bytes[2]) << 16) | (static_cast<u32>(bytes[3]) << 24);
        return true;
    }

    bool readI32(i32 &out) noexcept
    {
        u32 value = 0;
        if (!readU32(value)) {
            return false;
        }
        out = static_cast<i32>(value);
        return true;
    }

    bool readF32(f32 &out) noexcept
    {
        u32 bits = 0;
        if (!readU32(bits)) {
            return false;
        }
        std::memcpy(&out, &bits, sizeof(out));
        return true;
    }

    bool readName(char (&out)[64]) noexcept
    {
        if (!readBytes(out, sizeof(out))) {
            return false;
        }
        out[sizeof(out) - 1] = '\0';
        return true;
    }
};

bool fail(AssetError *error, const char *file, const char *message) noexcept
{
    setAssetError(error, AssetErrorCode::CorruptData, file, message);
    return false;
}

bool readHeader(Reader &reader, const char magic[4], u32 &version, AssetError *error,
                const char *file) noexcept
{
    char actual[4]{};
    if (!reader.readBytes(actual, 4) || std::memcmp(actual, magic, 4) != 0) {
        return fail(error, file, "cooked: bad magic");
    }
    if (!reader.readU32(version)) {
        return fail(error, file, "cooked: truncated header");
    }
    if (version != kCookedFormatVersion) {
        return fail(error, file, "cooked: unsupported version");
    }
    return true;
}

bool writeProduct(const std::vector<u8> &bytes, const char *path, AssetError *error) noexcept
{
    return writeFile(path, bytes.data(), bytes.size(), error);
}

bool readProduct(const char *path, std::vector<u8> &bytes, AssetError *error) noexcept
{
    return readFile(path, bytes, error);
}

bool readMip(Reader &reader, MipLevel &mip, AssetError *error, const char *file) noexcept
{
    if (!reader.readU32(mip.width) || !reader.readU32(mip.height)) {
        return fail(error, file, "cooked: truncated mip header");
    }
    if (mip.width == 0 || mip.height == 0 || mip.width > 16384u || mip.height > 16384u) {
        return fail(error, file, "cooked: invalid mip dimensions");
    }
    const u64 bytes = static_cast<u64>(mip.width) * mip.height * 4u;
    if (bytes > reader.size - reader.at) {
        return fail(error, file, "cooked: truncated mip pixels");
    }
    mip.pixels.resize(static_cast<usize>(bytes));
    if (!reader.readBytes(mip.pixels.data(), mip.pixels.size())) {
        return fail(error, file, "cooked: truncated mip pixels");
    }
    return true;
}

void writeMip(std::vector<u8> &out, const MipLevel &mip) noexcept
{
    appendU32(out, mip.width);
    appendU32(out, mip.height);
    appendBytes(out, mip.pixels.data(), mip.pixels.size());
}

} // namespace

bool saveCookedTexture(const TextureData &texture, const char *path, AssetError *error) noexcept
{
    clearAssetError(error);
    if (!texture.valid()) {
        setAssetError(error, AssetErrorCode::Validation, path, "texture: no mip level");
        return false;
    }
    if (texture.mips.size() > 32u) {
        setAssetError(error, AssetErrorCode::Validation, path, "texture: too many mip levels");
        return false;
    }
    std::vector<u8> out;
    appendBytes(out, "APXT", 4);
    appendU32(out, kCookedFormatVersion);
    appendU32(out, texture.width());
    appendU32(out, texture.height());
    appendU32(out, static_cast<u32>(texture.mips.size()));
    for (const MipLevel &mip : texture.mips) {
        writeMip(out, mip);
    }
    return writeProduct(out, path, error);
}

bool loadCookedTexture(const char *path, TextureData &out, AssetError *error) noexcept
{
    clearAssetError(error);
    out = TextureData{};
    std::vector<u8> bytes;
    if (!readProduct(path, bytes, error)) {
        return false;
    }
    Reader reader{bytes.data(), bytes.size(), 0};
    u32 version = 0;
    if (!readHeader(reader, "APXT", version, error, path)) {
        return false;
    }
    u32 width = 0;
    u32 height = 0;
    u32 mipCount = 0;
    if (!reader.readU32(width) || !reader.readU32(height) || !reader.readU32(mipCount)) {
        return fail(error, path, "texture: truncated header");
    }
    if (width == 0 || height == 0 || width > 16384u || height > 16384u || mipCount == 0 ||
        mipCount > 32u) {
        return fail(error, path, "texture: invalid dimensions or mip count");
    }
    out.mips.resize(mipCount);
    for (u32 i = 0; i < mipCount; ++i) {
        if (!readMip(reader, out.mips[i], error, path)) {
            return false;
        }
    }
    if (out.mips[0].width != width || out.mips[0].height != height) {
        return fail(error, path, "texture: base mip does not match header");
    }
    if (reader.at != reader.size) {
        return fail(error, path, "texture: trailing data");
    }
    return true;
}

bool saveCookedAudio(const AudioData &audio, const char *path, AssetError *error) noexcept
{
    clearAssetError(error);
    if (!audio.valid()) {
        setAssetError(error, AssetErrorCode::Validation, path, "audio: invalid clip");
        return false;
    }
    std::vector<u8> out;
    appendBytes(out, "APXA", 4);
    appendU32(out, kCookedFormatVersion);
    appendU32(out, audio.sampleRate);
    appendU32(out, audio.channels);
    appendU32(out, audio.frames);
    for (f32 sample : audio.samples) {
        appendF32(out, sample);
    }
    return writeProduct(out, path, error);
}

bool loadCookedAudio(const char *path, AudioData &out, AssetError *error) noexcept
{
    clearAssetError(error);
    out = AudioData{};
    std::vector<u8> bytes;
    if (!readProduct(path, bytes, error)) {
        return false;
    }
    Reader reader{bytes.data(), bytes.size(), 0};
    u32 version = 0;
    if (!readHeader(reader, "APXA", version, error, path)) {
        return false;
    }
    if (!reader.readU32(out.sampleRate) || !reader.readU32(out.channels) ||
        !reader.readU32(out.frames)) {
        return fail(error, path, "audio: truncated header");
    }
    if (out.sampleRate == 0 || out.sampleRate > 192000u || out.channels == 0 ||
        out.channels > 8u || out.frames == 0 || out.frames > 64u * 1024u * 1024u) {
        return fail(error, path, "audio: invalid header values");
    }
    const u64 sampleCount = static_cast<u64>(out.frames) * out.channels;
    if (sampleCount > (reader.size - reader.at) / 4u) {
        return fail(error, path, "audio: truncated samples");
    }
    out.samples.resize(static_cast<usize>(sampleCount));
    for (usize i = 0; i < out.samples.size(); ++i) {
        if (!reader.readF32(out.samples[i])) {
            return fail(error, path, "audio: truncated samples");
        }
    }
    if (reader.at != reader.size) {
        return fail(error, path, "audio: trailing data");
    }
    return true;
}

bool saveCookedModel(const ModelData &model, const char *path, AssetError *error) noexcept
{
    clearAssetError(error);
    std::vector<u8> out;
    appendBytes(out, "APXB", 4);
    appendU32(out, kCookedModelVersion);
    appendU32(out, static_cast<u32>(model.meshes.size()));
    appendU32(out, static_cast<u32>(model.materials.size()));
    appendU32(out, static_cast<u32>(model.textures.size()));
    appendU32(out, static_cast<u32>(model.nodes.size()));
    appendU32(out, static_cast<u32>(model.animations.size()));
    appendU32(out, static_cast<u32>(model.sceneRoots.size()));

    for (const Mesh &mesh : model.meshes) {
        appendName(out, mesh.name);
        appendU32(out, static_cast<u32>(mesh.primitives.size()));
        for (const MeshPrimitive &primitive : mesh.primitives) {
            appendI32(out, primitive.material);
            appendU32(out, static_cast<u32>(primitive.vertices.size()));
            appendU32(out, static_cast<u32>(primitive.indices.size()));
            for (const MeshVertex &vertex : primitive.vertices) {
                appendF32(out, vertex.position.x);
                appendF32(out, vertex.position.y);
                appendF32(out, vertex.position.z);
                appendF32(out, vertex.normal.x);
                appendF32(out, vertex.normal.y);
                appendF32(out, vertex.normal.z);
                appendF32(out, vertex.uv.x);
                appendF32(out, vertex.uv.y);
                appendF32(out, vertex.tangent.x);
                appendF32(out, vertex.tangent.y);
                appendF32(out, vertex.tangent.z);
                appendF32(out, vertex.tangentSign);
                for (u32 k = 0; k < 4u; ++k) {
                    appendU32(out, vertex.joints[k]);
                }
                for (u32 k = 0; k < 4u; ++k) {
                    appendF32(out, vertex.weights[k]);
                }
            }
            for (u32 index : primitive.indices) {
                appendU32(out, index);
            }
            // v4: cooked LOD levels after the base primitive.
            appendU32(out, static_cast<u32>(primitive.lods.size()));
            for (const MeshLod &lod : primitive.lods) {
                appendU32(out, static_cast<u32>(lod.vertices.size()));
                appendU32(out, static_cast<u32>(lod.indices.size()));
                for (const MeshVertex &vertex : lod.vertices) {
                    appendF32(out, vertex.position.x);
                    appendF32(out, vertex.position.y);
                    appendF32(out, vertex.position.z);
                    appendF32(out, vertex.normal.x);
                    appendF32(out, vertex.normal.y);
                    appendF32(out, vertex.normal.z);
                    appendF32(out, vertex.uv.x);
                    appendF32(out, vertex.uv.y);
                    appendF32(out, vertex.tangent.x);
                    appendF32(out, vertex.tangent.y);
                    appendF32(out, vertex.tangent.z);
                    appendF32(out, vertex.tangentSign);
                    for (u32 k = 0; k < 4u; ++k) {
                        appendU32(out, vertex.joints[k]);
                    }
                    for (u32 k = 0; k < 4u; ++k) {
                        appendF32(out, vertex.weights[k]);
                    }
                }
                for (u32 index : lod.indices) {
                    appendU32(out, index);
                }
            }
        }
    }

    for (const Material &material : model.materials) {
        appendName(out, material.name);
        appendF32(out, material.baseColor.x);
        appendF32(out, material.baseColor.y);
        appendF32(out, material.baseColor.z);
        appendF32(out, material.metallic);
        appendF32(out, material.roughness);
        appendF32(out, material.emissive.x);
        appendF32(out, material.emissive.y);
        appendF32(out, material.emissive.z);
        appendI32(out, material.baseColorTexture);
        appendU32(out, material.doubleSided ? 1u : 0u);
        // v3: alpha mode, cutoff, opacity, emissive intensity, UV scale, preset.
        appendU32(out, material.alphaMode);
        appendF32(out, material.alphaCutoff);
        appendF32(out, material.opacity);
        appendF32(out, material.emissiveIntensity);
        appendF32(out, material.uvScaleX);
        appendF32(out, material.uvScaleY);
        appendU32(out, material.preset);
    }

    for (const TextureData &texture : model.textures) {
        appendU32(out, static_cast<u32>(texture.mips.size()));
        for (const MipLevel &mip : texture.mips) {
            writeMip(out, mip);
        }
    }

    for (const Node &node : model.nodes) {
        appendName(out, node.name);
        appendI32(out, node.parent);
        appendI32(out, node.mesh);
        appendI32(out, node.skin);
        appendF32(out, node.local.position.x);
        appendF32(out, node.local.position.y);
        appendF32(out, node.local.position.z);
        appendF32(out, node.local.rotation.x);
        appendF32(out, node.local.rotation.y);
        appendF32(out, node.local.rotation.z);
        appendF32(out, node.local.scale.x);
        appendF32(out, node.local.scale.y);
        appendF32(out, node.local.scale.z);
        appendU32(out, static_cast<u32>(node.children.size()));
        for (i32 child : node.children) {
            appendI32(out, child);
        }
    }

    for (const Animation &animation : model.animations) {
        appendName(out, animation.name);
        appendU32(out, static_cast<u32>(animation.channels.size()));
        for (const AnimationChannel &channel : animation.channels) {
            appendU32(out, channel.node);
            appendU32(out, static_cast<u32>(channel.path));
            appendU32(out, static_cast<u32>(channel.interpolation));
            appendU32(out, channel.components);
            appendU32(out, static_cast<u32>(channel.times.size()));
            for (f32 time : channel.times) {
                appendF32(out, time);
            }
            appendU32(out, static_cast<u32>(channel.values.size()));
            for (f32 value : channel.values) {
                appendF32(out, value);
            }
        }
    }

    for (u32 root : model.sceneRoots) {
        appendU32(out, root);
    }

    // v2: skins after the scene roots. Inverse bind matrices are stored in
    // column-major order, exactly as Mat4 uses them.
    appendU32(out, static_cast<u32>(model.skins.size()));
    for (const Skin &skin : model.skins) {
        appendName(out, skin.name);
        appendU32(out, static_cast<u32>(skin.joints.size()));
        for (u32 joint : skin.joints) {
            appendU32(out, joint);
        }
        appendU32(out, static_cast<u32>(skin.inverseBindMatrices.size()));
        for (const Mat4 &matrix : skin.inverseBindMatrices) {
            for (u32 i = 0; i < 16u; ++i) {
                appendF32(out, matrix.m[i]);
            }
        }
        appendI32(out, skin.skeletonRoot);
    }
    return writeProduct(out, path, error);
}

bool loadCookedModel(const char *path, ModelData &out, AssetError *error) noexcept
{
    clearAssetError(error);
    out = ModelData{};
    std::vector<u8> bytes;
    if (!readProduct(path, bytes, error)) {
        return false;
    }
    Reader reader{bytes.data(), bytes.size(), 0};
    u32 version = 0;
    {
        char magic[4]{};
        if (!reader.readBytes(magic, 4) || std::memcmp(magic, "APXB", 4) != 0) {
            return fail(error, path, "cooked: bad magic");
        }
        if (!reader.readU32(version)) {
            return fail(error, path, "cooked: truncated header");
        }
        if (version < 1u || version > kCookedModelVersion) {
            return fail(error, path, "cooked: unsupported version");
        }
    }
    u32 meshCount = 0;
    u32 materialCount = 0;
    u32 textureCount = 0;
    u32 nodeCount = 0;
    u32 animationCount = 0;
    u32 rootCount = 0;
    if (!reader.readU32(meshCount) || !reader.readU32(materialCount) ||
        !reader.readU32(textureCount) || !reader.readU32(nodeCount) ||
        !reader.readU32(animationCount) || !reader.readU32(rootCount)) {
        return fail(error, path, "model: truncated header");
    }
    if (meshCount > 65536u || materialCount > 65536u || textureCount > 4096u ||
        nodeCount > 65536u || animationCount > 65536u || rootCount > 65536u) {
        return fail(error, path, "model: unreasonable counts");
    }

    out.meshes.resize(meshCount);
    for (Mesh &mesh : out.meshes) {
        if (!reader.readName(mesh.name)) {
            return fail(error, path, "model: truncated mesh name");
        }
        u32 primitiveCount = 0;
        if (!reader.readU32(primitiveCount) || primitiveCount > 65536u) {
            return fail(error, path, "model: invalid primitive count");
        }
        mesh.primitives.resize(primitiveCount);
        for (MeshPrimitive &primitive : mesh.primitives) {
            u32 vertexCount = 0;
            u32 indexCount = 0;
            if (!reader.readI32(primitive.material) || !reader.readU32(vertexCount) ||
                !reader.readU32(indexCount)) {
                return fail(error, path, "model: truncated primitive header");
            }
            if (vertexCount > 16u * 1024u * 1024u || indexCount > 64u * 1024u * 1024u) {
                return fail(error, path, "model: primitive too large");
            }
            const u64 vertexBytes = version >= 2u ? 80u : 48u;
            if (static_cast<u64>(vertexCount) * vertexBytes > reader.size - reader.at ||
                static_cast<u64>(indexCount) * 4u > reader.size - reader.at) {
                return fail(error, path, "model: truncated primitive data");
            }
            primitive.vertices.resize(vertexCount);
            for (MeshVertex &vertex : primitive.vertices) {
                f32 values[12]{};
                for (f32 &value : values) {
                    if (!reader.readF32(value)) {
                        return fail(error, path, "model: truncated vertex");
                    }
                }
                vertex.position = Vec3(values[0], values[1], values[2]);
                vertex.normal = Vec3(values[3], values[4], values[5]);
                vertex.uv = Vec2(values[6], values[7]);
                vertex.tangent = Vec3(values[8], values[9], values[10]);
                vertex.tangentSign = values[11];
                if (version >= 2u) {
                    for (u32 k = 0; k < 4u; ++k) {
                        if (!reader.readU32(vertex.joints[k])) {
                            return fail(error, path, "model: truncated vertex joints");
                        }
                    }
                    for (u32 k = 0; k < 4u; ++k) {
                        if (!reader.readF32(vertex.weights[k])) {
                            return fail(error, path, "model: truncated vertex weights");
                        }
                    }
                }
            }
            primitive.indices.resize(indexCount);
            for (u32 &index : primitive.indices) {
                if (!reader.readU32(index)) {
                    return fail(error, path, "model: truncated index");
                }
                if (index >= vertexCount) {
                    return fail(error, path, "model: index out of range");
                }
            }
            if (version >= 4u) {
                u32 lodCount = 0;
                if (!reader.readU32(lodCount) || lodCount > 16u) {
                    return fail(error, path, "model: invalid lod count");
                }
                primitive.lods.resize(lodCount);
                for (MeshLod &lod : primitive.lods) {
                    u32 lodVertexCount = 0;
                    u32 lodIndexCount = 0;
                    if (!reader.readU32(lodVertexCount) || !reader.readU32(lodIndexCount) ||
                        lodVertexCount > 16u * 1024u * 1024u ||
                        lodIndexCount > 64u * 1024u * 1024u) {
                        return fail(error, path, "model: invalid lod header");
                    }
                    if (static_cast<u64>(lodVertexCount) * 80u > reader.size - reader.at ||
                        static_cast<u64>(lodIndexCount) * 4u > reader.size - reader.at) {
                        return fail(error, path, "model: truncated lod data");
                    }
                    lod.vertices.resize(lodVertexCount);
                    for (MeshVertex &vertex : lod.vertices) {
                        f32 values[12]{};
                        for (f32 &value : values) {
                            if (!reader.readF32(value)) {
                                return fail(error, path, "model: truncated lod vertex");
                            }
                        }
                        vertex.position = Vec3(values[0], values[1], values[2]);
                        vertex.normal = Vec3(values[3], values[4], values[5]);
                        vertex.uv = Vec2(values[6], values[7]);
                        vertex.tangent = Vec3(values[8], values[9], values[10]);
                        vertex.tangentSign = values[11];
                        for (u32 k = 0; k < 4u; ++k) {
                            if (!reader.readU32(vertex.joints[k])) {
                                return fail(error, path, "model: truncated lod vertex joints");
                            }
                        }
                        for (u32 k = 0; k < 4u; ++k) {
                            if (!reader.readF32(vertex.weights[k])) {
                                return fail(error, path, "model: truncated lod vertex weights");
                            }
                        }
                    }
                    lod.indices.resize(lodIndexCount);
                    for (u32 &index : lod.indices) {
                        if (!reader.readU32(index)) {
                            return fail(error, path, "model: truncated lod index");
                        }
                        if (index >= lodVertexCount) {
                            return fail(error, path, "model: lod index out of range");
                        }
                    }
                }
            }
        }
    }

    out.materials.resize(materialCount);
    for (Material &material : out.materials) {
        if (!reader.readName(material.name)) {
            return fail(error, path, "model: truncated material name");
        }
        f32 values[8]{};
        for (f32 &value : values) {
            if (!reader.readF32(value)) {
                return fail(error, path, "model: truncated material");
            }
        }
        material.baseColor = Vec3(values[0], values[1], values[2]);
        material.metallic = values[3];
        material.roughness = values[4];
        material.emissive = Vec3(values[5], values[6], values[7]);
        u32 doubleSided = 0;
        if (!reader.readI32(material.baseColorTexture) || !reader.readU32(doubleSided)) {
            return fail(error, path, "model: truncated material");
        }
        material.doubleSided = doubleSided != 0;
        if (version >= 3u) {
            if (!reader.readU32(material.alphaMode) ||
                !reader.readF32(material.alphaCutoff) ||
                !reader.readF32(material.opacity) ||
                !reader.readF32(material.emissiveIntensity) ||
                !reader.readF32(material.uvScaleX) ||
                !reader.readF32(material.uvScaleY) ||
                !reader.readU32(material.preset)) {
                return fail(error, path, "model: truncated material v3");
            }
            if (material.alphaMode > 2u || material.preset > 4u) {
                return fail(error, path, "model: invalid material enum");
            }
        }
    }

    out.textures.resize(textureCount);
    for (TextureData &texture : out.textures) {
        u32 mipCount = 0;
        if (!reader.readU32(mipCount) || mipCount == 0 || mipCount > 32u) {
            return fail(error, path, "model: invalid texture mip count");
        }
        texture.mips.resize(mipCount);
        for (MipLevel &mip : texture.mips) {
            if (!readMip(reader, mip, error, path)) {
                return false;
            }
        }
    }
    out.images.resize(out.textures.size());
    for (usize i = 0; i < out.textures.size(); ++i) {
        if (!out.textures[i].mips.empty()) {
            out.images[i].width = out.textures[i].mips[0].width;
            out.images[i].height = out.textures[i].mips[0].height;
            out.images[i].pixels = out.textures[i].mips[0].pixels;
        }
    }

    out.nodes.resize(nodeCount);
    for (Node &node : out.nodes) {
        if (!reader.readName(node.name) || !reader.readI32(node.parent) ||
            !reader.readI32(node.mesh)) {
            return fail(error, path, "model: truncated node");
        }
        if (version >= 2u && !reader.readI32(node.skin)) {
            return fail(error, path, "model: truncated node skin");
        }
        f32 values[9]{};
        for (f32 &value : values) {
            if (!reader.readF32(value)) {
                return fail(error, path, "model: truncated node transform");
            }
        }
        node.local.position = Vec3(values[0], values[1], values[2]);
        node.local.rotation = Vec3(values[3], values[4], values[5]);
        node.local.scale = Vec3(values[6], values[7], values[8]);
        u32 childCount = 0;
        if (!reader.readU32(childCount) || childCount > 65536u) {
            return fail(error, path, "model: invalid child count");
        }
        node.children.resize(childCount);
        for (i32 &child : node.children) {
            if (!reader.readI32(child) || child < 0 || static_cast<u32>(child) >= nodeCount) {
                return fail(error, path, "model: child node out of range");
            }
        }
    }

    out.animations.resize(animationCount);
    for (Animation &animation : out.animations) {
        if (!reader.readName(animation.name)) {
            return fail(error, path, "model: truncated animation name");
        }
        u32 channelCount = 0;
        if (!reader.readU32(channelCount) || channelCount > 65536u) {
            return fail(error, path, "model: invalid channel count");
        }
        animation.channels.resize(channelCount);
        for (AnimationChannel &channel : animation.channels) {
            u32 pathValue = 0;
            u32 interpolation = 0;
            u32 keyCount = 0;
            u32 valueCount = 0;
            if (!reader.readU32(channel.node) || !reader.readU32(pathValue) ||
                !reader.readU32(interpolation) || !reader.readU32(channel.components) ||
                !reader.readU32(keyCount)) {
                return fail(error, path, "model: truncated animation channel");
            }
            if (channel.node >= nodeCount || pathValue > 3u || interpolation > 2u ||
                keyCount > 16u * 1024u * 1024u) {
                return fail(error, path, "model: invalid animation channel");
            }
            channel.path = static_cast<AnimationChannel::Path>(pathValue);
            channel.interpolation = static_cast<AnimationChannel::Interpolation>(interpolation);
            channel.times.resize(keyCount);
            for (f32 &time : channel.times) {
                if (!reader.readF32(time)) {
                    return fail(error, path, "model: truncated animation times");
                }
            }
            if (!reader.readU32(valueCount) || valueCount > 64u * 1024u * 1024u) {
                return fail(error, path, "model: invalid animation value count");
            }
            channel.values.resize(valueCount);
            for (f32 &value : channel.values) {
                if (!reader.readF32(value)) {
                    return fail(error, path, "model: truncated animation values");
                }
            }
        }
    }

    out.sceneRoots.resize(rootCount);
    for (u32 &root : out.sceneRoots) {
        if (!reader.readU32(root) || root >= nodeCount) {
            return fail(error, path, "model: scene root out of range");
        }
    }
    if (version >= 2u) {
        u32 skinCount = 0;
        if (!reader.readU32(skinCount) || skinCount > 65536u) {
            return fail(error, path, "model: invalid skin count");
        }
        out.skins.resize(skinCount);
        for (Skin &skin : out.skins) {
            if (!reader.readName(skin.name)) {
                return fail(error, path, "model: truncated skin name");
            }
            u32 jointCount = 0;
            if (!reader.readU32(jointCount) || jointCount > 65536u ||
                static_cast<u64>(jointCount) * 4u > reader.size - reader.at) {
                return fail(error, path, "model: invalid skin joint count");
            }
            skin.joints.resize(jointCount);
            for (u32 &joint : skin.joints) {
                if (!reader.readU32(joint) || joint >= nodeCount) {
                    return fail(error, path, "model: skin joint out of range");
                }
            }
            u32 matrixCount = 0;
            if (!reader.readU32(matrixCount) || matrixCount > 65536u ||
                static_cast<u64>(matrixCount) * 64u > reader.size - reader.at) {
                return fail(error, path, "model: invalid inverse bind count");
            }
            skin.inverseBindMatrices.resize(matrixCount);
            for (Mat4 &matrix : skin.inverseBindMatrices) {
                for (u32 i = 0; i < 16u; ++i) {
                    if (!reader.readF32(matrix.m[i])) {
                        return fail(error, path, "model: truncated inverse bind matrix");
                    }
                }
            }
            if (!reader.readI32(skin.skeletonRoot)) {
                return fail(error, path, "model: truncated skin root");
            }
            if (skin.skeletonRoot < -1 ||
                (skin.skeletonRoot >= 0 &&
                 static_cast<u32>(skin.skeletonRoot) >= nodeCount)) {
                return fail(error, path, "model: skin root out of range");
            }
        }
        for (const Node &node : out.nodes) {
            if (node.skin >= 0 && static_cast<u32>(node.skin) >= out.skins.size()) {
                return fail(error, path, "model: node skin out of range");
            }
        }
    }
    if (reader.at != reader.size) {
        return fail(error, path, "model: trailing data");
    }
    return true;
}

} // namespace apex::assets
