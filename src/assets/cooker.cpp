#include "assets/cooker.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "assets/gltf.h"
#include "assets/image.h"
#include "assets/io.h"
#include "assets/model.h"
#include "assets/wav.h"

namespace apex::assets {

namespace {

std::string hex64(u64 value)
{
    char buffer[17]{};
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
    return buffer;
}

bool parseHex64(const std::string &text, u64 &out) noexcept
{
    if (text.empty() || text.size() > 16u) {
        return false;
    }
    u64 value = 0;
    for (char c : text) {
        value <<= 4;
        if (c >= '0' && c <= '9') {
            value |= static_cast<u64>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            value |= static_cast<u64>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            value |= static_cast<u64>(c - 'A' + 10);
        } else {
            return false;
        }
    }
    out = value;
    return true;
}

std::vector<std::string> splitTabs(const std::string &line)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (;;) {
        const std::size_t tab = line.find('\t', start);
        if (tab == std::string::npos) {
            parts.push_back(line.substr(start));
            return parts;
        }
        parts.push_back(line.substr(start, tab - start));
        start = tab + 1u;
    }
}

std::string productExtension(const std::string &extension)
{
    if (extension == ".png" || extension == ".tga" || extension == ".qoi") {
        return ".apxt";
    }
    if (extension == ".wav") {
        return ".apxa";
    }
    if (extension == ".gltf" || extension == ".glb") {
        return ".apxb";
    }
    return "";
}

std::string safeRelative(const std::string &path)
{
    std::string out = path;
    for (char &c : out) {
        if (c == '\\') {
            c = '/';
        }
    }
    while (!out.empty() && out[0] == '/') {
        out.erase(out.begin());
    }
    if (out.find("..") != std::string::npos) {
        const std::size_t slash = out.find_last_of('/');
        if (slash != std::string::npos) {
            out = out.substr(slash + 1u);
        }
    }
    return out;
}

MeshLod clusterPrimitive(const MeshPrimitive &src, u32 gridRes) noexcept
{
    MeshLod out;
    const u32 vertexCount = static_cast<u32>(src.vertices.size());
    const u32 indexCount = static_cast<u32>(src.indices.size());
    if (vertexCount == 0u || indexCount < 3u || gridRes == 0u) {
        return out;
    }
    Vec3 mn = src.vertices[0].position;
    Vec3 mx = mn;
    for (const MeshVertex &v : src.vertices) {
        mn.x = v.position.x < mn.x ? v.position.x : mn.x;
        mn.y = v.position.y < mn.y ? v.position.y : mn.y;
        mn.z = v.position.z < mn.z ? v.position.z : mn.z;
        mx.x = v.position.x > mx.x ? v.position.x : mx.x;
        mx.y = v.position.y > mx.y ? v.position.y : mx.y;
        mx.z = v.position.z > mx.z ? v.position.z : mx.z;
    }
    const f32 ex = mx.x - mn.x;
    const f32 ey = mx.y - mn.y;
    const f32 ez = mx.z - mn.z;
    f32 maxExtent = ex > ey ? ex : ey;
    maxExtent = ez > maxExtent ? ez : maxExtent;
    if (maxExtent <= 1e-6f) {
        return out;
    }
    const f32 cell = maxExtent / static_cast<f32>(gridRes);
    auto cellCoord = [&](f32 value, f32 origin) noexcept -> u64 {
        f32 q = (value - origin) / cell;
        if (q < 0.0f) {
            q = 0.0f;
        }
        const f32 limit = static_cast<f32>(gridRes - 1u);
        if (q > limit) {
            q = limit;
        }
        const u32 i = static_cast<u32>(q);
        return static_cast<u64>(i);
    };
    std::vector<u64> keys(vertexCount);
    for (u32 i = 0u; i < vertexCount; ++i) {
        const u64 cx = cellCoord(src.vertices[i].position.x, mn.x);
        const u64 cy = cellCoord(src.vertices[i].position.y, mn.y);
        const u64 cz = cellCoord(src.vertices[i].position.z, mn.z);
        keys[i] = (cx << 42) | (cy << 21) | cz;
    }
    std::vector<u32> order(vertexCount);
    for (u32 i = 0u; i < vertexCount; ++i) {
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) noexcept {
        return keys[a] != keys[b] ? keys[a] < keys[b] : a < b;
    });
    std::vector<u32> clusterOf(vertexCount, 0u);
    u32 i = 0u;
    u32 clusterIndex = 0u;
    while (i < vertexCount) {
        u32 j = i;
        const u64 key = keys[order[i]];
        while (j < vertexCount && keys[order[j]] == key) {
            ++j;
        }
        Vec3 posSum{0.0f, 0.0f, 0.0f};
        Vec3 normalSum{0.0f, 0.0f, 0.0f};
        Vec3 tangentSum{0.0f, 0.0f, 0.0f};
        Vec2 uvSum{0.0f, 0.0f};
        for (u32 k = i; k < j; ++k) {
            const MeshVertex &v = src.vertices[order[k]];
            posSum = posSum + v.position;
            normalSum = normalSum + v.normal;
            tangentSum = tangentSum + v.tangent;
            uvSum.x += v.uv.x;
            uvSum.y += v.uv.y;
            clusterOf[order[k]] = clusterIndex;
        }
        const f32 inv = 1.0f / static_cast<f32>(j - i);
        const MeshVertex &rep = src.vertices[order[i]];
        MeshVertex merged = rep;
        merged.position = posSum * inv;
        const f32 nLen = length(normalSum);
        merged.normal = nLen > 1e-6f ? normalSum * (1.0f / nLen) : rep.normal;
        const f32 tLen = length(tangentSum);
        merged.tangent = tLen > 1e-6f ? tangentSum * (1.0f / tLen) : rep.tangent;
        merged.uv = Vec2(uvSum.x * inv, uvSum.y * inv);
        out.vertices.push_back(merged);
        ++clusterIndex;
        i = j;
    }
    // Drop degenerate triangles, then compact the clusters that are still
    // referenced so the LOD has no unused vertices.
    std::vector<u32> remap(clusterIndex, 0xFFFFFFFFu);
    std::vector<MeshVertex> compact;
    compact.reserve(out.vertices.size());
    out.indices.reserve(src.indices.size());
    for (u32 t = 0u; t + 2u < indexCount; t += 3u) {
        const u32 c0 = clusterOf[src.indices[t]];
        const u32 c1 = clusterOf[src.indices[t + 1u]];
        const u32 c2 = clusterOf[src.indices[t + 2u]];
        if (c0 == c1 || c1 == c2 || c0 == c2) {
            continue;
        }
        const u32 cs[3] = {c0, c1, c2};
        for (u32 k = 0u; k < 3u; ++k) {
            if (remap[cs[k]] == 0xFFFFFFFFu) {
                remap[cs[k]] = static_cast<u32>(compact.size());
                compact.push_back(out.vertices[cs[k]]);
            }
            out.indices.push_back(remap[cs[k]]);
        }
    }
    out.vertices = std::move(compact);
    return out;
}

} // namespace

