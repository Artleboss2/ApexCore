#include "assets/gltf.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "assets/image.h"
#include "assets/io.h"
#include "assets/json.h"

namespace apex::assets {

namespace {

struct Buffer {
    std::vector<u8> data;
    usize length = 0;
};

struct BufferView {
    u32 buffer = 0;
    u32 byteOffset = 0;
    u32 byteLength = 0;
    u32 byteStride = 0;
};

struct Accessor {
    i32 bufferView = -1;
    u32 byteOffset = 0;
    u32 componentType = 0;
    u32 count = 0;
    u32 components = 0;
    bool normalized = false;
};

u32 readU32LE(const u8 *p) noexcept
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

bool fail(AssetError *error, AssetErrorCode code, const char *file, const char *message) noexcept
{
    setAssetError(error, code, file, message);
    return false;
}

void copyName(char (&dst)[64], const std::string &src) noexcept
{
    std::snprintf(dst, sizeof(dst), "%s", src.c_str());
}

bool getNumber(const JsonValue &object, const char *key, f64 &out, bool required,
               AssetError *error, const char *file) noexcept
{
    const JsonValue *value = object.find(key);
    if (value == nullptr) {
        if (required) {
            char message[128];
            std::snprintf(message, sizeof(message), "gltf: missing '%s'", key);
            return fail(error, AssetErrorCode::Validation, file, message);
        }
        return true;
    }
    if (!value->isNumber()) {
        char message[128];
        std::snprintf(message, sizeof(message), "gltf: '%s' must be a number", key);
        return fail(error, AssetErrorCode::Validation, file, message);
    }
    out = value->number;
    return true;
}

bool getIndex(const JsonValue &object, const char *key, i32 &out, bool required,
              AssetError *error, const char *file) noexcept
{
    f64 number = 0.0;
    const JsonValue *value = object.find(key);
    if (value == nullptr) {
        if (required) {
            char message[128];
            std::snprintf(message, sizeof(message), "gltf: missing '%s'", key);
            return fail(error, AssetErrorCode::Validation, file, message);
        }
        return true;
    }
    if (!value->isNumber() || value->number < 0.0 || value->number > 2147483647.0) {
        char message[128];
        std::snprintf(message, sizeof(message), "gltf: '%s' must be a non-negative integer", key);
        return fail(error, AssetErrorCode::Validation, file, message);
    }
    number = value->number;
    out = static_cast<i32>(number);
    return true;
}

bool readFloats(const JsonValue *array, f32 *out, u32 count, AssetError *error,
                const char *file, const char *what) noexcept
{
    if (array == nullptr || !array->isArray() || array->array.size() != count) {
        char message[128];
        std::snprintf(message, sizeof(message), "gltf: '%s' needs %u numbers", what, count);
        return fail(error, AssetErrorCode::Validation, file, message);
    }
    for (u32 i = 0; i < count; ++i) {
        if (!array->array[i].isNumber()) {
            char message[128];
            std::snprintf(message, sizeof(message), "gltf: '%s' must contain numbers", what);
            return fail(error, AssetErrorCode::Validation, file, message);
        }
        out[i] = static_cast<f32>(array->array[i].number);
    }
    return true;
}

bool base64Decode(const std::string &text, std::vector<u8> &out) noexcept
{
    out.clear();
    if (text.size() % 4u != 0) {
        return false;
    }
    auto valueOf = [](char c) -> i32 {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    out.reserve((text.size() / 4u) * 3u);
    for (usize i = 0; i < text.size(); i += 4u) {
        const char c0 = text[i];
        const char c1 = text[i + 1u];
        const char c2 = text[i + 2u];
        const char c3 = text[i + 3u];
        const i32 v0 = valueOf(c0);
        const i32 v1 = valueOf(c1);
        if (v0 < 0 || v1 < 0) {
            return false;
        }
        const bool pad2 = c2 == '=';
        const bool pad3 = c3 == '=';
        if (pad2 && !pad3) {
            return false;
        }
        const i32 v2 = pad2 ? 0 : valueOf(c2);
        const i32 v3 = pad3 ? 0 : valueOf(c3);
        if (v2 < 0 || v3 < 0) {
            return false;
        }
        out.push_back(static_cast<u8>((v0 << 2) | (v1 >> 4)));
        if (!pad2) {
            out.push_back(static_cast<u8>(((v1 & 0x0F) << 4) | (v2 >> 2)));
        }
        if (!pad3) {
            out.push_back(static_cast<u8>(((v2 & 0x03) << 6) | v3));
        }
    }
    return true;
}

bool decodeDataUri(const std::string &uri, std::vector<u8> &out) noexcept
{
    if (uri.compare(0, 5, "data:") != 0) {
        return false;
    }
    const std::size_t comma = uri.find(',');
    if (comma == std::string::npos) {
        return false;
    }
    const std::string header = uri.substr(5, comma - 5);
    if (header.find(";base64") == std::string::npos) {
        return false;
    }
    return base64Decode(uri.substr(comma + 1), out);
}

bool readUri(const std::string &uri, const std::string &baseDir, std::vector<u8> &out,
             std::vector<std::string> *dependencies, AssetError *error, const char *file) noexcept
{
    if (uri.compare(0, 5, "data:") == 0) {
        if (!decodeDataUri(uri, out)) {
            return fail(error, AssetErrorCode::CorruptData, file, "gltf: invalid data URI");
        }
        return true;
    }
    const std::string path = joinPath(baseDir.c_str(), uri.c_str());
    if (dependencies != nullptr) {
        dependencies->push_back(path);
    }
    return readFile(path.c_str(), out, error);
}

u32 componentCount(const std::string &type) noexcept
{
    if (type == "SCALAR") return 1;
    if (type == "VEC2") return 2;
    if (type == "VEC3") return 3;
    if (type == "VEC4") return 4;
    if (type == "MAT2") return 4;
    if (type == "MAT3") return 9;
    if (type == "MAT4") return 16;
    return 0;
}

u32 componentSize(u32 componentType) noexcept
{
    switch (componentType) {
    case 5120: return 1;
    case 5121: return 1;
    case 5122: return 2;
    case 5123: return 2;
    case 5125: return 4;
    case 5126: return 4;
    default: return 0;
    }
}

f32 readComponent(const u8 *p, u32 componentType, bool normalized) noexcept
{
    switch (componentType) {
    case 5120: {
        const std::int8_t v = static_cast<std::int8_t>(p[0]);
        return normalized ? static_cast<f32>(v) / 127.0f : static_cast<f32>(v);
    }
    case 5121: {
        const u8 v = p[0];
        return normalized ? static_cast<f32>(v) / 255.0f : static_cast<f32>(v);
    }
    case 5122: {
        std::int16_t v = 0;
        std::memcpy(&v, p, sizeof(v));
        return normalized ? static_cast<f32>(v) / 32767.0f : static_cast<f32>(v);
    }
    case 5123: {
        u16 v = 0;
        std::memcpy(&v, p, sizeof(v));
        return normalized ? static_cast<f32>(v) / 65535.0f : static_cast<f32>(v);
    }
    case 5125: {
        u32 v = 0;
        std::memcpy(&v, p, sizeof(v));
        return normalized ? static_cast<f32>(v) / 4294967295.0f : static_cast<f32>(v);
    }
    case 5126: {
        f32 v = 0.0f;
        std::memcpy(&v, p, sizeof(v));
        return v;
    }
    default:
        return 0.0f;
    }
}

bool readAccessorFloats(const std::vector<Buffer> &buffers, const std::vector<BufferView> &views,
                        const std::vector<Accessor> &accessors, u32 index, u32 expectedComponents,
                        std::vector<f32> &out, AssetError *error, const char *file) noexcept
{
    if (index >= accessors.size()) {
        return fail(error, AssetErrorCode::MissingReference, file, "gltf: accessor index out of range");
    }
    const Accessor &accessor = accessors[index];
    if (expectedComponents != 0 && accessor.components != expectedComponents) {
        char message[128];
        std::snprintf(message, sizeof(message), "gltf: accessor %u has wrong component count", index);
        return fail(error, AssetErrorCode::Validation, file, message);
    }
    if (accessor.bufferView < 0 ||
        static_cast<usize>(accessor.bufferView) >= views.size()) {
        return fail(error, AssetErrorCode::MissingReference, file, "gltf: accessor has no bufferView");
    }
    const BufferView &view = views[static_cast<usize>(accessor.bufferView)];
    if (view.buffer >= buffers.size()) {
        return fail(error, AssetErrorCode::MissingReference, file, "gltf: bufferView buffer out of range");
    }
    const Buffer &buffer = buffers[view.buffer];
    const u32 size = componentSize(accessor.componentType);
    if (size == 0) {
        return fail(error, AssetErrorCode::Unsupported, file, "gltf: unsupported accessor component type");
    }
    const u32 elementSize = size * accessor.components;
    const u32 stride = view.byteStride != 0 ? view.byteStride : elementSize;
    if (stride < elementSize) {
        return fail(error, AssetErrorCode::Validation, file, "gltf: bufferView stride too small");
    }
    const u64 viewEnd = static_cast<u64>(view.byteOffset) + view.byteLength;
    if (viewEnd > buffer.length) {
        return fail(error, AssetErrorCode::CorruptData, file, "gltf: bufferView outside buffer");
    }
    if (accessor.count > 0) {
        const u64 lastEnd = static_cast<u64>(accessor.byteOffset) +
                            static_cast<u64>(accessor.count - 1u) * stride + elementSize;
        if (lastEnd > view.byteLength) {
            return fail(error, AssetErrorCode::CorruptData, file, "gltf: accessor outside bufferView");
        }
    }
    out.resize(static_cast<usize>(accessor.count) * accessor.components);
    for (u32 i = 0; i < accessor.count; ++i) {
        const u8 *element = buffer.data.data() + view.byteOffset + accessor.byteOffset +
                            static_cast<usize>(i) * stride;
        for (u32 c = 0; c < accessor.components; ++c) {
            out[static_cast<usize>(i) * accessor.components + c] =
                readComponent(element + c * size, accessor.componentType, accessor.normalized);
        }
    }
    return true;
}

bool readAccessorIndices(const std::vector<Buffer> &buffers, const std::vector<BufferView> &views,
                         const std::vector<Accessor> &accessors, u32 index, std::vector<u32> &out,
                         AssetError *error, const char *file) noexcept
{
    if (index >= accessors.size()) {
        return fail(error, AssetErrorCode::MissingReference, file, "gltf: index accessor out of range");
    }
    const Accessor &accessor = accessors[index];
    if (accessor.components != 1) {
        return fail(error, AssetErrorCode::Validation, file, "gltf: index accessor must be SCALAR");
    }
    if (accessor.componentType != 5121 && accessor.componentType != 5123 &&
        accessor.componentType != 5125) {
        return fail(error, AssetErrorCode::Unsupported, file, "gltf: unsupported index component type");
    }
    if (accessor.bufferView < 0 ||
        static_cast<usize>(accessor.bufferView) >= views.size()) {
        return fail(error, AssetErrorCode::MissingReference, file, "gltf: index accessor has no bufferView");
    }
    const BufferView &view = views[static_cast<usize>(accessor.bufferView)];
    if (view.buffer >= buffers.size()) {
        return fail(error, AssetErrorCode::MissingReference, file, "gltf: index buffer out of range");
    }
    const Buffer &buffer = buffers[view.buffer];
    const u32 size = componentSize(accessor.componentType);
    const u32 stride = view.byteStride != 0 ? view.byteStride : size;
    if (stride < size) {
        return fail(error, AssetErrorCode::Validation, file, "gltf: index bufferView stride too small");
    }
    const u64 viewEnd = static_cast<u64>(view.byteOffset) + view.byteLength;
    if (viewEnd > buffer.length) {
        return fail(error, AssetErrorCode::CorruptData, file, "gltf: index bufferView outside buffer");
    }
    if (accessor.count > 0) {
        const u64 lastEnd = static_cast<u64>(accessor.byteOffset) +
                            static_cast<u64>(accessor.count - 1u) * stride + size;
        if (lastEnd > view.byteLength) {
            return fail(error, AssetErrorCode::CorruptData, file, "gltf: index accessor outside bufferView");
        }
    }
    out.resize(accessor.count);
    for (u32 i = 0; i < accessor.count; ++i) {
        const u8 *p = buffer.data.data() + view.byteOffset + accessor.byteOffset +
                      static_cast<usize>(i) * stride;
        if (accessor.componentType == 5121) {
            out[i] = p[0];
        } else if (accessor.componentType == 5123) {
            u16 v = 0;
            std::memcpy(&v, p, sizeof(v));
            out[i] = v;
        } else {
            u32 v = 0;
            std::memcpy(&v, p, sizeof(v));
            out[i] = v;
        }
    }
    return true;
}

Quat quatFromRotationMatrix(const f32 r[3][3]) noexcept
{
    const f32 trace = r[0][0] + r[1][1] + r[2][2];
    Quat q;
    if (trace > 0.0f) {
        const f32 s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (r[2][1] - r[1][2]) / s;
        q.y = (r[0][2] - r[2][0]) / s;
        q.z = (r[1][0] - r[0][1]) / s;
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const f32 s = std::sqrt(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2.0f;
        q.w = (r[2][1] - r[1][2]) / s;
        q.x = 0.25f * s;
        q.y = (r[0][1] + r[1][0]) / s;
        q.z = (r[0][2] + r[2][0]) / s;
    } else if (r[1][1] > r[2][2]) {
        const f32 s = std::sqrt(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2.0f;
        q.w = (r[0][2] - r[2][0]) / s;
        q.x = (r[0][1] + r[1][0]) / s;
        q.y = 0.25f * s;
        q.z = (r[1][2] + r[2][1]) / s;
    } else {
        const f32 s = std::sqrt(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2.0f;
        q.w = (r[1][0] - r[0][1]) / s;
        q.x = (r[0][2] + r[2][0]) / s;
        q.y = (r[1][2] + r[2][1]) / s;
        q.z = 0.25f * s;
    }
    return quatNormalize(q);
}

void decomposeMatrix(const f32 m[16], scene::TransformComponent &out) noexcept
{
    out.position = Vec3(m[12], m[13], m[14]);
    Vec3 col0(m[0], m[1], m[2]);
    Vec3 col1(m[4], m[5], m[6]);
    Vec3 col2(m[8], m[9], m[10]);
    const f32 sx = length(col0);
    const f32 sy = length(col1);
    const f32 sz = length(col2);
    out.scale = Vec3(sx > 1e-6f ? sx : 1.0f, sy > 1e-6f ? sy : 1.0f, sz > 1e-6f ? sz : 1.0f);
    if (sx > 1e-6f) col0 = col0 / sx;
    if (sy > 1e-6f) col1 = col1 / sy;
    if (sz > 1e-6f) col2 = col2 / sz;
    const f32 r[3][3] = {
        {col0.x, col1.x, col2.x},
        {col0.y, col1.y, col2.y},
        {col0.z, col1.z, col2.z},
    };
    out.rotation = eulerYXZFromQuat(quatFromRotationMatrix(r));
}

bool parseGltfJson(const JsonValue &root, const u8 *glbBin, usize glbBinSize,
                   const std::string &baseDir, ModelData &out, AssetError *error,
                   const char *file) noexcept
{
    if (!root.isObject()) {
        return fail(error, AssetErrorCode::InvalidFormat, file, "gltf: root must be an object");
    }
    const JsonValue *asset = root.find("asset");
    if (asset == nullptr || !asset->isObject()) {
        return fail(error, AssetErrorCode::Validation, file, "gltf: missing asset object");
    }
    const JsonValue *version = asset->find("version");
    if (version == nullptr || !version->isString() || version->string.empty() ||
        version->string[0] != '2') {
        return fail(error, AssetErrorCode::Unsupported, file, "gltf: only version 2.0 is supported");
    }

    std::vector<Buffer> buffers;
    if (const JsonValue *array = root.find("buffers")) {
        if (!array->isArray()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: buffers must be an array");
        }
        for (usize i = 0; i < array->array.size(); ++i) {
            const JsonValue &item = array->array[i];
            if (!item.isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: buffer must be an object");
            }
            f64 byteLength = 0.0;
            if (!getNumber(item, "byteLength", byteLength, true, error, file)) {
                return false;
            }
            if (byteLength <= 0.0 || byteLength > 512.0 * 1024.0 * 1024.0) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: invalid buffer byteLength");
            }
            Buffer buffer;
            buffer.length = static_cast<usize>(byteLength);
            const JsonValue *uri = item.find("uri");
            if (uri != nullptr) {
                if (!uri->isString()) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: buffer uri must be a string");
                }
                if (!readUri(uri->string, baseDir, buffer.data, &out.dependencies, error, file)) {
                    return false;
                }
            } else if (i == 0 && glbBin != nullptr) {
                buffer.data.assign(glbBin, glbBin + glbBinSize);
            } else {
                return fail(error, AssetErrorCode::MissingReference, file, "gltf: buffer has no uri");
            }
            if (buffer.data.size() < buffer.length) {
                return fail(error, AssetErrorCode::CorruptData, file, "gltf: buffer shorter than byteLength");
            }
            buffers.push_back(std::move(buffer));
        }
    }

    std::vector<BufferView> views;
    if (const JsonValue *array = root.find("bufferViews")) {
        if (!array->isArray()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: bufferViews must be an array");
        }
        for (usize i = 0; i < array->array.size(); ++i) {
            const JsonValue &item = array->array[i];
            if (!item.isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: bufferView must be an object");
            }
            BufferView view;
            i32 bufferIndex = -1;
            i32 byteLength = -1;
            i32 byteOffset = 0;
            i32 byteStride = 0;
            if (!getIndex(item, "buffer", bufferIndex, true, error, file) ||
                !getIndex(item, "byteLength", byteLength, true, error, file) ||
                !getIndex(item, "byteOffset", byteOffset, false, error, file) ||
                !getIndex(item, "byteStride", byteStride, false, error, file)) {
                return false;
            }
            if (bufferIndex < 0 || static_cast<usize>(bufferIndex) >= buffers.size()) {
                return fail(error, AssetErrorCode::MissingReference, file, "gltf: bufferView buffer out of range");
            }
            if (byteLength <= 0) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: bufferView byteLength must be positive");
            }
            view.buffer = static_cast<u32>(bufferIndex);
            view.byteOffset = static_cast<u32>(byteOffset);
            view.byteLength = static_cast<u32>(byteLength);
            view.byteStride = static_cast<u32>(byteStride);
            if (static_cast<u64>(view.byteOffset) + view.byteLength > buffers[view.buffer].length) {
                return fail(error, AssetErrorCode::CorruptData, file, "gltf: bufferView outside buffer");
            }
            views.push_back(view);
        }
    }

    std::vector<Accessor> accessors;
    if (const JsonValue *array = root.find("accessors")) {
        if (!array->isArray()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: accessors must be an array");
        }
        for (usize i = 0; i < array->array.size(); ++i) {
            const JsonValue &item = array->array[i];
            if (!item.isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: accessor must be an object");
            }
            Accessor accessor;
            i32 bufferView = -1;
            i32 byteOffset = 0;
            i32 componentType = 0;
            i32 count = 0;
            if (!getIndex(item, "bufferView", bufferView, false, error, file) ||
                !getIndex(item, "byteOffset", byteOffset, false, error, file) ||
                !getIndex(item, "componentType", componentType, true, error, file) ||
                !getIndex(item, "count", count, true, error, file)) {
                return false;
            }
            const JsonValue *type = item.find("type");
            if (type == nullptr || !type->isString()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: accessor type missing");
            }
            const u32 components = componentCount(type->string);
            if (components == 0) {
                return fail(error, AssetErrorCode::Unsupported, file, "gltf: unsupported accessor type");
            }
            if (componentSize(static_cast<u32>(componentType)) == 0) {
                return fail(error, AssetErrorCode::Unsupported, file, "gltf: unsupported accessor component type");
            }
            if (count <= 0 || static_cast<u64>(count) * components > 64ull * 1024ull * 1024ull) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: invalid accessor count");
            }
            accessor.bufferView = bufferView;
            accessor.byteOffset = static_cast<u32>(byteOffset);
            accessor.componentType = static_cast<u32>(componentType);
            accessor.count = static_cast<u32>(count);
            accessor.components = components;
            const JsonValue *normalized = item.find("normalized");
            accessor.normalized = normalized != nullptr && normalized->boolOr(false);
            if (accessor.bufferView >= 0 &&
                static_cast<usize>(accessor.bufferView) >= views.size()) {
                return fail(error, AssetErrorCode::MissingReference, file, "gltf: accessor bufferView out of range");
            }
            accessors.push_back(accessor);
        }
    }

    // Images
    if (const JsonValue *array = root.find("images")) {
        if (!array->isArray()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: images must be an array");
        }
        for (usize i = 0; i < array->array.size(); ++i) {
            const JsonValue &item = array->array[i];
            if (!item.isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: image must be an object");
            }
            std::vector<u8> bytes;
            const JsonValue *uri = item.find("uri");
            const JsonValue *bufferView = item.find("bufferView");
            if (uri != nullptr) {
                if (!uri->isString()) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: image uri must be a string");
                }
                if (!readUri(uri->string, baseDir, bytes, &out.dependencies, error, file)) {
                    return false;
                }
            } else if (bufferView != nullptr && bufferView->isNumber()) {
                const i32 viewIndex = static_cast<i32>(bufferView->number);
                if (viewIndex < 0 || static_cast<usize>(viewIndex) >= views.size()) {
                    return fail(error, AssetErrorCode::MissingReference, file, "gltf: image bufferView out of range");
                }
                const BufferView &view = views[static_cast<usize>(viewIndex)];
                const Buffer &buffer = buffers[view.buffer];
                bytes.assign(buffer.data.begin() + view.byteOffset,
                             buffer.data.begin() + view.byteOffset + view.byteLength);
            } else {
                return fail(error, AssetErrorCode::MissingReference, file, "gltf: image has no uri or bufferView");
            }
            Image image;
            AssetError imageError;
            if (!decodeImage(bytes.data(), bytes.size(), image, &imageError, file)) {
                char message[256];
                std::snprintf(message, sizeof(message), "image %zu: %.200s", i, imageError.message);
                setAssetError(error, imageError.code, file, message);
                return false;
            }
            out.images.push_back(std::move(image));
        }
    }

