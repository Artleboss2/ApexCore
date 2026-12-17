#include "assets/image.h"

#include <algorithm>
#include <cstring>

#include "assets/inflate.h"

namespace apex::assets {

namespace {

u32 readU32BE(const u8 *p) noexcept
{
    return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
           (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
}

bool fail(AssetError *error, const char *file, const char *message) noexcept
{
    setAssetError(error, AssetErrorCode::CorruptData, file, message);
    return false;
}

u8 paeth(u8 a, u8 b, u8 c) noexcept
{
    const int p = static_cast<int>(a) + static_cast<int>(b) - static_cast<int>(c);
    const int pa = p > a ? p - a : a - p;
    const int pb = p > b ? p - b : b - p;
    const int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) {
        return a;
    }
    return pb <= pc ? b : c;
}

} // namespace

bool decodePng(const u8 *data, usize size, Image &out, AssetError *error,
               const char *file) noexcept
{
    clearAssetError(error);
    out = Image{};
    static constexpr u8 kSignature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (data == nullptr || size < 8u || std::memcmp(data, kSignature, 8) != 0) {
        return fail(error, file, "png: bad signature");
    }

    u32 width = 0;
    u32 height = 0;
    u8 bitDepth = 0;
    u8 colorType = 0;
    bool haveHeader = false;
    bool haveEnd = false;
    std::vector<u8> palette;
    std::vector<u8> paletteAlpha;
    std::vector<u8> compressed;

    usize at = 8;
    while (at + 12u <= size) {
        const u32 length = readU32BE(data + at);
        const u8 *type = data + at + 4u;
        if (length > size - at - 12u) {
            return fail(error, file, "png: truncated chunk");
        }
        const u8 *chunk = data + at + 8u;
        const u32 storedCrc = readU32BE(chunk + length);
        const u32 actualCrc = crc32(type, static_cast<usize>(length) + 4u);
        if (storedCrc != actualCrc) {
            return fail(error, file, "png: chunk CRC mismatch");
        }
        if (std::memcmp(type, "IHDR", 4) == 0) {
            if (haveHeader || length != 13u) {
                return fail(error, file, "png: bad IHDR");
            }
            width = readU32BE(chunk);
            height = readU32BE(chunk + 4);
            bitDepth = chunk[8];
            colorType = chunk[9];
            const u8 compression = chunk[10];
            const u8 filter = chunk[11];
            const u8 interlace = chunk[12];
            if (width == 0 || height == 0 || width > 16384u || height > 16384u) {
                return fail(error, file, "png: invalid dimensions");
            }
            if (compression != 0 || filter != 0 || interlace != 0) {
                return fail(error, file, "png: unsupported compression, filter or interlace");
            }
            if (bitDepth != 8 && bitDepth != 16) {
                return fail(error, file, "png: unsupported bit depth");
            }
            if (colorType != 0 && colorType != 2 && colorType != 3 &&
                colorType != 4 && colorType != 6) {
                return fail(error, file, "png: unsupported color type");
            }
            if (colorType == 3 && bitDepth != 8) {
                return fail(error, file, "png: palette requires 8-bit depth");
            }
            haveHeader = true;
        } else if (std::memcmp(type, "PLTE", 4) == 0) {
            if (length == 0 || length % 3u != 0 || length > 768u) {
                return fail(error, file, "png: bad palette");
            }
            palette.assign(chunk, chunk + length);
        } else if (std::memcmp(type, "tRNS", 4) == 0) {
            if (colorType == 3) {
                paletteAlpha.assign(chunk, chunk + length);
            }
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            if (!haveHeader) {
                return fail(error, file, "png: IDAT before IHDR");
            }
            compressed.insert(compressed.end(), chunk, chunk + length);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            haveEnd = true;
            break;
        }
        at += 12u + length;
    }
    if (!haveHeader) {
        return fail(error, file, "png: missing IHDR");
    }
    if (!haveEnd) {
        return fail(error, file, "png: missing IEND");
    }
    if (compressed.empty()) {
        return fail(error, file, "png: missing IDAT");
    }
    if (colorType == 3 && palette.empty()) {
        return fail(error, file, "png: missing palette");
    }

    u32 channels = 1;
    switch (colorType) {
    case 0: channels = 1; break;
    case 2: channels = 3; break;
    case 3: channels = 1; break;
    case 4: channels = 2; break;
    case 6: channels = 4; break;
    default: break;
    }
    const u32 bytesPerSample = bitDepth / 8u;
    const u32 bytesPerPixel = channels * bytesPerSample;
    const u64 rowBytes64 = static_cast<u64>(width) * bytesPerPixel;
    const u64 rawBytes64 = static_cast<u64>(height) * (1u + rowBytes64);
    if (rowBytes64 > 0xFFFFFFFFull || rawBytes64 > 256ull * 1024ull * 1024ull) {
        return fail(error, file, "png: image too large");
    }
    const usize rowBytes = static_cast<usize>(rowBytes64);
    const usize rawBytes = static_cast<usize>(rawBytes64);

    std::vector<u8> raw;
    if (!zlibInflate(compressed.data(), compressed.size(), raw, rawBytes, error, file)) {
        return false;
    }
    if (raw.size() != rawBytes) {
        return fail(error, file, "png: inflated size mismatch");
    }

    std::vector<u8> unfiltered(static_cast<usize>(height) * rowBytes);
    for (u32 y = 0; y < height; ++y) {
        const u8 filter = raw[static_cast<usize>(y) * (1u + rowBytes)];
        const u8 *src = raw.data() + static_cast<usize>(y) * (1u + rowBytes) + 1u;
        u8 *dst = unfiltered.data() + static_cast<usize>(y) * rowBytes;
        const u8 *prev = y > 0 ? unfiltered.data() + static_cast<usize>(y - 1u) * rowBytes
                               : nullptr;
        for (usize x = 0; x < rowBytes; ++x) {
            const u8 left = x >= bytesPerPixel ? dst[x - bytesPerPixel] : 0;
            const u8 up = prev != nullptr ? prev[x] : 0;
            const u8 upLeft = (prev != nullptr && x >= bytesPerPixel)
                                  ? prev[x - bytesPerPixel]
                                  : 0;
            u8 value = src[x];
            switch (filter) {
            case 0: break;
            case 1: value = static_cast<u8>(value + left); break;
            case 2: value = static_cast<u8>(value + up); break;
            case 3: value = static_cast<u8>(value + ((static_cast<u32>(left) + up) >> 1)); break;
            case 4: value = static_cast<u8>(value + paeth(left, up, upLeft)); break;
            default:
                return fail(error, file, "png: bad filter type");
            }
            dst[x] = value;
        }
    }

    out.width = width;
    out.height = height;
    out.pixels.resize(static_cast<usize>(width) * height * 4u);
    for (u32 y = 0; y < height; ++y) {
        const u8 *row = unfiltered.data() + static_cast<usize>(y) * rowBytes;
        for (u32 x = 0; x < width; ++x) {
            u8 r = 0;
            u8 g = 0;
            u8 b = 0;
            u8 a = 255;
            const u8 *p = row + static_cast<usize>(x) * bytesPerPixel;
            if (colorType == 0) {
                r = g = b = p[0];
                a = 255;
            } else if (colorType == 2) {
                r = p[0];
                g = p[bytesPerSample];
                b = p[bytesPerSample * 2u];
                a = 255;
            } else if (colorType == 3) {
                const u32 index = p[0];
                if (index * 3u + 2u >= palette.size()) {
                    return fail(error, file, "png: palette index out of range");
                }
                r = palette[index * 3u];
                g = palette[index * 3u + 1u];
                b = palette[index * 3u + 2u];
                a = index < paletteAlpha.size() ? paletteAlpha[index] : 255;
            } else if (colorType == 4) {
                r = g = b = p[0];
                a = p[bytesPerSample];
            } else {
                r = p[0];
                g = p[bytesPerSample];
                b = p[bytesPerSample * 2u];
                a = p[bytesPerSample * 3u];
            }
            u8 *dst = out.pixels.data() + (static_cast<usize>(y) * width + x) * 4u;
            dst[0] = r;
            dst[1] = g;
            dst[2] = b;
            dst[3] = a;
        }
    }
    return true;
}

} // namespace apex::assets
