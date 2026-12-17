#pragma once

// Cooked binary products:
//   .apxt  texture with mip chain (magic APXT, version 1)
//   .apxa  audio clip, interleaved float (magic APXA, version 1)
//   .apxb  model with meshes, materials, textures, nodes, animations (APXB, v4;
//          v1-v3 files without skin/material LOD data still load)
// All integers and floats are little-endian.

#include "assets/image.h"
#include "assets/model.h"
#include "assets/wav.h"

namespace apex::assets {

inline constexpr u32 kCookedFormatVersion = 1;
inline constexpr u32 kCookedModelVersion = 4;

[[nodiscard]] bool saveCookedTexture(const TextureData &texture, const char *path,
                                     AssetError *error = nullptr) noexcept;
[[nodiscard]] bool loadCookedTexture(const char *path, TextureData &out,
                                     AssetError *error = nullptr) noexcept;
[[nodiscard]] bool saveCookedAudio(const AudioData &audio, const char *path,
                                   AssetError *error = nullptr) noexcept;
[[nodiscard]] bool loadCookedAudio(const char *path, AudioData &out,
                                   AssetError *error = nullptr) noexcept;
[[nodiscard]] bool saveCookedModel(const ModelData &model, const char *path,
                                   AssetError *error = nullptr) noexcept;
[[nodiscard]] bool loadCookedModel(const char *path, ModelData &out,
                                   AssetError *error = nullptr) noexcept;

} // namespace apex::assets
