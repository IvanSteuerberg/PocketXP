// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pxp_pack {

// Clean-room MIT raw LZ4 block compressor and decompressor.
// Wire-compatible with standard LZ4 block format (e.g. liblz4 / python3-lz4).
std::vector<std::uint8_t> lz4_compress_block(const std::uint8_t* src, std::size_t src_size);

bool lz4_decompress_block(const std::uint8_t* src,
                          std::size_t src_size,
                          std::size_t uncompressed_size,
                          std::vector<std::uint8_t>& out,
                          std::string* out_error = nullptr);

}  // namespace pxp_pack
