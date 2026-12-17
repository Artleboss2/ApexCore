#include "assets/image.h"

#include <cstring>

namespace apex::assets {

namespace {

bool fail(AssetError *error, const char *file, const char *message) noexcept
{
    setAssetError(error, AssetErrorCode::CorruptData, file, message);
    return false;
}

u16 readU16LE(const u8 *p) noexcept
{
    return static_cast<u16>(p[0] | (static_cast<u16>(p[1]) << 8));
}

} // namespace

bool decodeTga(const u8 *data, usize size, Image &out, AssetError *error,
               const char *file) noexcept
{
    clearAssetError(error);
    out = Image{};
    if (data == nullptr || size < 18u) {
        return fail(error, file, "tga: file too short");
    }
    const u8 idLength = data[0];
    const u8 colorMapType = data[1];
    const u8 imageType = data[2];
    const u16 width = readU16LE(data + 12);
    const u16 height = readU16LE(data + 14);
    const u8 pixelDepth = data[16];
    const u8 descriptor = data[17];
    if (colorMapType != 0) {
        return fail(error, file, "tga: color-mapped images not supported");
    }
    if (imageType != 2 && imageType != 3 && imageType != 10 && imageType != 11) {
        return fail(error, file, "tga: unsupported image type");
    }
    if (width == 0 || height == 0 || width > 16384u || height > 16384u) {
        return fail(error, file, "tga: invalid dimensions");
    }
    if (static_cast<u64>(width) * height > 64ull * 1024ull * 1024ull) {
        return fail(error, file, "tga: image too large");
    }
    const bool grayscale = imageType == 3 || imageType == 11;
    const bool rle = imageType == 10 || imageType == 11;
    if (grayscale && pixelDepth != 8) {
        return fail(error, file, "tga: grayscale must be 8-bit");
    }
    if (!grayscale && pixelDepth != 24 && pixelDepth != 32) {
        return fail(error, file, "tga: truecolor must be 24 or 32-bit");
    }
    const u32 bytesPerPixel = pixelDepth / 8u;
    const usize pixelCount = static_cast<usize>(width) * height;
    const usize dataStart = 18u + idLength;
    if (dataStart > size) {
        return fail(error, file, "tga: truncated header");
    }

    std::vector<u8> raw(pixelCount * bytesPerPixel);
    usize at = dataStart;
    usize written = 0;
    if (!rle) {
        const usize needed = raw.size();
        if (size - at < needed) {
            return fail(error, file, "tga: truncated pixel data");
        }
        std::memcpy(raw.data(), data + at, needed);
    } else {
        while (written < raw.size()) {
            if (at >= size) {
                return fail(error, file, "tga: truncated RLE packet");
            }
            const u8 header = data[at++];
            const u32 count = static_cast<u32>(header & 0x7Fu) + 1u;
            if (written + static_cast<usize>(count) * bytesPerPixel > raw.size()) {
                return fail(error, file, "tga: RLE packet overflow");
            }
            if ((header & 0x80u) != 0u) {
                if (at + bytesPerPixel > size) {
                    return fail(error, file, "tga: truncated RLE pixel");
                }
                for (u32 i = 0; i < count; ++i) {
                    std::memcpy(raw.data() + written, data + at, bytesPerPixel);
                    written += bytesPerPixel;
                }
                at += bytesPerPixel;
            } else {
                const usize bytes = static_cast<usize>(count) * bytesPerPixel;
                if (at + bytes > size) {
                    return fail(error, file, "tga: truncated raw packet");
                }
                std::memcpy(raw.data() + written, data + at, bytes);
                written += bytes;
                at += bytes;
            }
        }
    }

    const bool topOrigin = (descriptor & 0x20u) != 0u;
    const bool rightOrigin = (descriptor & 0x10u) != 0u;
    out.width = width;
    out.height = height;
    out.pixels.resize(pixelCount * 4u);
    for (u32 y = 0; y < height; ++y) {
        const u32 srcY = topOrigin ? y : (height - 1u - y);
        for (u32 x = 0; x < width; ++x) {
            const u32 srcX = rightOrigin ? (width - 1u - x) : x;
            const u8 *p = raw.data() + (static_cast<usize>(srcY) * width + srcX) * bytesPerPixel;
            u8 *dst = out.pixels.data() + (static_cast<usize>(y) * width + x) * 4u;
            if (grayscale) {
                dst[0] = dst[1] = dst[2] = p[0];
                dst[3] = 255;
            } else {
                dst[0] = p[2];
                dst[1] = p[1];
                dst[2] = p[0];
                dst[3] = bytesPerPixel == 4 ? p[3] : 255;
            }
        }
    }
    return true;
}

} // namespace apex::assets
