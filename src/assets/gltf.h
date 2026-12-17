#pragma once

// glTF 2.0 importer: JSON (.gltf) and binary container (.glb), external and
// embedded buffers, meshes, materials, textures and animation clips.

#include "assets/model.h"

namespace apex::assets {

[[nodiscard]] bool parseGltf(const u8 *data, usize size, const char *baseDir, ModelData &out,
                             AssetError *error = nullptr, const char *file = nullptr) noexcept;
[[nodiscard]] bool loadGltfFile(const char *path, ModelData &out,
                                AssetError *error = nullptr) noexcept;

} // namespace apex::assets
