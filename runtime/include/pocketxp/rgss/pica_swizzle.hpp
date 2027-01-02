// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "pocketxp/pal/graphics.hpp"

namespace pocketxp::rgss::pica {

// Returns the smallest power of two >= v, clamped to [8, 1024] for PICA200 textures.
inline std::uint16_t next_pica_pot(std::uint32_t v) noexcept {
    std::uint32_t p = 8;
    while (p < v && p < pal::TexPicaHeader::kMaxPageDimension) {
        p <<= 1;
    }
    if (p > pal::TexPicaHeader::kMaxPageDimension) {
        p = pal::TexPicaHeader::kMaxPageDimension;
    }
    return static_cast<std::uint16_t>(p);
}

inline std::size_t bits_per_pixel(pal::PixelFormat fmt) noexcept {
    switch (fmt) {
        case pal::PixelFormat::ETC1:
            return 4;
        case pal::PixelFormat::ETC1A4:
            return 8;
        case pal::PixelFormat::RGBA5551:
        case pal::PixelFormat::RGBA4444:
            return 16;
        case pal::PixelFormat::RGBA8888:
        default:
            return 32;
    }
}

inline std::size_t calc_texture_bytes(std::uint32_t w_pot,
                                      std::uint32_t h_pot,
                                      pal::PixelFormat fmt) noexcept {
    return (static_cast<std::size_t>(w_pot) * static_cast<std::size_t>(h_pot) *
            bits_per_pixel(fmt)) /
           8;
}

// Morton index within an 8x8 PICA200 tile: interleaves 3-bit X and Y -> (y2 x2 y1 x1 y0 x0).
inline std::uint32_t morton_index_8x8(std::uint32_t x, std::uint32_t y) noexcept {
    const std::uint32_t lx = x & 7U;
    const std::uint32_t ly = y & 7U;
    return ((lx & 1U)) | ((ly & 1U) << 1U) | ((lx & 2U) << 1U) | ((ly & 2U) << 2U) |
           ((lx & 4U) << 2U) | ((ly & 4U) << 3U);
}

inline std::uint32_t tiled_texel_index(std::uint32_t x,
                                       std::uint32_t y,
                                       std::uint32_t w_pot) noexcept {
    const std::uint32_t tile_x = x >> 3U;
    const std::uint32_t tile_y = y >> 3U;
    const std::uint32_t tiles_per_row = w_pot >> 3U;
    return (tile_y * tiles_per_row + tile_x) * 64U + morton_index_8x8(x, y);
}

// Packs straight RGBA8 (r, g, b, a) into PICA200 GPU_RGBA8 (ABGR byte order).
inline std::uint32_t pack_pica_rgba8(std::uint8_t r,
                                     std::uint8_t g,
                                     std::uint8_t b,
                                     std::uint8_t a) noexcept {
    return static_cast<std::uint32_t>(a) | (static_cast<std::uint32_t>(b) << 8U) |
           (static_cast<std::uint32_t>(g) << 16U) | (static_cast<std::uint32_t>(r) << 24U);
}

inline void unpack_pica_rgba8(std::uint32_t packed,
                              std::uint8_t& r,
                              std::uint8_t& g,
                              std::uint8_t& b,
                              std::uint8_t& a) noexcept {
    a = static_cast<std::uint8_t>(packed & 0xFFU);
    b = static_cast<std::uint8_t>((packed >> 8U) & 0xFFU);
    g = static_cast<std::uint8_t>((packed >> 16U) & 0xFFU);
    r = static_cast<std::uint8_t>((packed >> 24U) & 0xFFU);
}

// Packs straight RGBA8 into PICA200 GPU_RGBA5551 (R5 G5 B5 A1).
inline std::uint16_t pack_pica_rgba5551(std::uint8_t r,
                                        std::uint8_t g,
                                        std::uint8_t b,
                                        std::uint8_t a) noexcept {
    const std::uint16_t r5 = static_cast<std::uint16_t>(r >> 3U);
    const std::uint16_t g5 = static_cast<std::uint16_t>(g >> 3U);
    const std::uint16_t b5 = static_cast<std::uint16_t>(b >> 3U);
    const std::uint16_t a1 = (a >= 128U) ? 1U : 0U;
    return static_cast<std::uint16_t>((r5 << 11U) | (g5 << 6U) | (b5 << 1U) | a1);
}

inline void unpack_pica_rgba5551(std::uint16_t packed,
                                 std::uint8_t& r,
                                 std::uint8_t& g,
                                 std::uint8_t& b,
                                 std::uint8_t& a) noexcept {
    const std::uint8_t r5 = static_cast<std::uint8_t>((packed >> 11U) & 0x1FU);
    const std::uint8_t g5 = static_cast<std::uint8_t>((packed >> 6U) & 0x1FU);
    const std::uint8_t b5 = static_cast<std::uint8_t>((packed >> 1U) & 0x1FU);
    r = static_cast<std::uint8_t>((r5 << 3U) | (r5 >> 2U));
    g = static_cast<std::uint8_t>((g5 << 3U) | (g5 >> 2U));
    b = static_cast<std::uint8_t>((b5 << 3U) | (b5 >> 2U));
    a = (packed & 1U) ? 255U : 0U;
}

// Packs straight RGBA8 into PICA200 GPU_RGBA4 (R4 G4 B4 A4).
inline std::uint16_t pack_pica_rgba4444(std::uint8_t r,
                                        std::uint8_t g,
                                        std::uint8_t b,
                                        std::uint8_t a) noexcept {
    const std::uint16_t r4 = static_cast<std::uint16_t>(r >> 4U);
    const std::uint16_t g4 = static_cast<std::uint16_t>(g >> 4U);
    const std::uint16_t b4 = static_cast<std::uint16_t>(b >> 4U);
    const std::uint16_t a4 = static_cast<std::uint16_t>(a >> 4U);
    return static_cast<std::uint16_t>((r4 << 12U) | (g4 << 8U) | (b4 << 4U) | a4);
}

inline void unpack_pica_rgba4444(std::uint16_t packed,
                                 std::uint8_t& r,
                                 std::uint8_t& g,
                                 std::uint8_t& b,
                                 std::uint8_t& a) noexcept {
    const std::uint8_t r4 = static_cast<std::uint8_t>((packed >> 12U) & 0x0FU);
    const std::uint8_t g4 = static_cast<std::uint8_t>((packed >> 8U) & 0x0FU);
    const std::uint8_t b4 = static_cast<std::uint8_t>((packed >> 4U) & 0x0FU);
    const std::uint8_t a4 = static_cast<std::uint8_t>(packed & 0x0FU);
    r = static_cast<std::uint8_t>((r4 << 4U) | r4);
    g = static_cast<std::uint8_t>((g4 << 4U) | g4);
    b = static_cast<std::uint8_t>((b4 << 4U) | b4);
    a = static_cast<std::uint8_t>((a4 << 4U) | a4);
}

// Swizzles linear top-to-bottom RGBA8 pixels into a PICA200 Morton-tiled texture buffer.
// Supports RGBA8888, RGBA5551, and RGBA4444. Row 0 in src corresponds to tile row 0 in dst.
inline bool swizzle_rgba_region_to_pica(const std::uint8_t* src_rgba,
                                        std::uint32_t src_row_stride,
                                        std::uint32_t dst_x,
                                        std::uint32_t dst_y,
                                        std::uint32_t region_w,
                                        std::uint32_t region_h,
                                        std::uint8_t* dst_pica,
                                        std::uint32_t dst_w_pot,
                                        std::uint32_t dst_h_pot,
                                        pal::PixelFormat fmt) noexcept {
    if (!src_rgba || !dst_pica || dst_w_pot < 8 || dst_h_pot < 8) {
        return false;
    }
    if (dst_x >= dst_w_pot || dst_y >= dst_h_pot) {
        return true;
    }
    const std::uint32_t max_w = std::min(region_w, dst_w_pot - dst_x);
    const std::uint32_t max_h = std::min(region_h, dst_h_pot - dst_y);

    if (fmt == pal::PixelFormat::RGBA8888) {
        auto* out32 = reinterpret_cast<std::uint32_t*>(dst_pica);
        for (std::uint32_t y = 0; y < max_h; ++y) {
            const std::uint8_t* row = src_rgba + static_cast<std::size_t>(y) * src_row_stride;
            const std::uint32_t py = dst_y + y;
            for (std::uint32_t x = 0; x < max_w; ++x) {
                const std::uint32_t px = dst_x + x;
                const std::uint32_t idx = tiled_texel_index(px, py, dst_w_pot);
                const std::size_t off = static_cast<std::size_t>(x) * 4U;
                out32[idx] = pack_pica_rgba8(row[off], row[off + 1], row[off + 2], row[off + 3]);
            }
        }
        return true;
    }
    if (fmt == pal::PixelFormat::RGBA5551) {
        auto* out16 = reinterpret_cast<std::uint16_t*>(dst_pica);
        for (std::uint32_t y = 0; y < max_h; ++y) {
            const std::uint8_t* row = src_rgba + static_cast<std::size_t>(y) * src_row_stride;
            const std::uint32_t py = dst_y + y;
            for (std::uint32_t x = 0; x < max_w; ++x) {
                const std::uint32_t px = dst_x + x;
                const std::uint32_t idx = tiled_texel_index(px, py, dst_w_pot);
                const std::size_t off = static_cast<std::size_t>(x) * 4U;
                out16[idx] = pack_pica_rgba5551(row[off], row[off + 1], row[off + 2], row[off + 3]);
            }
        }
        return true;
    }
    if (fmt == pal::PixelFormat::RGBA4444) {
        auto* out16 = reinterpret_cast<std::uint16_t*>(dst_pica);
        for (std::uint32_t y = 0; y < max_h; ++y) {
            const std::uint8_t* row = src_rgba + static_cast<std::size_t>(y) * src_row_stride;
            const std::uint32_t py = dst_y + y;
            for (std::uint32_t x = 0; x < max_w; ++x) {
                const std::uint32_t px = dst_x + x;
                const std::uint32_t idx = tiled_texel_index(px, py, dst_w_pot);
                const std::size_t off = static_cast<std::size_t>(x) * 4U;
                out16[idx] = pack_pica_rgba4444(row[off], row[off + 1], row[off + 2], row[off + 3]);
            }
        }
        return true;
    }
    return false;
}

inline std::uint8_t clamp_u8_int(int v) noexcept {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return static_cast<std::uint8_t>(v);
}

inline std::uint8_t expand_4_to_8(std::uint32_t v) noexcept {
    return static_cast<std::uint8_t>((v << 4U) | v);
}

inline std::uint8_t expand_5_to_8(std::uint32_t v) noexcept {
    return static_cast<std::uint8_t>((v << 3U) | (v >> 2U));
}

// Decodes a single 4x4 PICA200 ETC1 color block (little-endian 64-bit) into RGBA pixels.
inline void decode_etc1_block_4x4(std::uint64_t block,
                                  const std::uint64_t* alpha_block,
                                  std::uint32_t dst_x,
                                  std::uint32_t dst_y,
                                  std::uint32_t logical_w,
                                  std::uint32_t logical_h,
                                  std::uint8_t* out_rgba,
                                  std::uint32_t stride_pixels = 0) noexcept {
    if (!stride_pixels) stride_pixels = logical_w;
    static constexpr int kEtc1ModifierTable[8][4] = {
        {2, 8, -2, -8},
        {5, 17, -5, -17},
        {9, 29, -9, -29},
        {13, 42, -13, -42},
        {18, 60, -18, -60},
        {24, 80, -24, -80},
        {33, 106, -33, -106},
        {47, 183, -47, -183},
    };
    static constexpr std::uint32_t kModIndexOrder[4] = {2, 3, 1, 0};

    const std::uint32_t hi = static_cast<std::uint32_t>(block >> 32U);
    const std::uint32_t lo = static_cast<std::uint32_t>(block & 0xFFFFFFFFU);

    const bool flip = (hi & 0x01U) != 0U;
    const bool diff = (hi & 0x02U) != 0U;
    const std::uint32_t cw1 = (hi >> 5U) & 0x07U;
    const std::uint32_t cw2 = (hi >> 2U) & 0x07U;

    int base1[3] = {0, 0, 0};
    int base2[3] = {0, 0, 0};
    if (diff) {
        auto sign3 = [](std::uint32_t v) noexcept -> int {
            return (v & 0x04U) ? static_cast<int>(v) - 8 : static_cast<int>(v);
        };
        const int r1 = static_cast<int>((hi >> 27U) & 0x1FU);
        const int g1 = static_cast<int>((hi >> 19U) & 0x1FU);
        const int b1 = static_cast<int>((hi >> 11U) & 0x1FU);
        const int r2 = std::clamp(r1 + sign3((hi >> 24U) & 0x07U), 0, 31);
        const int g2 = std::clamp(g1 + sign3((hi >> 16U) & 0x07U), 0, 31);
        const int b2 = std::clamp(b1 + sign3((hi >> 8U) & 0x07U), 0, 31);
        base1[0] = expand_5_to_8(static_cast<std::uint32_t>(r1));
        base1[1] = expand_5_to_8(static_cast<std::uint32_t>(g1));
        base1[2] = expand_5_to_8(static_cast<std::uint32_t>(b1));
        base2[0] = expand_5_to_8(static_cast<std::uint32_t>(r2));
        base2[1] = expand_5_to_8(static_cast<std::uint32_t>(g2));
        base2[2] = expand_5_to_8(static_cast<std::uint32_t>(b2));
    } else {
        base1[0] = expand_4_to_8((hi >> 28U) & 0x0FU);
        base1[1] = expand_4_to_8((hi >> 20U) & 0x0FU);
        base1[2] = expand_4_to_8((hi >> 12U) & 0x0FU);
        base2[0] = expand_4_to_8((hi >> 24U) & 0x0FU);
        base2[1] = expand_4_to_8((hi >> 16U) & 0x0FU);
        base2[2] = expand_4_to_8((hi >> 8U) & 0x0FU);
    }

    for (std::uint32_t ly = 0; ly < 4; ++ly) {
        const std::uint32_t py = dst_y + ly;
        if (py >= logical_h) continue;
        for (std::uint32_t lx = 0; lx < 4; ++lx) {
            const std::uint32_t px = dst_x + lx;
            if (px >= logical_w) continue;
            const std::uint32_t bit_idx = lx * 4U + ly;
            const std::uint32_t lsb = (lo >> bit_idx) & 1U;
            const std::uint32_t msb = (lo >> (bit_idx + 16U)) & 1U;
            const std::uint32_t idx = (msb << 1U) | lsb;
            const bool sub2 = flip ? (ly >= 2U) : (lx >= 2U);
            const int* base = sub2 ? base2 : base1;
            const std::uint32_t cw = sub2 ? cw2 : cw1;
            const int mod = kEtc1ModifierTable[cw][kModIndexOrder[idx]];

            std::uint8_t a = 255U;
            if (alpha_block) {
                const std::uint32_t a4 =
                    static_cast<std::uint32_t>((*alpha_block >> (bit_idx * 4U)) & 0x0FU);
                a = expand_4_to_8(a4);
            }

            const std::size_t out_off =
                (static_cast<std::size_t>(py) * stride_pixels + px) * 4U;
            out_rgba[out_off + 0] = clamp_u8_int(base[0] + mod);
            out_rgba[out_off + 1] = clamp_u8_int(base[1] + mod);
            out_rgba[out_off + 2] = clamp_u8_int(base[2] + mod);
            out_rgba[out_off + 3] = a;
        }
    }
}

// Unswizzles a PICA200 Morton-tiled texture (any of the 5 PixelFormats) to linear RGBA8.
inline bool unswizzle_pica_to_rgba(const std::uint8_t* src_pica,
                                   std::size_t src_size,
                                   std::uint32_t src_w_pot,
                                   std::uint32_t src_h_pot,
                                   std::uint32_t logical_w,
                                   std::uint32_t logical_h,
                                   pal::PixelFormat fmt,
                                   std::uint8_t* out_rgba,
                                  std::uint32_t stride_pixels = 0) noexcept {
    if (!stride_pixels) stride_pixels = logical_w;
    if (stride_pixels < logical_w || !src_pica || !out_rgba || src_w_pot < 8 || src_h_pot < 8) {
        return false;
    }
    const std::size_t required = calc_texture_bytes(src_w_pot, src_h_pot, fmt);
    if (src_size < required) {
        return false;
    }
    const std::uint32_t cw = std::min(logical_w, src_w_pot);
    const std::uint32_t ch = std::min(logical_h, src_h_pot);

    if (fmt == pal::PixelFormat::RGBA8888) {
        const auto* in32 = reinterpret_cast<const std::uint32_t*>(src_pica);
        for (std::uint32_t y = 0; y < ch; ++y) {
            for (std::uint32_t x = 0; x < cw; ++x) {
                const std::uint32_t idx = tiled_texel_index(x, y, src_w_pot);
                const std::size_t off = (static_cast<std::size_t>(y) * stride_pixels + x) * 4U;
                unpack_pica_rgba8(in32[idx], out_rgba[off], out_rgba[off + 1], out_rgba[off + 2],
                                  out_rgba[off + 3]);
            }
        }
        return true;
    }
    if (fmt == pal::PixelFormat::RGBA5551) {
        const auto* in16 = reinterpret_cast<const std::uint16_t*>(src_pica);
        for (std::uint32_t y = 0; y < ch; ++y) {
            for (std::uint32_t x = 0; x < cw; ++x) {
                const std::uint32_t idx = tiled_texel_index(x, y, src_w_pot);
                const std::size_t off = (static_cast<std::size_t>(y) * stride_pixels + x) * 4U;
                unpack_pica_rgba5551(in16[idx], out_rgba[off], out_rgba[off + 1], out_rgba[off + 2],
                                     out_rgba[off + 3]);
            }
        }
        return true;
    }
    if (fmt == pal::PixelFormat::RGBA4444) {
        const auto* in16 = reinterpret_cast<const std::uint16_t*>(src_pica);
        for (std::uint32_t y = 0; y < ch; ++y) {
            for (std::uint32_t x = 0; x < cw; ++x) {
                const std::uint32_t idx = tiled_texel_index(x, y, src_w_pot);
                const std::size_t off = (static_cast<std::size_t>(y) * stride_pixels + x) * 4U;
                unpack_pica_rgba4444(in16[idx], out_rgba[off], out_rgba[off + 1], out_rgba[off + 2],
                                     out_rgba[off + 3]);
            }
        }
        return true;
    }
    if (fmt == pal::PixelFormat::ETC1 || fmt == pal::PixelFormat::ETC1A4) {
        const bool has_alpha = (fmt == pal::PixelFormat::ETC1A4);
        const std::size_t block_stride = has_alpha ? 16U : 8U;
        const std::uint32_t tiles_x = src_w_pot >> 3U;
        const std::uint32_t tiles_y = src_h_pot >> 3U;
        std::size_t offset = 0;
        for (std::uint32_t ty = 0; ty < tiles_y; ++ty) {
            for (std::uint32_t tx = 0; tx < tiles_x; ++tx) {
                for (std::uint32_t sub = 0; sub < 4; ++sub) {
                    const std::uint32_t sx = (sub & 1U) * 4U;
                    const std::uint32_t sy = (sub >> 1U) * 4U;
                    std::uint64_t alpha_val = 0;
                    std::uint64_t color_val = 0;
                    if (has_alpha) {
                        std::memcpy(&alpha_val, src_pica + offset, 8);
                        std::memcpy(&color_val, src_pica + offset + 8, 8);
                    } else {
                        std::memcpy(&color_val, src_pica + offset, 8);
                    }
                    decode_etc1_block_4x4(color_val, has_alpha ? &alpha_val : nullptr,
                                          tx * 8U + sx, ty * 8U + sy, logical_w, logical_h,
                                          out_rgba, stride_pixels);
                    offset += block_stride;
                }
            }
        }
        return true;
    }
    return false;
}

// Helper for little-endian 64-bit write in synthetic ETC1/ETC1A4 tests and packing.
inline void encode_solid_etc1_block_4x4(std::uint8_t r,
                                        std::uint8_t g,
                                        std::uint8_t b,
                                        std::uint8_t a,
                                        bool with_alpha,
                                        std::uint8_t* out_block) noexcept {
    if (with_alpha) {
        const std::uint8_t a4 = static_cast<std::uint8_t>(a >> 4U);
        const std::uint8_t ab = static_cast<std::uint8_t>((a4 << 4U) | a4);
        std::memset(out_block, ab, 8);
        out_block += 8;
    }
    // Differential mode (diff=1, flip=0), zero deltas, cw1=cw2=0, all modifier indices = 0 (mod=+2).
    const std::uint32_t r5 = static_cast<std::uint32_t>(std::max<int>(0, r - 2)) >> 3U;
    const std::uint32_t g5 = static_cast<std::uint32_t>(std::max<int>(0, g - 2)) >> 3U;
    const std::uint32_t b5 = static_cast<std::uint32_t>(std::max<int>(0, b - 2)) >> 3U;
    const std::uint32_t hi = (r5 << 27U) | (g5 << 19U) | (b5 << 11U) | 0x02U;
    const std::uint64_t val = static_cast<std::uint64_t>(hi) << 32U;
    std::memcpy(out_block, &val, 8);
}

}  // namespace pocketxp::rgss::pica
