#pragma once

// Decoded images and cooked textures. All decoders produce RGBA8 pixels with
// the top-left corner first, whatever the source layout.

#include <vector>

#include "assets/asset_error.h"
#include "core/types.h"

namespace apex::assets {

struct Image {
    u32 width = 0;
    u32 height = 0;
    std::vector<u8> pixels; // RGBA8, width * height * 4

    [[nodiscard]] bool valid() const noexcept
    {
        return width > 0 && height > 0 &&
               pixels.size() == static_cast<usize>(width) * height * 4u;
    }
};

struct MipLevel {
    u32 width = 0;
    u32 height = 0;
    std::vector<u8> pixels;
};

struct TextureData {
    std::vector<MipLevel> mips; // mips[0] is the base level

    [[nodiscard]] bool valid() const noexcept { return !mips.empty() && mips[0].width > 0; }
    [[nodiscard]] u32 width() const noexcept { return mips.empty() ? 0 : mips[0].width; }
    [[nodiscard]] u32 height() const noexcept { return mips.empty() ? 0 : mips[0].height; }
};

[[nodiscard]] bool decodePng(const u8 *data, usize size, Image &out,
                             AssetError *error = nullptr, const char *file = nullptr) noexcept;
[[nodiscard]] bool decodeTga(const u8 *data, usize size, Image &out,
                             AssetError *error = nullptr, const char *file = nullptr) noexcept;
[[nodiscard]] bool decodeQoi(const u8 *data, usize size, Image &out,
                             AssetError *error = nullptr, const char *file = nullptr) noexcept;
[[nodiscard]] bool decodeImage(const u8 *data, usize size, Image &out,
                               AssetError *error = nullptr, const char *file = nullptr) noexcept;
[[nodiscard]] bool loadImageFile(const char *path, Image &out,
                                 AssetError *error = nullptr) noexcept;

// Box-filtered mip chain, down to 1x1. The base level is copied as-is.
void generateMipmaps(const Image &base, TextureData &out) noexcept;
void makePlaceholderTexture(TextureData &out) noexcept;

} // namespace apex::assets