void generateModelLods(ModelData &model) noexcept
{
    for (Mesh &mesh : model.meshes) {
        for (MeshPrimitive &primitive : mesh.primitives) {
            primitive.lods.clear();
            const u32 baseTriangles = static_cast<u32>(primitive.indices.size() / 3u);
            if (baseTriangles < 64u) {
                continue;
            }
            const u32 grids[2] = {12u, 6u};
            u32 previousTriangles = baseTriangles;
            for (u32 grid : grids) {
                MeshLod lod = clusterPrimitive(primitive, grid);
                const u32 triangles = static_cast<u32>(lod.indices.size() / 3u);
                if (triangles < 8u || triangles * 4u > previousTriangles * 3u) {
                    continue;
                }
                primitive.lods.push_back(std::move(lod));
                previousTriangles = triangles;
            }
        }
    }
}

bool Cooker::init(const char *sourceDir, const CookOptions &options) noexcept
{
    options_ = options;
    sourceDir_ = sourceDir != nullptr && sourceDir[0] != '\0' ? sourceDir : ".";
    cacheDir_ = options_.cacheDir.empty() ? ".apex-cache" : options_.cacheDir;
    manifestPath_ = joinPath(cacheDir_.c_str(), "manifest.txt");
    entries_.clear();
    (void)makeDirectories(cacheDir_.c_str());
    loadManifest();
    return true;
}

void Cooker::setOptions(const CookOptions &options) noexcept
{
    options_ = options;
    if (!options_.cacheDir.empty() && options_.cacheDir != cacheDir_) {
        cacheDir_ = options_.cacheDir;
        manifestPath_ = joinPath(cacheDir_.c_str(), "manifest.txt");
        (void)makeDirectories(cacheDir_.c_str());
        entries_.clear();
        loadManifest();
    }
}

const Cooker::Entry *Cooker::findEntry(const std::string &relativeSource) const noexcept
{
    for (const Entry &entry : entries_) {
        if (entry.source == relativeSource) {
            return &entry;
        }
    }
    return nullptr;
}

