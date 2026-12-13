#pragma once

// Small LZ77 codec, written here instead of pulling zlib: the installer needs
// one job, shrink the payload, and a block compressor of a hundred lines does
// it with no dependency and no DLL.
//
// The format is the LZ4 block layout: a token byte (4 bits literal length, 4
// bits match length minus four), the literals, then a two-byte little-endian
// distance and the match. Both sides are one pass and allocation free: the
// caller owns the buffers.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace lz {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

inline u32 read32(const u8 *p) noexcept
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8u) |
           (static_cast<u32>(p[2]) << 16u) | (static_cast<u32>(p[3]) << 24u);
}

inline void write32(u8 *p, u32 v) noexcept
{
    p[0] = static_cast<u8>(v & 0xFFu);
    p[1] = static_cast<u8>((v >> 8u) & 0xFFu);
    p[2] = static_cast<u8>((v >> 16u) & 0xFFu);
    p[3] = static_cast<u8>((v >> 24u) & 0xFFu);
}

// Bounds of the format: a match is 4 to 64 KiB, a literal run 64 KiB.
inline constexpr u32 kMinMatch = 4;
inline constexpr u32 kMaxOffset = 65535;
inline constexpr u32 kMaxRun = 0xFFFF;

// Worst case: every byte grows by a token, so cap the output at n + n / 255 + 64.
inline std::size_t worstCase(std::size_t size) noexcept
{
    return size + size / 255u + 64u;
}

// Compresses src into dst. Returns the byte count, 0 when dst is too small.
inline std::size_t compress(const u8 *src, std::size_t size, u8 *dst, std::size_t capacity) noexcept
{
    if (size == 0) {
        return 0;
    }
    if (capacity < worstCase(size)) {
        return 0;
    }

    // 64K-entry hash of the last four bytes: one candidate per slot, so the
    // search stays constant time and the installer keeps a small binary.
    static u32 table[1u << 16u];
    std::memset(table, 0xFF, sizeof(table));

    std::size_t at = 0;
    std::size_t anchor = 0;
    std::size_t out = 0;

    while (at + kMinMatch < size) {
        const u32 sequence = read32(src + at);
        const u32 slot = (sequence * 2654435761u) >> 16u;
        const u32 candidate = table[slot];
        table[slot] = static_cast<u32>(at);

        const bool match = candidate != 0xFFFFFFFFu && at > candidate &&
                           at - candidate <= kMaxOffset &&
                           read32(src + candidate) == sequence;
        if (!match) {
            ++at;
            continue;
        }

        std::size_t length = kMinMatch;
        while (at + length < size && length < kMaxRun && src[candidate + length] == src[at + length]) {
            ++length;
        }

        // Token and literals.
        const std::size_t literals = at - anchor;
        const u8 literalBits = static_cast<u8>(literals < 15u ? literals : 15u);
        const u8 matchBits = static_cast<u8>((length - kMinMatch) < 15u ? (length - kMinMatch) : 15u);
        dst[out++] = static_cast<u8>((literalBits << 4u) | matchBits);
        if (literals >= 15u) {
            std::size_t extra = literals - 15u;
            while (extra >= 255u) {
                dst[out++] = 255u;
                extra -= 255u;
            }
            dst[out++] = static_cast<u8>(extra);
        }
        std::memcpy(dst + out, src + anchor, literals);
        out += literals;

        const u32 distance = static_cast<u32>(at - candidate);
        dst[out++] = static_cast<u8>(distance & 0xFFu);
        dst[out++] = static_cast<u8>((distance >> 8u) & 0xFFu);
        if (length - kMinMatch >= 15u) {
            std::size_t extra = length - kMinMatch - 15u;
            while (extra >= 255u) {
                dst[out++] = 255u;
                extra -= 255u;
            }
            dst[out++] = static_cast<u8>(extra);
        }

        at += length;
        anchor = at;
    }

    // Final literal run, no match after it.
    const std::size_t literals = size - anchor;
    dst[out++] = static_cast<u8>(literals < 15u ? literals << 4u : 0xF0u);
    if (literals >= 15u) {
        std::size_t extra = literals - 15u;
        while (extra >= 255u) {
            dst[out++] = 255u;
            extra -= 255u;
        }
        dst[out++] = static_cast<u8>(extra);
    }
    std::memcpy(dst + out, src + anchor, literals);
    out += literals;
    return out;
}

// Decompresses src into dst. Returns false on malformed input or overflow: the
// installer must never write past the buffer, even on a corrupted payload.
inline bool decompress(const u8 *src, std::size_t size, u8 *dst, std::size_t capacity) noexcept
{
    std::size_t in = 0;
    std::size_t out = 0;
    while (in < size) {
        const u8 token = src[in++];
        std::size_t literals = token >> 4u;
        if (literals == 15u) {
            u8 extra = 0;
            do {
                if (in >= size) {
                    return false;
                }
                extra = src[in++];
                literals += extra;
            } while (extra == 255u);
        }
        if (out + literals > capacity || in + literals > size) {
            return false;
        }
        std::memcpy(dst + out, src + in, literals);
        in += literals;
        out += literals;

        if (in >= size) {
            break; // final literal run
        }
        if (in + 2 > size) {
            return false;
        }
        const u32 distance = static_cast<u32>(src[in]) | (static_cast<u32>(src[in + 1]) << 8u);
        in += 2;
        if (distance == 0 || distance > out) {
            return false;
        }
        std::size_t length = static_cast<std::size_t>(token & 0xFu) + kMinMatch;
        if ((token & 0xFu) == 15u) {
            u8 extra = 0;
            do {
                if (in >= size) {
                    return false;
                }
                extra = src[in++];
                length += extra;
            } while (extra == 255u);
        }
        if (out + length > capacity) {
            return false;
        }
        const std::size_t from = out - distance;
        for (std::size_t i = 0; i < length; ++i) {
            dst[out + i] = dst[from + i];
        }
        out += length;
    }
    return true;
}

} // namespace lz
