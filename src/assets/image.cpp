#include "assets/image.h"

#include <algorithm>
#include <cstring>

#include "assets/io.h"

namespace apex::assets {

bool decodeImage(const u8 *data, usize size, Image &out, AssetError *error,
                 const char *file) noexcept
{
    clearAssetError(error);
    if (data == nullptr || size < 4u) {
        setAssetError(error, AssetErrorCode::InvalidFormat, file, "image: file too short");
        return false;
    }
    if (size >= 8u && data[0] == 0x89u && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
        return decodePng(data, size, out, error, file);
    }
    if (size >= 4u && std::memcmp(data, "qoif", 4) == 0) {
        return decodeQoi(data, size, out, error, file);
    }
    // TGA has no magic: accept it when the header looks like a supported type.
    if (size >= 18u) {
        const u8 imageType = data[2];
        if (data[1] == 0 && (imageType == 2 || imageType == 3 || imageType == 10 ||
                             imageType == 11)) {
            return decodeTga(data, size, out, error, file);
        }
    }
    setAssetError(error, AssetErrorCode::InvalidFormat, file, "image: unknown format");
    return false;
}

bool loadImageFile(const char *path, Image &out, AssetError *error) noexcept
{
    clearAssetError(error);
    std::vector<u8> data;
    if (!readFile(path, data, error)) {
        return false;
    }
    return decodeImage(data.data(), data.size(), out, error, path);
}

void generateMipmaps(const Image &base, TextureData &out) noexcept
{
    out.mips.clear();
    if (!base.valid()) {
        return;
    }
    MipLevel level;
    level.width = base.width;
    level.height = base.height;
    level.pixels = base.pixels;
    out.mips.push_back(level);

    while (level.width > 1u || level.height > 1u) {
        const u32 nextWidth = std::max(1u, level.width / 2u);
        const u32 nextHeight = std::max(1u, level.height / 2u);
        MipLevel next;
        next.width = nextWidth;
        next.height = nextHeight;
        next.pixels.resize(static_cast<usize>(nextWidth) * nextHeight * 4u);
        for (u32 y = 0; y < nextHeight; ++y) {
            for (u32 x = 0; x < nextWidth; ++x) {
                u32 accum[4] = {0, 0, 0, 0};
                u32 samples = 0;
                for (u32 sy = 0; sy < 2u; ++sy) {
                    for (u32 sx = 0; sx < 2u; ++sx) {
                        const u32 px = std::min(level.width - 1u, x * 2u + sx);
                        const u32 py = std::min(level.height - 1u, y * 2u + sy);
                        const u8 *src = level.pixels.data() +
                                        (static_cast<usize>(py) * level.width + px) * 4u;
                        for (u32 c = 0; c < 4u; ++c) {
                            accum[c] += src[c];
                        }
                        ++samples;
                    }
                }
                u8 *dst = next.pixels.data() + (static_cast<usize>(y) * nextWidth + x) * 4u;
                for (u32 c = 0; c < 4u; ++c) {
                    dst[c] = static_cast<u8>((accum[c] + samples / 2u) / samples);
                }
            }
        }
        out.mips.push_back(next);
        level = next;
    }
}

void makePlaceholderTexture(TextureData &out) noexcept
{
    out.mips.clear();
    MipLevel level;
    level.width = 1;
    level.height = 1;
    level.pixels = {255, 0, 255, 255};
    out.mips.push_back(level);
}

} // namespace apex::assets