void Cooker::storeEntry(Entry &&entry) noexcept
{
    for (Entry &existing : entries_) {
        if (existing.source == entry.source) {
            existing = std::move(entry);
            return;
        }
    }
    entries_.push_back(std::move(entry));
}

std::string Cooker::relativeSource(const char *path) const
{
    const std::string relative = safeRelative(relativePath(sourceDir_.c_str(), path));
    return relative.empty() ? safeRelative(path != nullptr ? path : "") : relative;
}

std::string Cooker::productPathFor(const std::string &relativeSource) const
{
    const std::string extension = lowerExtension(relativeSource.c_str());
    const std::string newExtension = productExtension(extension);
    const std::string rel = replaceExtension(relativeSource.c_str(), newExtension.c_str());
    return joinPath(cacheDir_.c_str(), rel.c_str());
}

bool Cooker::loadManifest() noexcept
{
    std::vector<u8> bytes;
    if (!readFile(manifestPath_.c_str(), bytes, nullptr) || bytes.empty()) {
        return true;
    }
    std::string text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    if (text.compare(0, 15, "apex-manifest 1") != 0 && text.compare(0, 14, "apex-manifest ") != 0) {
        return true;
    }
    Entry current;
    bool inEntry = false;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t newline = text.find('\n', start);
        std::string line = newline == std::string::npos ? text.substr(start)
                                                        : text.substr(start, newline - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        start = newline == std::string::npos ? text.size() + 1u : newline + 1u;
        if (line.empty()) {
            continue;
        }
        const std::vector<std::string> parts = splitTabs(line);
        if (parts[0] == "entry" && parts.size() == 6) {
            Entry entry;
            if (!parseHex64(parts[1], entry.sourceHash) ||
                !parseHex64(parts[2], entry.productHash)) {
                continue;
            }
            entry.version = static_cast<u32>(std::strtoull(parts[3].c_str(), nullptr, 10));
            entry.source = parts[4];
            entry.product = parts[5];
            current = std::move(entry);
            inEntry = true;
        } else if (parts[0] == "dep" && parts.size() == 3 && inEntry) {
            u64 hash = 0;
            if (parseHex64(parts[1], hash)) {
                current.depHashes.push_back(hash);
                current.deps.push_back(parts[2]);
            }
        } else if (parts[0] == "end" && inEntry) {
            entries_.push_back(std::move(current));
            current = Entry{};
            inEntry = false;
        }
    }
    if (inEntry) {
        entries_.push_back(std::move(current));
    }
    return true;
}

bool Cooker::saveManifest() noexcept
{
    (void)makeDirectories(cacheDir_.c_str());
    std::string text = "apex-manifest 1\n";
    for (const Entry &entry : entries_) {
        text += "entry\t";
        text += hex64(entry.sourceHash);
        text += '\t';
        text += hex64(entry.productHash);
        text += '\t';
        text += std::to_string(entry.version);
        text += '\t';
        text += entry.source;
        text += '\t';
        text += entry.product;
        text += '\n';
        const usize count = std::min(entry.deps.size(), entry.depHashes.size());
        for (usize i = 0; i < count; ++i) {
            text += "dep\t";
            text += hex64(entry.depHashes[i]);
            text += '\t';
            text += entry.deps[i];
            text += '\n';
        }
        text += "end\n";
    }
    AssetError error;
    if (!writeFile(manifestPath_.c_str(), reinterpret_cast<const u8 *>(text.data()), text.size(),
                   &error)) {
        return false;
    }
    return true;
}

bool Cooker::writePlaceholder(const std::string &relativeSource, const std::string &productPath,
                              CookFileResult &result) noexcept
{
    const std::string ext = productExtension(lowerExtension(relativeSource.c_str()));
    (void)makeDirectories(directoryOf(productPath.c_str()).c_str());
    AssetError error;
    bool saved = false;
    if (ext == ".apxt") {
        TextureData texture;
        makePlaceholderTexture(texture);
        saved = saveCookedTexture(texture, productPath.c_str(), &error);
    } else if (ext == ".apxa") {
        AudioData audio;
        makePlaceholderAudio(audio);
        saved = saveCookedAudio(audio, productPath.c_str(), &error);
    } else if (ext == ".apxb") {
        ModelData model;
        saved = saveCookedModel(model, productPath.c_str(), &error);
    }
    if (saved) {
        result.product = productPath;
        result.productHash = hashFile(productPath.c_str());
        result.placeholder = true;
    }
    return saved;
}

