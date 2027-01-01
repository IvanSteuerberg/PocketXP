// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "common.hpp"
#include "image_io.hpp"
#include "pocketxp/pal/graphics.hpp"

namespace pxp_pack {

// Canonical TEX_PICA binary layout (little-endian):
//   Header (16 bytes, matches pocketxp::pal::TexPicaHeader):
//     0x00: uint16 orig_width
//     0x02: uint16 orig_height
//     0x04: uint16 page_count      (page_cols * page_rows)
//     0x06: uint16 page_cols       (ceil(orig_width / 1024))
//     0x08: uint16 page_rows       (ceil(orig_height / 1024))
//     0x0A: uint16 page_stride_x   (1024)
//     0x0C: uint16 page_stride_y   (1024)
//     0x0E: uint8  pixel_format    (0=ETC1, 1=ETC1A4, 2=RGBA5551, 3=RGBA4444, 4=RGBA8888)
//     0x0F: uint8  flags           (bit0=row_order_top_to_bottom (1 => row 0 is top),
//                                   bit1=has_alpha, bit2=smooth_alpha, bit3=paginated)
//   Repeated `page_count` times in row-major order (row = 0..page_rows-1, col = 0..page_cols-1):
//     TexPageDesc (12 bytes):
//       0x00: uint16 page_w_pot    (smallest POT >= max(8, logical_w), <= 1024)
//       0x02: uint16 page_h_pot    (smallest POT >= max(8, logical_h), <= 1024)
//       0x04: uint16 logical_w
//       0x06: uint16 logical_h
//       0x08: uint32 byte_size
//     Raw Morton 8x8 swizzled PICA200 texels (`byte_size` bytes):
//       - Row order: TOP-TO-BOTTOM (row 0 = top of page; hardware UV mapping flips V if needed).
//       - RGBA8888: uint32_le (R<<24 | G<<16 | B<<8 | A) -> memory bytes [A, B, G, R].
//       - RGBA5551: uint16_le (R5<<11 | G5<<6 | B5<<1 | A1).
//       - RGBA4444: uint16_le (R4<<12 | G4<<8 | B4<<4 | A4).
//       - ETC1:     8-byte little-endian uint64 color block per 4x4 sub-block (4 blocks per 8x8 tile).
//       - ETC1A4:   8-byte little-endian uint64 4-bit alpha block + 8-byte ETC1 block per 4x4 sub-block.

inline constexpr std::size_t kTexPicaHeaderSize = 16;
inline constexpr std::size_t kTexPageDescSize = 12;

struct AlphaStats {
    std::uint64_t zero_count = 0;
    std::uint64_t mid_count = 0;
    std::uint64_t full_count = 0;

    bool has_alpha() const noexcept { return zero_count > 0 || mid_count > 0; }
    bool smooth_alpha() const noexcept { return mid_count > 0; }
};

struct TexPackResult {
    pocketxp::pal::TexPicaHeader header{};
    std::vector<pocketxp::pal::TexPageDesc> pages;
    std::vector<std::uint8_t> payload;
    std::uint16_t asset_flags = 0;
    AlphaStats alpha{};
};

std::uint16_t next_pot_pica(std::uint32_t dim) noexcept;

AlphaStats analyze_alpha(const RgbaImage& img) noexcept;

pocketxp::pal::PixelFormat choose_pixel_format(const AlphaStats& alpha,
                                               TexFormatOption option) noexcept;

// Swizzles a POT (width, height multiples of 8) straight RGBA8888 buffer (row 0 = top)
// into PICA200 Morton 8x8 tile order using the specified pixel format.
std::vector<std::uint8_t> swizzle_pica_8x8(const std::uint8_t* rgba,
                                           std::uint32_t width_pot,
                                           std::uint32_t height_pot,
                                           pocketxp::pal::PixelFormat format);

// Clean-room decoder turning a PICA200 Morton 8x8 swizzled page back to RGBA8888 (row 0 = top).
// Used for automated round-trip verification tests.
std::vector<std::uint8_t> deswizzle_pica_8x8(const std::uint8_t* swizzled,
                                             std::uint32_t width_pot,
                                             std::uint32_t height_pot,
                                             pocketxp::pal::PixelFormat format);

// Packs an arbitrary RGBA image (splitting >1024 px wide or tall images into a 2D grid
// of <= 1024x1024 POT pages) into a serialized TEX_PICA payload.
bool pack_texture_pica(const RgbaImage& img,
                       TexFormatOption format_opt,
                       TexPackResult& out,
                       std::string* out_error = nullptr);

// Parses a serialized TEX_PICA payload header + page descriptors + byte offsets.
struct ParsedTexPage {
    pocketxp::pal::TexPageDesc desc{};
    std::size_t data_offset = 0;
};

bool parse_tex_pica_payload(const std::uint8_t* data,
                            std::size_t size,
                            pocketxp::pal::TexPicaHeader& out_header,
                            std::vector<ParsedTexPage>& out_pages,
                            std::string* out_error = nullptr);

}  // namespace pxp_pack