    // Textures
    std::vector<i32> textureImages;
    if (const JsonValue *array = root.find("textures")) {
        if (!array->isArray()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: textures must be an array");
        }
        for (usize i = 0; i < array->array.size(); ++i) {
            const JsonValue &item = array->array[i];
            if (!item.isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: texture must be an object");
            }
            i32 source = -1;
            if (!getIndex(item, "source", source, true, error, file)) {
                return false;
            }
            if (source < 0 || static_cast<usize>(source) >= out.images.size()) {
                return fail(error, AssetErrorCode::MissingReference, file, "gltf: texture source out of range");
            }
            textureImages.push_back(source);
        }
    }

    // Materials
    if (const JsonValue *array = root.find("materials")) {
        if (!array->isArray()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: materials must be an array");
        }
        for (usize i = 0; i < array->array.size(); ++i) {
            const JsonValue &item = array->array[i];
            if (!item.isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: material must be an object");
            }
            Material material;
            if (const JsonValue *name = item.find("name")) {
                if (name->isString()) copyName(material.name, name->string);
            }
            if (const JsonValue *pbr = item.find("pbrMetallicRoughness")) {
                if (!pbr->isObject()) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: pbrMetallicRoughness must be an object");
                }
                if (const JsonValue *factor = pbr->find("baseColorFactor")) {
                    f32 values[4]{1, 1, 1, 1};
                    if (!readFloats(factor, values, 4, error, file, "baseColorFactor")) {
                        return false;
                    }
                    material.baseColor = Vec3(values[0], values[1], values[2]);
                    material.opacity = values[3] >= 0.0f && values[3] <= 1.0f ? values[3] : 1.0f;
                }
                f64 metallic = 1.0;
                f64 roughness = 1.0;
                if (!getNumber(*pbr, "metallicFactor", metallic, false, error, file) ||
                    !getNumber(*pbr, "roughnessFactor", roughness, false, error, file)) {
                    return false;
                }
                material.metallic = static_cast<f32>(metallic);
                material.roughness = static_cast<f32>(roughness);
                if (const JsonValue *tex = pbr->find("baseColorTexture")) {
                    if (!tex->isObject()) {
                        return fail(error, AssetErrorCode::Validation, file, "gltf: baseColorTexture must be an object");
                    }
                    i32 index = -1;
                    if (!getIndex(*tex, "index", index, true, error, file)) {
                        return false;
                    }
                    if (index < 0 || static_cast<usize>(index) >= textureImages.size()) {
                        return fail(error, AssetErrorCode::MissingReference, file, "gltf: baseColorTexture index out of range");
                    }
                    material.baseColorTexture = index;
                }
            }
            if (const JsonValue *emissive = item.find("emissiveFactor")) {
                f32 values[3]{0, 0, 0};
                if (!readFloats(emissive, values, 3, error, file, "emissiveFactor")) {
                    return false;
                }
                material.emissive = Vec3(values[0], values[1], values[2]);
            }
            if (const JsonValue *doubleSided = item.find("doubleSided")) {
                material.doubleSided = doubleSided->boolOr(false);
            }
            if (const JsonValue *alphaMode = item.find("alphaMode")) {
                if (alphaMode->isString()) {
                    if (alphaMode->string == "MASK") {
                        material.alphaMode = 1u;
                    } else if (alphaMode->string == "BLEND") {
                        material.alphaMode = 2u;
                    }
                }
            }
            if (const JsonValue *cutoff = item.find("alphaCutoff")) {
                if (cutoff->isNumber()) {
                    material.alphaCutoff = static_cast<f32>(cutoff->number);
                }
            }
            out.materials.push_back(material);
        }
    }

