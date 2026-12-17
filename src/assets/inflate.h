#pragma once

// Minimal zlib/DEFLATE decoder and checksums used by the PNG importer.
// No third-party dependency: stored, fixed Huffman and dynamic Huffman blocks.

#include <vector>

#include "assets/asset_error.h"
#include "core/types.h"

namespace apex::assets {

[[nodiscard]] u32 crc32(const u8 *data, usize size) noexcept;
[[nodiscard]] u32 adler32(const u8 *data, usize size) noexcept;

// Inflates a zlib stream. maxOut bounds the output size so a corrupt stream
// cannot allocate without limit. Returns false and fills error on bad input.
[[nodiscard]] bool zlibInflate(const u8 *src, usize srcSize, std::vector<u8> &out,
                               usize maxOut, AssetError *error = nullptr,
                               const char *file = nullptr) noexcept;

} // namespace apex::assets
