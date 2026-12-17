#pragma once

#include <string>
#include <vector>

#include "assets/asset_error.h"
#include "core/types.h"

namespace apex::assets {

[[nodiscard]] bool readFile(const char *path, std::vector<u8> &out,
                            AssetError *error = nullptr) noexcept;
[[nodiscard]] bool writeFile(const char *path, const u8 *data, usize size,
                             AssetError *error = nullptr) noexcept;
[[nodiscard]] bool fileExists(const char *path) noexcept;
[[nodiscard]] bool directoryExists(const char *path) noexcept;

[[nodiscard]] u64 hashBytes(const u8 *data, usize size) noexcept;
[[nodiscard]] u64 hashFile(const char *path) noexcept;

[[nodiscard]] std::string directoryOf(const char *path);
[[nodiscard]] std::string joinPath(const char *dir, const char *relative);
[[nodiscard]] std::string replaceExtension(const char *path, const char *newExtension);
[[nodiscard]] std::string relativePath(const char *base, const char *path);
[[nodiscard]] std::string lowerExtension(const char *path);

[[nodiscard]] bool makeDirectories(const char *path) noexcept;
[[nodiscard]] bool listFilesRecursive(const char *dir, std::vector<std::string> &out) noexcept;
[[nodiscard]] bool isKnownSourceExtension(const char *path) noexcept;

} // namespace apex::assets
