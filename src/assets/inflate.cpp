#include "assets/inflate.h"

#include <algorithm>
#include <cstring>

namespace apex::assets {

namespace {

struct BitReader {
    const u8 *data = nullptr;
    usize size = 0;
    usize pos = 0;
    u32 bitBuf = 0;
    u32 bitCount = 0;

    bool readBits(u32 count, u32 &out) noexcept
    {
        while (bitCount < count) {
            if (pos >= size) {
                return false;
            }
            bitBuf |= static_cast<u32>(data[pos++]) << bitCount;
            bitCount += 8u;
        }
        out = count == 0 ? 0u : (bitBuf & ((1u << count) - 1u));
        bitBuf >>= count;
        bitCount -= count;
        return true;
    }

    void alignByte() noexcept
    {
        bitBuf = 0;
        bitCount = 0;
    }
};

struct Huffman {
    u16 count[16]{};
    u16 symbol[288]{};

    bool build(const u8 *lengths, u32 countSymbols) noexcept
    {
        for (u32 i = 0; i < 16; ++i) {
            count[i] = 0;
        }
        if (countSymbols > 288) {
            return false;
        }
        for (u32 i = 0; i < countSymbols; ++i) {
            if (lengths[i] > 15) {
                return false;
            }
            ++count[lengths[i]];
        }
        u16 offsets[16]{};
        for (u32 len = 1; len < 15; ++len) {
            offsets[len + 1] = static_cast<u16>(offsets[len] + count[len]);
        }
        for (u32 i = 0; i < countSymbols; ++i) {
            if (lengths[i] != 0) {
                symbol[offsets[lengths[i]]++] = static_cast<u16>(i);
            }
        }
        return true;
    }

