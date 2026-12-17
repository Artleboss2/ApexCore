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

    static constexpr u32 kCookerVersion = 1;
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