    // Meshes
    const JsonValue *meshes = root.find("meshes");
    if (meshes == nullptr || !meshes->isArray() || meshes->array.empty()) {
        return fail(error, AssetErrorCode::Validation, file, "gltf: no mesh in file");
    }
    for (usize meshIndex = 0; meshIndex < meshes->array.size(); ++meshIndex) {
        const JsonValue &meshJson = meshes->array[meshIndex];
        if (!meshJson.isObject()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: mesh must be an object");
        }
        Mesh mesh;
        if (const JsonValue *name = meshJson.find("name")) {
            if (name->isString()) copyName(mesh.name, name->string);
        }
        const JsonValue *primitives = meshJson.find("primitives");
        if (primitives == nullptr || !primitives->isArray() || primitives->array.empty()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: mesh has no primitive");
        }
        for (usize primitiveIndex = 0; primitiveIndex < primitives->array.size(); ++primitiveIndex) {
            const JsonValue &primitiveJson = primitives->array[primitiveIndex];
            if (!primitiveJson.isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: primitive must be an object");
            }
            i32 mode = 4;
            if (!getIndex(primitiveJson, "mode", mode, false, error, file)) {
                return false;
            }
            if (mode != 4) {
                return fail(error, AssetErrorCode::Unsupported, file, "gltf: only triangle primitives are supported");
            }
            const JsonValue *attributes = primitiveJson.find("attributes");
            if (attributes == nullptr || !attributes->isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: primitive has no attributes");
            }
            i32 positionIndex = -1;
            if (!getIndex(*attributes, "POSITION", positionIndex, true, error, file)) {
                return false;
            }
            if (positionIndex < 0 || static_cast<usize>(positionIndex) >= accessors.size()) {
                return fail(error, AssetErrorCode::MissingReference, file, "gltf: POSITION accessor out of range");
            }
            const u32 vertexCount = accessors[static_cast<usize>(positionIndex)].count;
            std::vector<f32> positions;
            if (!readAccessorFloats(buffers, views, accessors, static_cast<u32>(positionIndex), 3,
                                    positions, error, file)) {
                return false;
            }
            MeshPrimitive primitive;
            primitive.vertices.resize(vertexCount);
            for (u32 i = 0; i < vertexCount; ++i) {
                primitive.vertices[i].position =
                    Vec3(positions[i * 3u], positions[i * 3u + 1u], positions[i * 3u + 2u]);
                primitive.vertices[i].normal = Vec3(0.0f, 0.0f, 0.0f);
            }
            i32 normalIndex = -1;
            if (getIndex(*attributes, "NORMAL", normalIndex, false, error, file) && normalIndex >= 0) {
                std::vector<f32> normals;
                if (!readAccessorFloats(buffers, views, accessors, static_cast<u32>(normalIndex), 3,
                                        normals, error, file)) {
                    return false;
                }
                if (normals.size() != static_cast<usize>(vertexCount) * 3u) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: NORMAL count mismatch");
                }
                for (u32 i = 0; i < vertexCount; ++i) {
                    primitive.vertices[i].normal =
                        Vec3(normals[i * 3u], normals[i * 3u + 1u], normals[i * 3u + 2u]);
                }
            }
            i32 uvIndex = -1;
            if (getIndex(*attributes, "TEXCOORD_0", uvIndex, false, error, file) && uvIndex >= 0) {
                std::vector<f32> uvs;
                if (!readAccessorFloats(buffers, views, accessors, static_cast<u32>(uvIndex), 2,
                                        uvs, error, file)) {
                    return false;
                }
                if (uvs.size() != static_cast<usize>(vertexCount) * 2u) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: TEXCOORD_0 count mismatch");
                }
                for (u32 i = 0; i < vertexCount; ++i) {
                    primitive.vertices[i].uv = Vec2(uvs[i * 2u], uvs[i * 2u + 1u]);
                }
            }
            i32 tangentIndex = -1;
            if (getIndex(*attributes, "TANGENT", tangentIndex, false, error, file) && tangentIndex >= 0) {
                std::vector<f32> tangents;
                if (!readAccessorFloats(buffers, views, accessors, static_cast<u32>(tangentIndex), 4,
                                        tangents, error, file)) {
                    return false;
                }
                if (tangents.size() != static_cast<usize>(vertexCount) * 4u) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: TANGENT count mismatch");
                }
                for (u32 i = 0; i < vertexCount; ++i) {
                    primitive.vertices[i].tangent =
                        Vec3(tangents[i * 4u], tangents[i * 4u + 1u], tangents[i * 4u + 2u]);
                    primitive.vertices[i].tangentSign = tangents[i * 4u + 3u];
                }
            }
            i32 jointsIndex = -1;
            i32 weightsIndex = -1;
            if (!getIndex(*attributes, "JOINTS_0", jointsIndex, false, error, file) ||
                !getIndex(*attributes, "WEIGHTS_0", weightsIndex, false, error, file)) {
                return false;
            }
            if ((jointsIndex >= 0) != (weightsIndex >= 0)) {
                return fail(error, AssetErrorCode::Validation, file,
                            "gltf: JOINTS_0 and WEIGHTS_0 must be provided together");
            }
            if (jointsIndex >= 0) {
                if (static_cast<usize>(jointsIndex) >= accessors.size() ||
                    static_cast<usize>(weightsIndex) >= accessors.size()) {
                    return fail(error, AssetErrorCode::MissingReference, file,
                                "gltf: skinning accessor out of range");
                }
                const Accessor &jointAccessor = accessors[static_cast<usize>(jointsIndex)];
                if (jointAccessor.componentType != 5121 && jointAccessor.componentType != 5123) {
                    return fail(error, AssetErrorCode::Unsupported, file,
                                "gltf: JOINTS_0 must use unsigned byte or short");
                }
                std::vector<f32> joints;
                std::vector<f32> weights;
                if (!readAccessorFloats(buffers, views, accessors, static_cast<u32>(jointsIndex), 4,
                                        joints, error, file) ||
                    !readAccessorFloats(buffers, views, accessors, static_cast<u32>(weightsIndex), 4,
                                        weights, error, file)) {
                    return false;
                }
                if (joints.size() != static_cast<usize>(vertexCount) * 4u ||
                    weights.size() != static_cast<usize>(vertexCount) * 4u) {
                    return fail(error, AssetErrorCode::Validation, file,
                                "gltf: skinning attribute count mismatch");
                }
                for (u32 i = 0; i < vertexCount; ++i) {
                    for (u32 k = 0; k < 4u; ++k) {
                        const f32 jointValue = joints[i * 4u + k];
                        primitive.vertices[i].joints[k] =
                            jointValue > 0.0f ? static_cast<u32>(jointValue + 0.5f) : 0u;
                        primitive.vertices[i].weights[k] = weights[i * 4u + k];
                    }
                }
            }
            i32 indicesIndex = -1;
            if (getIndex(primitiveJson, "indices", indicesIndex, false, error, file) && indicesIndex >= 0) {
                if (!readAccessorIndices(buffers, views, accessors, static_cast<u32>(indicesIndex),
                                         primitive.indices, error, file)) {
                    return false;
                }
                for (u32 index : primitive.indices) {
                    if (index >= vertexCount) {
                        return fail(error, AssetErrorCode::Validation, file, "gltf: index out of range");
                    }
                }
            } else {
                primitive.indices.resize(vertexCount);
                for (u32 i = 0; i < vertexCount; ++i) {
                    primitive.indices[i] = i;
                }
            }
            if (primitive.indices.size() % 3u != 0u) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: index count is not a multiple of 3");
            }
            i32 materialIndex = -1;
            if (getIndex(primitiveJson, "material", materialIndex, false, error, file) && materialIndex >= 0) {
                if (static_cast<usize>(materialIndex) >= out.materials.size()) {
                    return fail(error, AssetErrorCode::MissingReference, file, "gltf: material index out of range");
                }
                primitive.material = materialIndex;
            }
            mesh.primitives.push_back(std::move(primitive));
        }
        out.meshes.push_back(std::move(mesh));
    }

    // Nodes
    if (const JsonValue *nodes = root.find("nodes")) {
        if (!nodes->isArray()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: nodes must be an array");
        }
        out.nodes.resize(nodes->array.size());
        for (usize i = 0; i < nodes->array.size(); ++i) {
            const JsonValue &item = nodes->array[i];
            if (!item.isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: node must be an object");
            }
            Node &node = out.nodes[i];
            if (const JsonValue *name = item.find("name")) {
                if (name->isString()) copyName(node.name, name->string);
            }
            i32 meshIndex = -1;
            if (getIndex(item, "mesh", meshIndex, false, error, file) && meshIndex >= 0) {
                if (static_cast<usize>(meshIndex) >= out.meshes.size()) {
                    return fail(error, AssetErrorCode::MissingReference, file, "gltf: node mesh out of range");
                }
                node.mesh = meshIndex;
            }
            i32 skinIndex = -1;
            if (getIndex(item, "skin", skinIndex, false, error, file) && skinIndex >= 0) {
                node.skin = skinIndex;
            }
            if (const JsonValue *matrix = item.find("matrix")) {
                f32 values[16]{};
                if (!readFloats(matrix, values, 16, error, file, "matrix")) {
                    return false;
                }
                decomposeMatrix(values, node.local);
            } else {
                if (const JsonValue *translation = item.find("translation")) {
                    f32 values[3]{0, 0, 0};
                    if (!readFloats(translation, values, 3, error, file, "translation")) {
                        return false;
                    }
                    node.local.position = Vec3(values[0], values[1], values[2]);
                }
                if (const JsonValue *rotation = item.find("rotation")) {
                    f32 values[4]{0, 0, 0, 1};
                    if (!readFloats(rotation, values, 4, error, file, "rotation")) {
                        return false;
                    }
                    const Quat q = quatNormalize(Quat(values[0], values[1], values[2], values[3]));
                    node.local.rotation = eulerYXZFromQuat(q);
                }
                if (const JsonValue *scale = item.find("scale")) {
                    f32 values[3]{1, 1, 1};
                    if (!readFloats(scale, values, 3, error, file, "scale")) {
                        return false;
                    }
                    node.local.scale = Vec3(values[0], values[1], values[2]);
                }
            }
            if (const JsonValue *children = item.find("children")) {
                if (!children->isArray()) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: node children must be an array");
                }
                for (const JsonValue &child : children->array) {
                    if (!child.isNumber() || child.number < 0.0 ||
                        child.number >= static_cast<f64>(out.nodes.size())) {
                        return fail(error, AssetErrorCode::MissingReference, file, "gltf: child node out of range");
                    }
                    const i32 childIndex = static_cast<i32>(child.number);
                    node.children.push_back(childIndex);
                    out.nodes[static_cast<usize>(childIndex)].parent = static_cast<i32>(i);
                }
            }
        }
    }

    // Skins
    if (const JsonValue *skins = root.find("skins")) {
        if (!skins->isArray()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: skins must be an array");
        }
        for (usize skinIndex = 0; skinIndex < skins->array.size(); ++skinIndex) {
            const JsonValue &item = skins->array[skinIndex];
            if (!item.isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: skin must be an object");
            }
            Skin skin;
            if (const JsonValue *name = item.find("name")) {
                if (name->isString()) copyName(skin.name, name->string);
            }
            const JsonValue *joints = item.find("joints");
            if (joints == nullptr || !joints->isArray() || joints->array.empty()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: skin joints missing");
            }
            for (const JsonValue &joint : joints->array) {
                if (!joint.isNumber() || joint.number < 0.0 ||
                    joint.number >= static_cast<f64>(out.nodes.size())) {
                    return fail(error, AssetErrorCode::MissingReference, file,
                                "gltf: skin joint node out of range");
                }
                skin.joints.push_back(static_cast<u32>(joint.number));
            }
            i32 inverseBindIndex = -1;
            if (getIndex(item, "inverseBindMatrices", inverseBindIndex, false, error, file) &&
                inverseBindIndex >= 0) {
                if (static_cast<usize>(inverseBindIndex) >= accessors.size()) {
                    return fail(error, AssetErrorCode::MissingReference, file,
                                "gltf: inverseBindMatrices accessor out of range");
                }
                std::vector<f32> matrices;
                if (!readAccessorFloats(buffers, views, accessors,
                                        static_cast<u32>(inverseBindIndex), 16, matrices, error,
                                        file)) {
                    return false;
                }
                if (matrices.size() != skin.joints.size() * 16u) {
                    return fail(error, AssetErrorCode::Validation, file,
                                "gltf: inverseBindMatrices count mismatch");
                }
                skin.inverseBindMatrices.resize(skin.joints.size());
                for (usize j = 0; j < skin.joints.size(); ++j) {
                    Mat4 matrix = Mat4::identity();
                    for (u32 k = 0; k < 16u; ++k) {
                        matrix.m[k] = matrices[j * 16u + k];
                    }
                    skin.inverseBindMatrices[j] = matrix;
                }
            }
            i32 skeletonRoot = -1;
            if (getIndex(item, "skeleton", skeletonRoot, false, error, file) &&
                skeletonRoot >= 0) {
                if (static_cast<usize>(skeletonRoot) >= out.nodes.size()) {
                    return fail(error, AssetErrorCode::MissingReference, file,
                                "gltf: skin skeleton node out of range");
                }
                skin.skeletonRoot = skeletonRoot;
            }
            out.skins.push_back(std::move(skin));
        }
    }
    for (Node &node : out.nodes) {
        if (node.skin >= 0 && static_cast<usize>(node.skin) >= out.skins.size()) {
            return fail(error, AssetErrorCode::MissingReference, file,
                        "gltf: node skin out of range");
        }
    }

    // Scene roots
    if (const JsonValue *scenes = root.find("scenes")) {
        if (!scenes->isArray()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: scenes must be an array");
        }
        i32 sceneIndex = 0;
        if (!getIndex(root, "scene", sceneIndex, false, error, file)) {
            return false;
        }
        if (sceneIndex < 0 || static_cast<usize>(sceneIndex) >= scenes->array.size()) {
            return fail(error, AssetErrorCode::MissingReference, file, "gltf: scene index out of range");
        }
        const JsonValue &scene = scenes->array[static_cast<usize>(sceneIndex)];
        if (!scene.isObject()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: scene must be an object");
        }
        if (const JsonValue *nodes = scene.find("nodes")) {
            if (!nodes->isArray()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: scene nodes must be an array");
            }
            for (const JsonValue &node : nodes->array) {
                if (!node.isNumber() || node.number < 0.0 ||
                    node.number >= static_cast<f64>(out.nodes.size())) {
                    return fail(error, AssetErrorCode::MissingReference, file, "gltf: scene node out of range");
                }
                out.sceneRoots.push_back(static_cast<u32>(node.number));
            }
        }
    }
    if (out.sceneRoots.empty()) {
        for (usize i = 0; i < out.nodes.size(); ++i) {
            if (out.nodes[i].parent < 0) {
                out.sceneRoots.push_back(static_cast<u32>(i));
            }
        }
    }

    // Animations
    if (const JsonValue *animations = root.find("animations")) {
        if (!animations->isArray()) {
            return fail(error, AssetErrorCode::Validation, file, "gltf: animations must be an array");
        }
        for (usize animIndex = 0; animIndex < animations->array.size(); ++animIndex) {
            const JsonValue &animJson = animations->array[animIndex];
            if (!animJson.isObject()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: animation must be an object");
            }
            Animation animation;
            if (const JsonValue *name = animJson.find("name")) {
                if (name->isString()) copyName(animation.name, name->string);
            }
            const JsonValue *samplers = animJson.find("samplers");
            const JsonValue *channels = animJson.find("channels");
            if (samplers == nullptr || !samplers->isArray() || channels == nullptr ||
                !channels->isArray()) {
                return fail(error, AssetErrorCode::Validation, file, "gltf: animation needs samplers and channels");
            }
            for (const JsonValue &channelJson : channels->array) {
                if (!channelJson.isObject()) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: animation channel must be an object");
                }
                i32 samplerIndex = -1;
                if (!getIndex(channelJson, "sampler", samplerIndex, true, error, file)) {
                    return false;
                }
                if (samplerIndex < 0 || static_cast<usize>(samplerIndex) >= samplers->array.size()) {
                    return fail(error, AssetErrorCode::MissingReference, file, "gltf: animation sampler out of range");
                }
                const JsonValue *target = channelJson.find("target");
                if (target == nullptr || !target->isObject()) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: animation channel has no target");
                }
                i32 nodeIndex = -1;
                if (!getIndex(*target, "node", nodeIndex, true, error, file)) {
                    return false;
                }
                if (nodeIndex < 0 || static_cast<usize>(nodeIndex) >= out.nodes.size()) {
                    return fail(error, AssetErrorCode::MissingReference, file, "gltf: animation target node out of range");
                }
                const JsonValue *path = target->find("path");
                if (path == nullptr || !path->isString()) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: animation target path missing");
                }
                AnimationChannel channel;
                channel.node = static_cast<u32>(nodeIndex);
                if (path->string == "translation") {
                    channel.path = AnimationChannel::Path::Translation;
                    channel.components = 3;
                } else if (path->string == "rotation") {
                    channel.path = AnimationChannel::Path::Rotation;
                    channel.components = 4;
                } else if (path->string == "scale") {
                    channel.path = AnimationChannel::Path::Scale;
                    channel.components = 3;
                } else if (path->string == "weights") {
                    channel.path = AnimationChannel::Path::Weights;
                    channel.components = 1;
                } else {
                    return fail(error, AssetErrorCode::Unsupported, file, "gltf: unsupported animation target path");
                }
                const JsonValue &sampler = samplers->array[static_cast<usize>(samplerIndex)];
                if (!sampler.isObject()) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: animation sampler must be an object");
                }
                i32 inputIndex = -1;
                i32 outputIndex = -1;
                if (!getIndex(sampler, "input", inputIndex, true, error, file) ||
                    !getIndex(sampler, "output", outputIndex, true, error, file)) {
                    return false;
                }
                if (inputIndex < 0 || static_cast<usize>(inputIndex) >= accessors.size() ||
                    outputIndex < 0 || static_cast<usize>(outputIndex) >= accessors.size()) {
                    return fail(error, AssetErrorCode::MissingReference, file, "gltf: animation accessor out of range");
                }
                if (!readAccessorFloats(buffers, views, accessors, static_cast<u32>(inputIndex), 1,
                                        channel.times, error, file)) {
                    return false;
                }
                const Accessor &outputAccessor = accessors[static_cast<usize>(outputIndex)];
                if (channel.path != AnimationChannel::Path::Weights &&
                    outputAccessor.components != channel.components) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: animation output component mismatch");
                }
                if (channel.path == AnimationChannel::Path::Weights) {
                    channel.components = outputAccessor.components;
                }
                if (!readAccessorFloats(buffers, views, accessors, static_cast<u32>(outputIndex), 0,
                                        channel.values, error, file)) {
                    return false;
                }
                const JsonValue *interpolation = sampler.find("interpolation");
                if (interpolation != nullptr && interpolation->isString()) {
                    if (interpolation->string == "STEP") {
                        channel.interpolation = AnimationChannel::Interpolation::Step;
                    } else if (interpolation->string == "CUBICSPLINE") {
                        channel.interpolation = AnimationChannel::Interpolation::CubicSpline;
                    } else if (interpolation->string == "LINEAR") {
                        channel.interpolation = AnimationChannel::Interpolation::Linear;
                    } else {
                        return fail(error, AssetErrorCode::Unsupported, file, "gltf: unsupported interpolation");
                    }
                }
                const usize keyCount = channel.times.size();
                const usize factor = channel.interpolation == AnimationChannel::Interpolation::CubicSpline ? 3u : 1u;
                if (keyCount == 0 ||
                    channel.values.size() != keyCount * channel.components * factor) {
                    return fail(error, AssetErrorCode::Validation, file, "gltf: animation key count mismatch");
                }
                animation.channels.push_back(std::move(channel));
            }
            out.animations.push_back(std::move(animation));
        }
    }
    return true;
}

} // namespace