bool Cooker::cookFile(const char *sourcePath, CookFileResult &result) noexcept
{
    result = CookFileResult{};
    clearAssetError(&result.error);
    if (sourcePath == nullptr || sourcePath[0] == '\0') {
        setAssetError(&result.error, AssetErrorCode::InvalidArgument, "", "cook: no source path");
        return false;
    }
    result.source = sourcePath;
    const std::string relative = relativeSource(sourcePath);
    const std::string extension = lowerExtension(relative.c_str());
    const std::string newExtension = productExtension(extension);
    const std::string productPath = productPathFor(relative);
    result.product = productPath;
    if (newExtension.empty()) {
        setAssetError(&result.error, AssetErrorCode::Unsupported, sourcePath,
                      "cook: unsupported asset extension");
        return false;
    }

    std::vector<u8> sourceBytes;
    if (!readFile(sourcePath, sourceBytes, &result.error)) {
        if (!options_.strict) {
            (void)writePlaceholder(relative, productPath, result);
        }
        return false;
    }
    result.sourceHash = hashBytes(sourceBytes.data(), sourceBytes.size());

    if (!options_.force) {
        const Entry *entry = findEntry(relative);
        if (entry != nullptr && entry->version == kCookerVersion &&
            entry->sourceHash == result.sourceHash && fileExists(productPath.c_str()) &&
            hashFile(productPath.c_str()) == entry->productHash) {
            bool depsMatch = true;
            for (usize i = 0; i < entry->deps.size() && i < entry->depHashes.size(); ++i) {
                const std::string depPath = joinPath(sourceDir_.c_str(), entry->deps[i].c_str());
                if (hashFile(depPath.c_str()) != entry->depHashes[i]) {
                    depsMatch = false;
                    break;
                }
            }
            if (depsMatch) {
                result.ok = true;
                result.skipped = true;
                result.productHash = entry->productHash;
                return true;
            }
        }
    }

    (void)makeDirectories(directoryOf(productPath.c_str()).c_str());
    bool cooked = false;
    std::vector<std::string> dependencies;
    if (extension == ".png" || extension == ".tga" || extension == ".qoi") {
        Image image;
        if (!decodeImage(sourceBytes.data(), sourceBytes.size(), image, &result.error, sourcePath)) {
            if (!options_.strict) {
                (void)writePlaceholder(relative, productPath, result);
            }
            return false;
        }
        TextureData texture;
        generateMipmaps(image, texture);
        cooked = saveCookedTexture(texture, productPath.c_str(), &result.error);
    } else if (extension == ".wav") {
        AudioData audio;
        if (!decodeWav(sourceBytes.data(), sourceBytes.size(), audio, &result.error, sourcePath)) {
            if (!options_.strict) {
                (void)writePlaceholder(relative, productPath, result);
            }
            return false;
        }
        cooked = saveCookedAudio(audio, productPath.c_str(), &result.error);
    } else if (extension == ".gltf" || extension == ".glb") {
        ModelData model;
        const std::string baseDir = directoryOf(sourcePath);
        if (!parseGltf(sourceBytes.data(), sourceBytes.size(), baseDir.c_str(), model,
                       &result.error, sourcePath)) {
            if (!options_.strict) {
                (void)writePlaceholder(relative, productPath, result);
            }
            return false;
        }
        if (model.meshes.empty()) {
            setAssetError(&result.error, AssetErrorCode::Validation, sourcePath,
                          "model: no mesh to cook");
        } else {
            for (Mesh &mesh : model.meshes) {
                for (MeshPrimitive &primitive : mesh.primitives) {
                    if (primitive.vertices.empty()) {
                        setAssetError(&result.error, AssetErrorCode::Validation, sourcePath,
                                      "model: primitive has no vertex");
                        break;
                    }
                    if (primitive.indices.size() % 3u != 0u) {
                        setAssetError(&result.error, AssetErrorCode::Validation, sourcePath,
                                      "model: primitive index count is not a multiple of 3");
                        break;
                    }
                    computeNormalsAndTangents(primitive);
                }
                if (result.error.code != AssetErrorCode::None) {
                    break;
                }
            }
        }
        if (result.error.code == AssetErrorCode::None) {
            if (model.skins.empty()) {
                generateModelLods(model);
            }
            model.textures.clear();
            for (const Image &image : model.images) {
                TextureData texture;
                generateMipmaps(image, texture);
                model.textures.push_back(std::move(texture));
            }
            for (const std::string &dep : model.dependencies) {
                const std::string rel = safeRelative(relativePath(sourceDir_.c_str(), dep.c_str()));
                if (std::find(dependencies.begin(), dependencies.end(), rel) == dependencies.end()) {
                    dependencies.push_back(rel);
                }
            }
            cooked = saveCookedModel(model, productPath.c_str(), &result.error);
        }
        if (!cooked && result.error.code == AssetErrorCode::None) {
            setAssetError(&result.error, AssetErrorCode::CookFailed, sourcePath,
                          "model: could not write product");
        }
    } else {
        setAssetError(&result.error, AssetErrorCode::Unsupported, sourcePath,
                      "cook: unsupported asset extension");
    }

    if (!cooked) {
        if (!options_.strict && result.placeholder == false) {
            (void)writePlaceholder(relative, productPath, result);
        }
        return false;
    }

    result.ok = true;
    result.product = productPath;
    result.productHash = hashFile(productPath.c_str());
    Entry entry;
    entry.source = relative;
    entry.product = relativePath(cacheDir_.c_str(), productPath.c_str());
    entry.sourceHash = result.sourceHash;
    entry.productHash = result.productHash;
    entry.version = kCookerVersion;
    entry.deps = dependencies;
    entry.depHashes.reserve(dependencies.size());
    for (const std::string &dep : dependencies) {
        const std::string depPath = joinPath(sourceDir_.c_str(), dep.c_str());
        entry.depHashes.push_back(hashFile(depPath.c_str()));
    }
    storeEntry(std::move(entry));
    saveManifest();
    return true;
}

