#include "assets/image.h"

#include <cstring>

namespace apex::assets {

namespace {

bool fail(AssetError *error, const char *file, const char *message) noexcept
{
    setAssetError(error, AssetErrorCode::CorruptData, file, message);
    return false;
}

u32 readU32BE(const u8 *p) noexcept
{
    return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
           (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
}

} // namespace

bool decodeQoi(const u8 *data, usize size, Image &out, AssetError *error,
               const char *file) noexcept
{
    clearAssetError(error);
    out = Image{};
    if (data == nullptr || size < 14u || std::memcmp(data, "qoif", 4) != 0) {
        return fail(error, file, "qoi: bad header");
    }
    const u32 width = readU32BE(data + 4);
    const u32 height = readU32BE(data + 8);
    const u8 channels = data[12];
    if (width == 0 || height == 0 || width > 16384u || height > 16384u) {
        return fail(error, file, "qoi: invalid dimensions");
    }
    if (channels != 3 && channels != 4) {
        return fail(error, file, "qoi: channels must be 3 or 4");
    }
    const usize pixelCount = static_cast<usize>(width) * height;
    if (pixelCount > 64u * 1024u * 1024u) {
        return fail(error, file, "qoi: image too large");
    }
    out.width = width;
    out.height = height;
    out.pixels.resize(pixelCount * 4u);

    u8 index[64][4]{};
    u8 r = 0;
    u8 g = 0;
    u8 b = 0;
    u8 a = 255;
    usize at = 14;
    usize written = 0;
    u32 run = 0;
    while (written < pixelCount) {
        if (run > 0) {
            --run;
        } else {
            if (at >= size) {
                return fail(error, file, "qoi: truncated pixel stream");
            }
            const u8 op = data[at++];
            if (op == 0xFE) {
                if (at + 3u > size) {
                    return fail(error, file, "qoi: truncated RGB op");
                }
                r = data[at++];
                g = data[at++];
                b = data[at++];
            } else if (op == 0xFF) {
                if (at + 4u > size) {
                    return fail(error, file, "qoi: truncated RGBA op");
                }
                r = data[at++];
                g = data[at++];
                b = data[at++];
                a = data[at++];
            } else if ((op & 0xC0u) == 0x00u) {
                const u8 *entry = index[op & 0x3Fu];
                r = entry[0];
                g = entry[1];
                b = entry[2];
                a = entry[3];
            } else if ((op & 0xC0u) == 0x40u) {
                r = static_cast<u8>(r + ((op >> 4) & 0x03u) - 2);
                g = static_cast<u8>(g + ((op >> 2) & 0x03u) - 2);
                b = static_cast<u8>(b + (op & 0x03u) - 2);
            } else if ((op & 0xC0u) == 0x80u) {
                if (at >= size) {
                    return fail(error, file, "qoi: truncated luma op");
                }
                const u8 next = data[at++];
                const u8 vg = static_cast<u8>((op & 0x3Fu) - 32);
                r = static_cast<u8>(r + vg - 8 + ((next >> 4) & 0x0Fu));
                g = static_cast<u8>(g + vg);
                b = static_cast<u8>(b + vg - 8 + (next & 0x0Fu));
            } else {
                run = op & 0x3Fu;
            }
            const u32 hash = (static_cast<u32>(r) * 3u + static_cast<u32>(g) * 5u +
                              static_cast<u32>(b) * 7u + static_cast<u32>(a) * 11u) % 64u;
            index[hash][0] = r;
            index[hash][1] = g;
            index[hash][2] = b;
            index[hash][3] = a;
        }
        u8 *dst = out.pixels.data() + written * 4u;
        dst[0] = r;
        dst[1] = g;
        dst[2] = b;
        dst[3] = a;
        ++written;
    }
    return true;
}

} // namespace apex::assets