    bool decode(BitReader &reader, u32 &out) const noexcept
    {
        i32 code = 0;
        i32 first = 0;
        i32 index = 0;
        for (u32 len = 1; len <= 15; ++len) {
            u32 bit = 0;
            if (!reader.readBits(1, bit)) {
                return false;
            }
            code |= static_cast<i32>(bit);
            const i32 countLen = count[len];
            if (code - countLen < first) {
                const i32 at = index + (code - first);
                if (at < 0 || at >= 288) {
                    return false;
                }
                out = symbol[at];
                return true;
            }
            index += countLen;
            first += countLen;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

bool fail(AssetError *error, const char *file, const char *message) noexcept
{
    setAssetError(error, AssetErrorCode::CorruptData, file, message);
    return false;
}

bool inflateBlock(BitReader &reader, std::vector<u8> &out, usize maxOut,
                  const Huffman &litTree, const Huffman &distTree,
                  AssetError *error, const char *file) noexcept
{
    static constexpr u16 kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr u8 kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr u16 kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
        12289, 16385, 24577};
    static constexpr u8 kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

    for (;;) {
        u32 symbol = 0;
        if (!litTree.decode(reader, symbol)) {
            return fail(error, file, "deflate: bad literal code");
        }
        if (symbol < 256) {
            if (out.size() >= maxOut) {
                return fail(error, file, "deflate: output too large");
            }
            out.push_back(static_cast<u8>(symbol));
            continue;
        }
        if (symbol == 256) {
            return true;
        }
        if (symbol > 285) {
            return fail(error, file, "deflate: bad length symbol");
        }
        const u32 lenIndex = symbol - 257u;
        u32 length = kLenBase[lenIndex];
        if (kLenExtra[lenIndex] != 0) {
            u32 extra = 0;
            if (!reader.readBits(kLenExtra[lenIndex], extra)) {
                return fail(error, file, "deflate: truncated length");
            }
            length += extra;
        }
        u32 distSymbol = 0;
        if (!distTree.decode(reader, distSymbol) || distSymbol >= 30) {
            return fail(error, file, "deflate: bad distance code");
        }
        u32 distance = kDistBase[distSymbol];
        if (kDistExtra[distSymbol] != 0) {
            u32 extra = 0;
            if (!reader.readBits(kDistExtra[distSymbol], extra)) {
                return fail(error, file, "deflate: truncated distance");
            }
            distance += extra;
        }
        if (distance == 0 || distance > out.size()) {
            return fail(error, file, "deflate: distance beyond output");
        }
        if (length > maxOut - out.size()) {
            return fail(error, file, "deflate: output too large");
        }
        for (u32 i = 0; i < length; ++i) {
            out.push_back(out[out.size() - distance]);
        }
    }
}

} // namespace

u32 crc32(const u8 *data, usize size) noexcept
{
    u32 crc = 0xFFFFFFFFu;
    if (data != nullptr) {
        for (usize i = 0; i < size; ++i) {
            crc ^= static_cast<u32>(data[i]);
            for (u32 bit = 0; bit < 8; ++bit) {
                const u32 mask = 0u - (crc & 1u);
                crc = (crc >> 1) ^ (0xEDB88320u & mask);
            }
        }
    }
    return ~crc;
}

u32 adler32(const u8 *data, usize size) noexcept
{
    u32 a = 1;
    u32 b = 0;
    if (data != nullptr) {
        for (usize i = 0; i < size; ++i) {
            a = (a + data[i]) % 65521u;
            b = (b + a) % 65521u;
        }
    }
    return (b << 16) | a;
}

bool zlibInflate(const u8 *src, usize srcSize, std::vector<u8> &out, usize maxOut,
                 AssetError *error, const char *file) noexcept
{
    clearAssetError(error);
    out.clear();
    if (src == nullptr || srcSize < 6) {
        return fail(error, file, "zlib: stream too short");
    }
    const u8 cmf = src[0];
    const u8 flg = src[1];
    if ((static_cast<u32>(cmf) * 256u + flg) % 31u != 0u) {
        return fail(error, file, "zlib: invalid header check");
    }
    if ((cmf & 0x0Fu) != 8u || (cmf >> 4) > 7u) {
        return fail(error, file, "zlib: unsupported compression method");
    }
    if ((flg & 0x20u) != 0u) {
        return fail(error, file, "zlib: preset dictionary not supported");
    }

    const usize dataEnd = srcSize - 4u;
    BitReader reader;
    reader.data = src + 2;
    reader.size = dataEnd - 2u;

    if (maxOut > 0) {
        out.reserve(std::min<usize>(maxOut, 1u << 20));
    }

    bool finalBlock = false;
    while (!finalBlock) {
        u32 finalBit = 0;
        u32 type = 0;
        if (!reader.readBits(1, finalBit) || !reader.readBits(2, type)) {
            return fail(error, file, "deflate: truncated block header");
        }
        finalBlock = finalBit != 0;
        if (type == 0) {
            reader.alignByte();
            if (reader.pos + 4u > reader.size) {
                return fail(error, file, "deflate: truncated stored block");
            }
            const u32 len = static_cast<u32>(reader.data[reader.pos]) |
                            (static_cast<u32>(reader.data[reader.pos + 1]) << 8);
            const u32 nlen = static_cast<u32>(reader.data[reader.pos + 2]) |
                             (static_cast<u32>(reader.data[reader.pos + 3]) << 8);
            reader.pos += 4u;
            if ((len ^ 0xFFFFu) != nlen) {
                return fail(error, file, "deflate: stored length mismatch");
            }
            if (reader.pos + len > reader.size) {
                return fail(error, file, "deflate: truncated stored data");
            }
            if (len > maxOut - out.size()) {
                return fail(error, file, "deflate: output too large");
            }
            out.insert(out.end(), reader.data + reader.pos, reader.data + reader.pos + len);
            reader.pos += len;
        } else if (type == 1 || type == 2) {
            Huffman litTree;
            Huffman distTree;
            if (type == 1) {
                u8 litLengths[288];
                u8 distLengths[32];
                for (u32 i = 0; i <= 143; ++i) litLengths[i] = 8;
                for (u32 i = 144; i <= 255; ++i) litLengths[i] = 9;
                for (u32 i = 256; i <= 279; ++i) litLengths[i] = 7;
                for (u32 i = 280; i <= 287; ++i) litLengths[i] = 8;
                for (u32 i = 0; i < 32; ++i) distLengths[i] = 5;
                if (!litTree.build(litLengths, 288) || !distTree.build(distLengths, 32)) {
                    return fail(error, file, "deflate: bad fixed tree");
                }
            } else {
                u32 hlit = 0;
                u32 hdist = 0;
                u32 hclen = 0;
                if (!reader.readBits(5, hlit) || !reader.readBits(5, hdist) ||
                    !reader.readBits(4, hclen)) {
                    return fail(error, file, "deflate: truncated dynamic header");
                }
                hlit += 257u;
                hdist += 1u;
                hclen += 4u;
                if (hlit > 286u || hdist > 32u) {
                    return fail(error, file, "deflate: bad dynamic counts");
                }
                static constexpr u8 kOrder[19] = {
                    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                u8 codeLengths[19]{};
                for (u32 i = 0; i < hclen; ++i) {
                    u32 value = 0;
                    if (!reader.readBits(3, value)) {
                        return fail(error, file, "deflate: truncated code lengths");
                    }
                    codeLengths[kOrder[i]] = static_cast<u8>(value);
                }
                Huffman codeTree;
                if (!codeTree.build(codeLengths, 19)) {
                    return fail(error, file, "deflate: bad code length tree");
                }
                u8 lengths[320]{};
                const u32 total = hlit + hdist;
                u32 at = 0;
                while (at < total) {
                    u32 symbol = 0;
                    if (!codeTree.decode(reader, symbol)) {
                        return fail(error, file, "deflate: bad code length symbol");
                    }
                    if (symbol < 16) {
                        lengths[at++] = static_cast<u8>(symbol);
                    } else if (symbol == 16) {
                        if (at == 0) {
                            return fail(error, file, "deflate: repeat without previous length");
                        }
                        u32 repeat = 0;
                        if (!reader.readBits(2, repeat)) {
                            return fail(error, file, "deflate: truncated repeat");
                        }
                        repeat += 3u;
                        if (at + repeat > total) {
                            return fail(error, file, "deflate: repeat overflow");
                        }
                        const u8 previous = lengths[at - 1];
                        for (u32 i = 0; i < repeat; ++i) lengths[at++] = previous;
                    } else if (symbol == 17) {
                        u32 repeat = 0;
                        if (!reader.readBits(3, repeat)) {
                            return fail(error, file, "deflate: truncated zero repeat");
                        }
                        repeat += 3u;
                        if (at + repeat > total) {
                            return fail(error, file, "deflate: zero repeat overflow");
                        }
                        for (u32 i = 0; i < repeat; ++i) lengths[at++] = 0;
                    } else if (symbol == 18) {
                        u32 repeat = 0;
                        if (!reader.readBits(7, repeat)) {
                            return fail(error, file, "deflate: truncated long zero repeat");
                        }
                        repeat += 11u;
                        if (at + repeat > total) {
                            return fail(error, file, "deflate: long zero repeat overflow");
                        }
                        for (u32 i = 0; i < repeat; ++i) lengths[at++] = 0;
                    } else {
                        return fail(error, file, "deflate: bad code length symbol");
                    }
                }
                if (!litTree.build(lengths, hlit) || !distTree.build(lengths + hlit, hdist)) {
                    return fail(error, file, "deflate: bad dynamic tree");
                }
            }
            if (!inflateBlock(reader, out, maxOut, litTree, distTree, error, file)) {
                return false;
            }
        } else {
            return fail(error, file, "deflate: reserved block type");
        }
    }

    if (reader.pos != reader.size) {
        return fail(error, file, "zlib: trailing data");
    }
    const u32 expected = (static_cast<u32>(src[dataEnd]) << 24) |
                         (static_cast<u32>(src[dataEnd + 1]) << 16) |
                         (static_cast<u32>(src[dataEnd + 2]) << 8) |
                         static_cast<u32>(src[dataEnd + 3]);
    if (adler32(out.data(), out.size()) != expected) {
        return fail(error, file, "zlib: adler32 mismatch");
    }
    return true;
}

} // namespace apex::assets