CookReport Cooker::cookDirectory(const char *sourceDir) noexcept
{
    if (sourceDir != nullptr && sourceDir[0] != '\0') {
        sourceDir_ = sourceDir;
    }
    CookReport report;
    std::vector<std::string> files;
    if (!listFilesRecursive(sourceDir_.c_str(), files)) {
        return report;
    }
    for (const std::string &path : files) {
        if (!isKnownSourceExtension(path.c_str())) {
            continue;
        }
        CookFileResult result;
        cookFile(path.c_str(), result);
        ++report.total;
        if (result.ok && result.skipped) {
            ++report.skipped;
        } else if (result.ok) {
            ++report.cooked;
        } else {
            ++report.failed;
            if (result.placeholder) {
                ++report.placeholders;
            }
        }
        report.files.push_back(std::move(result));
    }
    saveManifest();
    return report;
}

const char *assetKindName(AssetKind kind) noexcept
{
    switch (kind) {
    case AssetKind::Model:
        return "Model";
    case AssetKind::Texture:
        return "Texture";
    case AssetKind::Audio:
        return "Audio";
    default:
        return "?";
    }
}

const char *cookedStateName(CookedState state) noexcept
{
    switch (state) {
    case CookedState::NotCooked:
        return "a cuire";
    case CookedState::Cooked:
        return "cuit";
    case CookedState::Outdated:
        return "obsolete";
    default:
        return "?";
    }
}

bool Cooker::scanAssets(std::vector<ScannedAsset> &out) const noexcept
{
    out.clear();
    std::vector<std::string> files;
    if (!listFilesRecursive(sourceDir_.c_str(), files)) {
        return false;
    }
    for (const std::string &path : files) {
        if (!isKnownSourceExtension(path.c_str())) {
            continue;
        }
        ScannedAsset asset;
        asset.source = path;
        asset.relative = relativeSource(path.c_str());
        const std::string ext = lowerExtension(asset.relative.c_str());
        if (ext == ".png" || ext == ".tga" || ext == ".qoi") {
            asset.kind = AssetKind::Texture;
        } else if (ext == ".wav") {
            asset.kind = AssetKind::Audio;
        } else {
            asset.kind = AssetKind::Model;
        }
        asset.product = productPathFor(asset.relative);
        const Entry *entry = findEntry(asset.relative);
        if (entry != nullptr && fileExists(asset.product.c_str())) {
            bool current = entry->version == kCookerVersion &&
                           entry->sourceHash == hashFile(asset.source.c_str()) &&
                           hashFile(asset.product.c_str()) == entry->productHash;
            for (usize i = 0; current && i < entry->deps.size() && i < entry->depHashes.size();
                 ++i) {
                const std::string depPath = joinPath(sourceDir_.c_str(), entry->deps[i].c_str());
                if (hashFile(depPath.c_str()) != entry->depHashes[i]) {
                    current = false;
                }
            }
            asset.state = current ? CookedState::Cooked : CookedState::Outdated;
        } else if (entry != nullptr) {
            asset.state = CookedState::Outdated;
        } else {
            asset.state = CookedState::NotCooked;
        }
        out.push_back(std::move(asset));
    }
    std::sort(out.begin(), out.end(), [](const ScannedAsset &a, const ScannedAsset &b) {
        return a.relative < b.relative;
    });
    return true;
}

} // namespace apex::assets
