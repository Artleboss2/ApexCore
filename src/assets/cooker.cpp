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

} // namespace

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

} // namespace apex::assets