bool parseGltf(const u8 *data, usize size, const char *baseDir, ModelData &out,
               AssetError *error, const char *file) noexcept
{
    clearAssetError(error);
    out = ModelData{};
    if (data == nullptr || size < 4u) {
        return fail(error, AssetErrorCode::InvalidFormat, file, "gltf: file too short");
    }
    const std::string base = baseDir != nullptr ? baseDir : ".";
    const char *jsonText = nullptr;
    usize jsonLength = 0;
    std::vector<u8> glbJson;
    std::vector<u8> glbBin;
    bool hasGlbBin = false;

    if (std::memcmp(data, "glTF", 4) == 0) {
        if (size < 12u) {
            return fail(error, AssetErrorCode::CorruptData, file, "glb: header too short");
        }
        const u32 version = readU32LE(data + 4);
        const u32 length = readU32LE(data + 8);
        if (version != 2u) {
            return fail(error, AssetErrorCode::Unsupported, file, "glb: only version 2 is supported");
        }
        if (length > size || length < 12u) {
            return fail(error, AssetErrorCode::CorruptData, file, "glb: invalid length");
        }
        usize at = 12;
        bool haveJson = false;
        while (at + 8u <= length) {
            const u32 chunkLength = readU32LE(data + at);
            const u32 chunkType = readU32LE(data + at + 4u);
            const usize body = at + 8u;
            if (chunkLength > length - body) {
                return fail(error, AssetErrorCode::CorruptData, file, "glb: truncated chunk");
            }
            if (chunkType == 0x4E4F534Au) {
                glbJson.assign(data + body, data + body + chunkLength);
                haveJson = true;
            } else if (chunkType == 0x004E4942u) {
                glbBin.assign(data + body, data + body + chunkLength);
                hasGlbBin = true;
            }
            at = body + chunkLength;
        }
        if (!haveJson) {
            return fail(error, AssetErrorCode::CorruptData, file, "glb: missing JSON chunk");
        }
        while (!glbJson.empty() && glbJson.back() == 0) {
            glbJson.pop_back();
        }
        jsonText = reinterpret_cast<const char *>(glbJson.data());
        jsonLength = glbJson.size();
    } else {
        jsonText = reinterpret_cast<const char *>(data);
        jsonLength = size;
    }

    JsonValue root;
    if (!parseJson(jsonText, jsonLength, root, error, file)) {
        return false;
    }
    return parseGltfJson(root, hasGlbBin ? glbBin.data() : nullptr, glbBin.size(), base, out, error, file);
}

bool loadGltfFile(const char *path, ModelData &out, AssetError *error) noexcept
{
    clearAssetError(error);
    std::vector<u8> data;
    if (!readFile(path, data, error)) {
        return false;
    }
    const std::string base = directoryOf(path);
    return parseGltf(data.data(), data.size(), base.c_str(), out, error, path);
}

} // namespace apex::assets
