#pragma once

// Incremental asset cooker: decodes sources, validates them, generates
// mipmaps and tangents, writes cooked products into the cache directory and
// records source/product hashes and dependencies in a manifest.

#include <string>
#include <vector>

#include "assets/asset_error.h"
#include "assets/cooked.h"

namespace apex::assets {

struct CookOptions {
    bool strict = false;
    bool force = false;
    bool verbose = false;
    std::string cacheDir = ".apex-cache";
};

struct CookFileResult {
    bool ok = false;
    bool skipped = false;
    bool placeholder = false;
    u64 sourceHash = 0;
    u64 productHash = 0;
    std::string source;
    std::string product;
    AssetError error;
};

struct CookReport {
    u32 total = 0;
    u32 cooked = 0;
    u32 skipped = 0;
    u32 failed = 0;
    u32 placeholders = 0;
    std::vector<CookFileResult> files;
};

enum class AssetKind : u8 {
    Model = 0,
    Texture,
    Audio,
};

enum class CookedState : u8 {
    NotCooked = 0,
    Cooked,
    Outdated,
};

// One source asset discovered by Cooker::scanAssets(), with its cooked state.
struct ScannedAsset {
    std::string source;   // path usable by cookFile()
    std::string relative; // path relative to the source directory
    std::string product;  // expected cooked product path
    AssetKind kind = AssetKind::Model;
    CookedState state = CookedState::NotCooked;
};

// Generates the cooked mesh LOD chain (vertex clustering, two extra levels
// when the reduction is significant) for every primitive of the model.
void generateModelLods(ModelData &model) noexcept;

[[nodiscard]] const char *assetKindName(AssetKind kind) noexcept;
[[nodiscard]] const char *cookedStateName(CookedState state) noexcept;

class Cooker {
public:
    Cooker() = default;

    bool init(const char *sourceDir, const CookOptions &options = CookOptions{}) noexcept;
    void setOptions(const CookOptions &options) noexcept;
    [[nodiscard]] const std::string &sourceDir() const noexcept { return sourceDir_; }
    [[nodiscard]] const std::string &cacheDir() const noexcept { return cacheDir_; }
    [[nodiscard]] const std::string &manifestPath() const noexcept { return manifestPath_; }
    [[nodiscard]] u32 manifestEntries() const noexcept { return static_cast<u32>(entries_.size()); }

    bool cookFile(const char *sourcePath, CookFileResult &result) noexcept;
    CookReport cookDirectory(const char *sourceDir = nullptr) noexcept;
    bool saveManifest() noexcept;

    // Lists known source assets under the source directory (sorted) and compares
    // each one with the manifest and product file to report its cooked state.
    bool scanAssets(std::vector<ScannedAsset> &out) const noexcept;

    static constexpr u32 kCookerVersion = 3;
    static constexpr u32 kManifestVersion = 1;

private:
    struct Entry {
        std::string source;
        std::string product;
        u64 sourceHash = 0;
        u64 productHash = 0;
        u32 version = 0;
        std::vector<std::string> deps;
        std::vector<u64> depHashes;
    };

    bool loadManifest() noexcept;
    [[nodiscard]] std::string relativeSource(const char *path) const;
    [[nodiscard]] std::string productPathFor(const std::string &relativeSource) const;
    [[nodiscard]] const Entry *findEntry(const std::string &relativeSource) const noexcept;
    void storeEntry(Entry &&entry) noexcept;
    bool writePlaceholder(const std::string &relativeSource, const std::string &productPath,
                          CookFileResult &result) noexcept;

    std::string sourceDir_ = ".";
    std::string cacheDir_ = ".apex-cache";
    std::string manifestPath_ = ".apex-cache/manifest.txt";
    CookOptions options_;
    std::vector<Entry> entries_;
};

} // namespace apex::assets
