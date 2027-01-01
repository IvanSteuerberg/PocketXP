// SPDX-License-Identifier: MIT
#include "tex_packer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

namespace pxp_pack {
namespace {

inline constexpr std::int32_t kEtc1Modifiers[8][4] = {
    {2, 8, -2, -8},
    {5, 17, -5, -17},
    {9, 29, -9, -29},
    {13, 42, -13, -42},
    {18, 60, -18, -60},
    {24, 80, -24, -80},
    {33, 106, -33, -106},
    {47, 183, -47, -183},
};

inline std::uint32_t morton_8x8(std::uint32_t x, std::uint32_t y) noexcept {
    return ((x & 1u) << 0) | ((y & 1u) << 1) |
           ((x & 2u) << 1) | ((y & 2u) << 2) |
           ((x & 4u) << 2) | ((y & 4u) << 3);
}

inline std::uint8_t quantize_u8_to_bits(std::uint8_t v, int bits) noexcept {
    const int max_q = (1 << bits) - 1;
    return static_cast<std::uint8_t>((static_cast<int>(v) * max_q + 127) / 255);
}

inline std::uint8_t expand_4_to_8(std::uint8_t v) noexcept {
    return static_cast<std::uint8_t>((v << 4) | v);
}

inline std::uint8_t expand_5_to_8(std::uint8_t v) noexcept {
    return static_cast<std::uint8_t>((v << 3) | (v >> 2));
}

inline std::uint8_t clamp_u8(std::int32_t v) noexcept {
    return static_cast<std::uint8_t>(std::clamp<std::int32_t>(v, 0, 255));
}

inline std::uint16_t pack_rgba5551(const std::uint8_t* px) noexcept {
    const std::uint16_t r = quantize_u8_to_bits(px[0], 5);
    const std::uint16_t g = quantize_u8_to_bits(px[1], 5);
    const std::uint16_t b = quantize_u8_to_bits(px[2], 5);
    const std::uint16_t a = (px[3] >= 128) ? 1u : 0u;
    return static_cast<std::uint16_t>((r << 11) | (g << 6) | (b << 1) | a);
}

inline std::uint16_t pack_rgba4444(const std::uint8_t* px) noexcept {
    const std::uint16_t r = quantize_u8_to_bits(px[0], 4);
    const std::uint16_t g = quantize_u8_to_bits(px[1], 4);
    const std::uint16_t b = quantize_u8_to_bits(px[2], 4);
    const std::uint16_t a = quantize_u8_to_bits(px[3], 4);
    return static_cast<std::uint16_t>((r << 12) | (g << 8) | (b << 4) | a);
}

inline std::uint32_t pack_rgba8888_pica(const std::uint8_t* px) noexcept {
    return (static_cast<std::uint32_t>(px[0]) << 24) |
           (static_cast<std::uint32_t>(px[1]) << 16) |
           (static_cast<std::uint32_t>(px[2]) << 8) |
           static_cast<std::uint32_t>(px[3]);
}

struct SubblockFit {
    std::uint32_t error = std::numeric_limits<std::uint32_t>::max();
    std::uint8_t table_idx = 0;
    std::uint8_t mod_indices[8]{};
};

// Finds the best modifier table (0..7) and per-pixel selector (0..3) for an 8-pixel sub-block.
SubblockFit fit_etc1_subblock(const std::array<std::array<std::uint8_t, 3>, 8>& pixels,
                              std::uint8_t base_r8,
                              std::uint8_t base_g8,
                              std::uint8_t base_b8) noexcept {
    // Precompute the clamped modifier result for each table/selector once per
    // sub-block instead of recomputing base+delta for every pixel.
    std::uint8_t cand_r[8][4]{};
    std::uint8_t cand_g[8][4]{};
    std::uint8_t cand_b[8][4]{};
    for (std::uint8_t t = 0; t < 8; ++t) {
        for (std::uint8_t m = 0; m < 4; ++m) {
            const std::int32_t delta = kEtc1Modifiers[t][m];
            cand_r[t][m] = clamp_u8(static_cast<std::int32_t>(base_r8) + delta);
            cand_g[t][m] = clamp_u8(static_cast<std::int32_t>(base_g8) + delta);
            cand_b[t][m] = clamp_u8(static_cast<std::int32_t>(base_b8) + delta);
        }
    }

    SubblockFit best{};
    for (std::uint8_t t = 0; t < 8; ++t) {
        std::uint32_t total_err = 0;
        std::uint8_t local_idx[8]{};

        for (std::size_t i = 0; i < 8; ++i) {
            const std::int32_t pr = pixels[i][0];
            const std::int32_t pg = pixels[i][1];
            const std::int32_t pb = pixels[i][2];

            std::uint32_t best_px_err = std::numeric_limits<std::uint32_t>::max();
            std::uint8_t best_m = 0;
            for (std::uint8_t m = 0; m < 4; ++m) {
                const std::int32_t dr = static_cast<std::int32_t>(cand_r[t][m]) - pr;
                const std::int32_t dg = static_cast<std::int32_t>(cand_g[t][m]) - pg;
                const std::int32_t db = static_cast<std::int32_t>(cand_b[t][m]) - pb;
                // Slightly weight green for perceptual quality.
                const std::uint32_t err =
                    static_cast<std::uint32_t>(dr * dr * 2 + dg * dg * 4 + db * db * 2);
                if (err < best_px_err) {
                    best_px_err = err;
                    best_m = m;
                }
            }
            total_err += best_px_err;
            local_idx[i] = best_m;
            if (total_err >= best.error) {
                break;
            }
        }

        if (total_err < best.error) {
            best.error = total_err;
            best.table_idx = t;
            std::memcpy(best.mod_indices, local_idx, sizeof(local_idx));
        }
    }
    return best;
}

// Finds the quantized base value (4 or 5 bits) whose expanded value shifted by
// `delta` is closest to `target`. Returns the base value and writes the decoded
// (clamped) channel value through `out_val`.
inline std::uint8_t find_solid_base(std::uint8_t target,
                                    std::int32_t delta,
                                    int bits,
                                    std::uint8_t& out_val) noexcept {
    const int max_q = (1 << bits) - 1;
    const int shifted =
        std::clamp(static_cast<int>(target) - delta, 0, 255);
    const int q0 = static_cast<int>(
        quantize_u8_to_bits(static_cast<std::uint8_t>(shifted), bits));
    int best_q = q0;
    int best_err = std::numeric_limits<int>::max();
    std::int32_t best_val = 0;
    for (int dq = -1; dq <= 1; ++dq) {
        const int q = std::clamp(q0 + dq, 0, max_q);
        const std::uint8_t expanded =
            (bits == 5) ? expand_5_to_8(static_cast<std::uint8_t>(q))
                        : expand_4_to_8(static_cast<std::uint8_t>(q));
        const std::int32_t v =
            static_cast<std::int32_t>(clamp_u8(static_cast<std::int32_t>(expanded) + delta));
        const int diff = static_cast<int>(v) - static_cast<int>(target);
        const int err = diff * diff;
        if (err < best_err) {
            best_err = err;
            best_q = q;
            best_val = v;
        }
    }
    out_val = static_cast<std::uint8_t>(best_val);
    return static_cast<std::uint8_t>(best_q);
}

// Encodes a constant-color 4x4 block directly in O(1) without searching
// per-pixel modifiers or flip modes. Both sub-blocks share the same base color
// and all 16 selectors are identical, so the block is fully described by the
// mode (4-4-4 individual / 5-5-5 differential), one base per channel, one
// modifier table and one modifier index.
std::uint64_t encode_etc1_solid_color_block(std::uint8_t r,
                                            std::uint8_t g,
                                            std::uint8_t b) noexcept {
    std::uint64_t best_block = 0;
    std::uint32_t best_err = std::numeric_limits<std::uint32_t>::max();

    for (int mode = 0; mode < 2; ++mode) {
        const bool diff = (mode == 1);
        const int bits = diff ? 5 : 4;
        for (std::uint8_t t = 0; t < 8; ++t) {
            for (std::uint8_t m = 0; m < 4; ++m) {
                const std::int32_t delta = kEtc1Modifiers[t][m];
                std::uint8_t vr = 0, vg = 0, vb = 0;
                const std::uint8_t rq = find_solid_base(r, delta, bits, vr);
                const std::uint8_t gq = find_solid_base(g, delta, bits, vg);
                const std::uint8_t bq = find_solid_base(b, delta, bits, vb);
                const std::int32_t dr = static_cast<std::int32_t>(vr) - r;
                const std::int32_t dg = static_cast<std::int32_t>(vg) - g;
                const std::int32_t db = static_cast<std::int32_t>(vb) - b;
                const std::uint32_t err =
                    static_cast<std::uint32_t>(dr * dr * 2 + dg * dg * 4 + db * db * 2);
                if (err >= best_err) {
                    continue;
                }
                best_err = err;

                std::uint64_t val = 0;
                if (diff) {
                    val |= static_cast<std::uint64_t>(rq & 0x1Fu) << 59;
                    val |= static_cast<std::uint64_t>(gq & 0x1Fu) << 51;
                    val |= static_cast<std::uint64_t>(bq & 0x1Fu) << 43;
                    val |= std::uint64_t{1} << 33;
                } else {
                    val |= static_cast<std::uint64_t>(rq & 0x0Fu) << 60;
                    val |= static_cast<std::uint64_t>(rq & 0x0Fu) << 56;
                    val |= static_cast<std::uint64_t>(gq & 0x0Fu) << 52;
                    val |= static_cast<std::uint64_t>(gq & 0x0Fu) << 48;
                    val |= static_cast<std::uint64_t>(bq & 0x0Fu) << 44;
                    val |= static_cast<std::uint64_t>(bq & 0x0Fu) << 40;
                }
                val |= static_cast<std::uint64_t>(t & 0x07u) << 37;
                val |= static_cast<std::uint64_t>(t & 0x07u) << 34;
                // All 16 pixels share selector m (bits 0..15 lsb, 16..31 msb).
                if ((m & 1u) != 0) {
                    val |= 0x0000FFFFull;
                }
                if ((m & 2u) != 0) {
                    val |= 0xFFFF0000ull;
                }
                best_block = val;
            }
        }
    }
    return best_block;
}

bool is_uniform_rgb_block(const std::array<std::uint8_t, 16 * 3>& block_rgb) noexcept {
    const std::uint8_t r = block_rgb[0];
    const std::uint8_t g = block_rgb[1];
    const std::uint8_t b = block_rgb[2];
    for (std::size_t i = 1; i < 16; ++i) {
        const std::size_t o = i * 3;
        if (block_rgb[o + 0] != r || block_rgb[o + 1] != g || block_rgb[o + 2] != b) {
            return false;
        }
    }
    return true;
}

std::array<std::uint8_t, 3> subblock_avg(
    const std::array<std::array<std::uint8_t, 3>, 8>& pixels) noexcept {
    std::uint32_t sr = 0, sg = 0, sb = 0;
    for (const auto& p : pixels) {
        sr += p[0];
        sg += p[1];
        sb += p[2];
    }
    return {
        static_cast<std::uint8_t>((sr + 4) / 8),
        static_cast<std::uint8_t>((sg + 4) / 8),
        static_cast<std::uint8_t>((sb + 4) / 8),
    };
}

std::uint64_t encode_etc1_color_block(const std::array<std::uint8_t, 16 * 3>& block_rgb) noexcept {
    // Uniform solid-color fast path: exact O(1) solid block encoding.
    if (is_uniform_rgb_block(block_rgb)) {
        return encode_etc1_solid_color_block(block_rgb[0], block_rgb[1], block_rgb[2]);
    }

    std::uint64_t best_block = 0;
    std::uint32_t best_err = std::numeric_limits<std::uint32_t>::max();

    for (int flip = 0; flip < 2; ++flip) {
        std::array<std::array<std::uint8_t, 3>, 8> sb[2]{};
        std::uint8_t coord_x[2][8]{};
        std::uint8_t coord_y[2][8]{};
        std::size_t cnt[2] = {0, 0};

        for (std::uint8_t y = 0; y < 4; ++y) {
            for (std::uint8_t x = 0; x < 4; ++x) {
                const int s = (flip == 0) ? (x >= 2 ? 1 : 0) : (y >= 2 ? 1 : 0);
                const std::size_t src = (static_cast<std::size_t>(y) * 4 + x) * 3;
                const std::size_t k = cnt[s]++;
                sb[s][k] = {block_rgb[src], block_rgb[src + 1], block_rgb[src + 2]};
                coord_x[s][k] = x;
                coord_y[s][k] = y;
            }
        }

        const auto avg0 = subblock_avg(sb[0]);
        const auto avg1 = subblock_avg(sb[1]);

        auto emit_candidate = [&](bool diff_mode,
                                  std::uint8_t r1,
                                  std::uint8_t g1,
                                  std::uint8_t b1,
                                  std::uint8_t r2_or_dr,
                                  std::uint8_t g2_or_dg,
                                  std::uint8_t b2_or_db,
                                  std::uint8_t br1,
                                  std::uint8_t bg1,
                                  std::uint8_t bb1,
                                  std::uint8_t br2,
                                  std::uint8_t bg2,
                                  std::uint8_t bb2) {
            const SubblockFit f0 = fit_etc1_subblock(sb[0], br1, bg1, bb1);
            const SubblockFit f1 = fit_etc1_subblock(sb[1], br2, bg2, bb2);
            const std::uint32_t err =
                (f0.error > std::numeric_limits<std::uint32_t>::max() - f1.error)
                    ? std::numeric_limits<std::uint32_t>::max()
                    : (f0.error + f1.error);
            if (err >= best_err) {
                return;
            }
            best_err = err;

            std::uint64_t val = 0;
            if (diff_mode) {
                val |= static_cast<std::uint64_t>(r1 & 0x1Fu) << 59;
                val |= static_cast<std::uint64_t>(r2_or_dr & 0x07u) << 56;
                val |= static_cast<std::uint64_t>(g1 & 0x1Fu) << 51;
                val |= static_cast<std::uint64_t>(g2_or_dg & 0x07u) << 48;
                val |= static_cast<std::uint64_t>(b1 & 0x1Fu) << 43;
                val |= static_cast<std::uint64_t>(b2_or_db & 0x07u) << 40;
                val |= std::uint64_t{1} << 33;
            } else {
                val |= static_cast<std::uint64_t>(r1 & 0x0Fu) << 60;
                val |= static_cast<std::uint64_t>(r2_or_dr & 0x0Fu) << 56;
                val |= static_cast<std::uint64_t>(g1 & 0x0Fu) << 52;
                val |= static_cast<std::uint64_t>(g2_or_dg & 0x0Fu) << 48;
                val |= static_cast<std::uint64_t>(b1 & 0x0Fu) << 44;
                val |= static_cast<std::uint64_t>(b2_or_db & 0x0Fu) << 40;
            }
            val |= static_cast<std::uint64_t>(f0.table_idx & 0x07u) << 37;
            val |= static_cast<std::uint64_t>(f1.table_idx & 0x07u) << 34;
            val |= static_cast<std::uint64_t>(flip & 1) << 32;

            const SubblockFit* fits[2] = {&f0, &f1};
            for (int s = 0; s < 2; ++s) {
                for (std::size_t k = 0; k < 8; ++k) {
                    const std::uint8_t idx = fits[s]->mod_indices[k];
                    const std::uint32_t bit =
                        static_cast<std::uint32_t>(coord_x[s][k]) * 4u + coord_y[s][k];
                    const std::uint64_t lsb = idx & 1u;
                    const std::uint64_t msb = (idx >> 1) & 1u;
                    val |= lsb << bit;
                    val |= msb << (bit + 16u);
                }
            }
            best_block = val;
        };

        // Individual 4-4-4 mode.
        const std::uint8_t r1_4 = quantize_u8_to_bits(avg0[0], 4);
        const std::uint8_t g1_4 = quantize_u8_to_bits(avg0[1], 4);
        const std::uint8_t b1_4 = quantize_u8_to_bits(avg0[2], 4);
        const std::uint8_t r2_4 = quantize_u8_to_bits(avg1[0], 4);
        const std::uint8_t g2_4 = quantize_u8_to_bits(avg1[1], 4);
        const std::uint8_t b2_4 = quantize_u8_to_bits(avg1[2], 4);
        emit_candidate(false, r1_4, g1_4, b1_4, r2_4, g2_4, b2_4,
                       expand_4_to_8(r1_4), expand_4_to_8(g1_4), expand_4_to_8(b1_4),
                       expand_4_to_8(r2_4), expand_4_to_8(g2_4), expand_4_to_8(b2_4));

        // Differential 5-5-5 + 3-3-3 mode (clamp deltas to [-4, 3]).
        const int r1_5 = quantize_u8_to_bits(avg0[0], 5);
        const int g1_5 = quantize_u8_to_bits(avg0[1], 5);
        const int b1_5 = quantize_u8_to_bits(avg0[2], 5);
        const int r2_5_target = quantize_u8_to_bits(avg1[0], 5);
        const int g2_5_target = quantize_u8_to_bits(avg1[1], 5);
        const int b2_5_target = quantize_u8_to_bits(avg1[2], 5);
        const int dr = std::clamp(r2_5_target - r1_5, -4, 3);
        const int dg = std::clamp(g2_5_target - g1_5, -4, 3);
        const int db = std::clamp(b2_5_target - b1_5, -4, 3);
        const int r2_5 = r1_5 + dr;
        const int g2_5 = g1_5 + dg;
        const int b2_5 = b1_5 + db;
        if (r2_5 >= 0 && r2_5 <= 31 && g2_5 >= 0 && g2_5 <= 31 && b2_5 >= 0 && b2_5 <= 31) {
            emit_candidate(true,
                           static_cast<std::uint8_t>(r1_5),
                           static_cast<std::uint8_t>(g1_5),
                           static_cast<std::uint8_t>(b1_5),
                           static_cast<std::uint8_t>(dr & 0x07),
                           static_cast<std::uint8_t>(dg & 0x07),
                           static_cast<std::uint8_t>(db & 0x07),
                           expand_5_to_8(static_cast<std::uint8_t>(r1_5)),
                           expand_5_to_8(static_cast<std::uint8_t>(g1_5)),
                           expand_5_to_8(static_cast<std::uint8_t>(b1_5)),
                           expand_5_to_8(static_cast<std::uint8_t>(r2_5)),
                           expand_5_to_8(static_cast<std::uint8_t>(g2_5)),
                           expand_5_to_8(static_cast<std::uint8_t>(b2_5)));
        }
    }

    return best_block;
}

void decode_etc1_color_block(std::uint64_t val, std::array<std::uint8_t, 16 * 3>& out_rgb) noexcept {
    const bool diff = ((val >> 33) & 1u) != 0;
    const bool flip = ((val >> 32) & 1u) != 0;
    const std::uint8_t t0 = static_cast<std::uint8_t>((val >> 37) & 0x07u);
    const std::uint8_t t1 = static_cast<std::uint8_t>((val >> 34) & 0x07u);

    std::uint8_t br[2]{}, bg[2]{}, bb[2]{};
    if (diff) {
        const int r1 = static_cast<int>((val >> 59) & 0x1Fu);
        const int g1 = static_cast<int>((val >> 51) & 0x1Fu);
        const int b1 = static_cast<int>((val >> 43) & 0x1Fu);
        int dr = static_cast<int>((val >> 56) & 0x07u);
        int dg = static_cast<int>((val >> 48) & 0x07u);
        int db = static_cast<int>((val >> 40) & 0x07u);
        if (dr >= 4) dr -= 8;
        if (dg >= 4) dg -= 8;
        if (db >= 4) db -= 8;
        const int r2 = std::clamp(r1 + dr, 0, 31);
        const int g2 = std::clamp(g1 + dg, 0, 31);
        const int b2 = std::clamp(b1 + db, 0, 31);
        br[0] = expand_5_to_8(static_cast<std::uint8_t>(r1));
        bg[0] = expand_5_to_8(static_cast<std::uint8_t>(g1));
        bb[0] = expand_5_to_8(static_cast<std::uint8_t>(b1));
        br[1] = expand_5_to_8(static_cast<std::uint8_t>(r2));
        bg[1] = expand_5_to_8(static_cast<std::uint8_t>(g2));
        bb[1] = expand_5_to_8(static_cast<std::uint8_t>(b2));
    } else {
        br[0] = expand_4_to_8(static_cast<std::uint8_t>((val >> 60) & 0x0Fu));
        bg[0] = expand_4_to_8(static_cast<std::uint8_t>((val >> 52) & 0x0Fu));
        bb[0] = expand_4_to_8(static_cast<std::uint8_t>((val >> 44) & 0x0Fu));
        br[1] = expand_4_to_8(static_cast<std::uint8_t>((val >> 56) & 0x0Fu));
        bg[1] = expand_4_to_8(static_cast<std::uint8_t>((val >> 48) & 0x0Fu));
        bb[1] = expand_4_to_8(static_cast<std::uint8_t>((val >> 40) & 0x0Fu));
    }

    const std::uint8_t tables[2] = {t0, t1};
    for (std::uint32_t y = 0; y < 4; ++y) {
        for (std::uint32_t x = 0; x < 4; ++x) {
            const int s = flip ? (y >= 2 ? 1 : 0) : (x >= 2 ? 1 : 0);
            const std::uint32_t bit = x * 4u + y;
            const std::uint32_t lsb = static_cast<std::uint32_t>((val >> bit) & 1u);
            const std::uint32_t msb = static_cast<std::uint32_t>((val >> (bit + 16u)) & 1u);
            const std::uint32_t m = (msb << 1) | lsb;
            const std::int32_t delta = kEtc1Modifiers[tables[s]][m];
            const std::size_t dst = (static_cast<std::size_t>(y) * 4 + x) * 3;
            out_rgb[dst + 0] = clamp_u8(static_cast<std::int32_t>(br[s]) + delta);
            out_rgb[dst + 1] = clamp_u8(static_cast<std::int32_t>(bg[s]) + delta);
            out_rgb[dst + 2] = clamp_u8(static_cast<std::int32_t>(bb[s]) + delta);
        }
    }
}

std::uint64_t encode_etc1_alpha_block(const std::array<std::uint8_t, 16>& alpha) noexcept {
    std::uint64_t out = 0;
    for (std::uint32_t x = 0; x < 4; ++x) {
        for (std::uint32_t y = 0; y < 4; ++y) {
            const std::uint8_t a4 = quantize_u8_to_bits(alpha[y * 4 + x], 4);
            const std::uint32_t shift = (x * 4u + y) * 4u;
            out |= static_cast<std::uint64_t>(a4) << shift;
        }
    }
    return out;
}

void decode_etc1_alpha_block(std::uint64_t val, std::array<std::uint8_t, 16>& out_alpha) noexcept {
    for (std::uint32_t x = 0; x < 4; ++x) {
        for (std::uint32_t y = 0; y < 4; ++y) {
            const std::uint32_t shift = (x * 4u + y) * 4u;
            const std::uint8_t a4 = static_cast<std::uint8_t>((val >> shift) & 0x0Fu);
            out_alpha[y * 4 + x] = expand_4_to_8(a4);
        }
    }
}

std::size_t bytes_for_pot_page(std::uint32_t w_pot,
                               std::uint32_t h_pot,
                               pocketxp::pal::PixelFormat fmt) noexcept {
    const std::size_t px_count = static_cast<std::size_t>(w_pot) * h_pot;
    switch (fmt) {
        case pocketxp::pal::PixelFormat::ETC1: return px_count / 2;
        case pocketxp::pal::PixelFormat::ETC1A4: return px_count;
        case pocketxp::pal::PixelFormat::RGBA5551:
        case pocketxp::pal::PixelFormat::RGBA4444: return px_count * 2;
        case pocketxp::pal::PixelFormat::RGBA8888: return px_count * 4;
    }
    return px_count * 4;
}

}  // namespace

std::uint16_t next_pot_pica(std::uint32_t dim) noexcept {
    std::uint32_t p = 8;
    while (p < dim && p < pocketxp::pal::TexPicaHeader::kMaxPageDimension) {
        p <<= 1;
    }
    return static_cast<std::uint16_t>(p);
}

AlphaStats analyze_alpha(const RgbaImage& img) noexcept {
    AlphaStats stats{};
    for (std::size_t i = 3; i < img.rgba.size(); i += 4) {
        const std::uint8_t a = img.rgba[i];
        if (a == 0) {
            ++stats.zero_count;
        } else if (a == 255) {
            ++stats.full_count;
        } else {
            ++stats.mid_count;
        }
    }
    return stats;
}

pocketxp::pal::PixelFormat choose_pixel_format(const AlphaStats& alpha,
                                               TexFormatOption option) noexcept {
    switch (option) {
        case TexFormatOption::Auto:
            return alpha.smooth_alpha() ? pocketxp::pal::PixelFormat::RGBA4444
                                        : pocketxp::pal::PixelFormat::RGBA5551;
        case TexFormatOption::Rgba5551: return pocketxp::pal::PixelFormat::RGBA5551;
        case TexFormatOption::Rgba4444: return pocketxp::pal::PixelFormat::RGBA4444;
        case TexFormatOption::Rgba8888: return pocketxp::pal::PixelFormat::RGBA8888;
        case TexFormatOption::Etc1a4:
            return alpha.has_alpha() ? pocketxp::pal::PixelFormat::ETC1A4
                                     : pocketxp::pal::PixelFormat::ETC1;
    }
    return pocketxp::pal::PixelFormat::RGBA5551;
}

std::vector<std::uint8_t> swizzle_pica_8x8(const std::uint8_t* rgba,
                                           std::uint32_t width_pot,
                                           std::uint32_t height_pot,
                                           pocketxp::pal::PixelFormat format) {
    const std::size_t out_size = bytes_for_pot_page(width_pot, height_pot, format);
    std::vector<std::uint8_t> out(out_size, 0);
    if (rgba == nullptr || width_pot < 8 || height_pot < 8 ||
        (width_pot % 8) != 0 || (height_pot % 8) != 0) {
        return out;
    }

    const std::uint32_t tiles_x = width_pot / 8;
    const std::uint32_t tiles_y = height_pot / 8;

    if (format == pocketxp::pal::PixelFormat::ETC1 ||
        format == pocketxp::pal::PixelFormat::ETC1A4) {
        const bool with_alpha = (format == pocketxp::pal::PixelFormat::ETC1A4);
        const std::size_t block_stride = with_alpha ? 16 : 8;
        std::size_t dst_off = 0;

        std::array<std::uint8_t, 16 * 3> rgb{};
        std::array<std::uint8_t, 16> alpha{};

        for (std::uint32_t ty = 0; ty < tiles_y; ++ty) {
            for (std::uint32_t tx = 0; tx < tiles_x; ++tx) {
                for (std::uint32_t sub = 0; sub < 4; ++sub) {
                    const std::uint32_t bx = tx * 8 + (sub & 1u) * 4;
                    const std::uint32_t by = ty * 8 + ((sub >> 1) & 1u) * 4;
                    for (std::uint32_t y = 0; y < 4; ++y) {
                        for (std::uint32_t x = 0; x < 4; ++x) {
                            const std::size_t src =
                                (static_cast<std::size_t>(by + y) * width_pot + (bx + x)) * 4;
                            const std::size_t bi = static_cast<std::size_t>(y) * 4 + x;
                            rgb[bi * 3 + 0] = rgba[src + 0];
                            rgb[bi * 3 + 1] = rgba[src + 1];
                            rgb[bi * 3 + 2] = rgba[src + 2];
                            alpha[bi] = rgba[src + 3];
                        }
                    }

                    if (with_alpha) {
                        const std::uint64_t a_blk = encode_etc1_alpha_block(alpha);
                        write_u64_le(out.data() + dst_off, a_blk);
                        std::uint64_t c_blk = 0;
                        if (a_blk == 0) {
                            // All 16 pixels are fully transparent (quantized 4-bit
                            // alpha == 0): skip the search and emit a solid color
                            // block from the average hidden RGB (zero when the
                            // hidden RGB is already zero).
                            std::uint32_t sr = 0, sg = 0, sb = 0;
                            for (std::size_t i = 0; i < 16; ++i) {
                                sr += rgb[i * 3 + 0];
                                sg += rgb[i * 3 + 1];
                                sb += rgb[i * 3 + 2];
                            }
                            c_blk = encode_etc1_solid_color_block(
                                static_cast<std::uint8_t>((sr + 8) >> 4),
                                static_cast<std::uint8_t>((sg + 8) >> 4),
                                static_cast<std::uint8_t>((sb + 8) >> 4));
                        } else {
                            c_blk = encode_etc1_color_block(rgb);
                        }
                        write_u64_le(out.data() + dst_off + 8, c_blk);
                    } else {
                        const std::uint64_t c_blk = encode_etc1_color_block(rgb);
                        write_u64_le(out.data() + dst_off, c_blk);
                    }
                    dst_off += block_stride;
                }
            }
        }
        return out;
    }

    std::size_t tile_idx = 0;
    for (std::uint32_t ty = 0; ty < tiles_y; ++ty) {
        for (std::uint32_t tx = 0; tx < tiles_x; ++tx, ++tile_idx) {
            const std::size_t tile_base = tile_idx * 64;
            for (std::uint32_t dy = 0; dy < 8; ++dy) {
                const std::uint32_t sy = ty * 8 + dy;
                for (std::uint32_t dx = 0; dx < 8; ++dx) {
                    const std::uint32_t sx = tx * 8 + dx;
                    const std::uint8_t* src =
                        rgba + (static_cast<std::size_t>(sy) * width_pot + sx) * 4;
                    const std::size_t m = tile_base + morton_8x8(dx, dy);

                    if (format == pocketxp::pal::PixelFormat::RGBA8888) {
                        write_u32_le(out.data() + m * 4, pack_rgba8888_pica(src));
                    } else if (format == pocketxp::pal::PixelFormat::RGBA5551) {
                        write_u16_le(out.data() + m * 2, pack_rgba5551(src));
                    } else {
                        write_u16_le(out.data() + m * 2, pack_rgba4444(src));
                    }
                }
            }
        }
    }
    return out;
}

std::vector<std::uint8_t> deswizzle_pica_8x8(const std::uint8_t* swizzled,
                                             std::uint32_t width_pot,
                                             std::uint32_t height_pot,
                                             pocketxp::pal::PixelFormat format) {
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width_pot) * height_pot * 4, 0);
    if (swizzled == nullptr || width_pot < 8 || height_pot < 8 ||
        (width_pot % 8) != 0 || (height_pot % 8) != 0) {
        return rgba;
    }

    const std::uint32_t tiles_x = width_pot / 8;
    const std::uint32_t tiles_y = height_pot / 8;

    if (format == pocketxp::pal::PixelFormat::ETC1 ||
        format == pocketxp::pal::PixelFormat::ETC1A4) {
        const bool with_alpha = (format == pocketxp::pal::PixelFormat::ETC1A4);
        const std::size_t block_stride = with_alpha ? 16 : 8;
        std::size_t src_off = 0;

        std::array<std::uint8_t, 16 * 3> rgb{};
        std::array<std::uint8_t, 16> alpha{};
        alpha.fill(255);

        for (std::uint32_t ty = 0; ty < tiles_y; ++ty) {
            for (std::uint32_t tx = 0; tx < tiles_x; ++tx) {
                for (std::uint32_t sub = 0; sub < 4; ++sub) {
                    if (with_alpha) {
                        decode_etc1_alpha_block(read_u64_le(swizzled + src_off), alpha);
                        decode_etc1_color_block(read_u64_le(swizzled + src_off + 8), rgb);
                    } else {
                        alpha.fill(255);
                        decode_etc1_color_block(read_u64_le(swizzled + src_off), rgb);
                    }
                    src_off += block_stride;

                    const std::uint32_t bx = tx * 8 + (sub & 1u) * 4;
                    const std::uint32_t by = ty * 8 + ((sub >> 1) & 1u) * 4;
                    for (std::uint32_t y = 0; y < 4; ++y) {
                        for (std::uint32_t x = 0; x < 4; ++x) {
                            const std::size_t bi = static_cast<std::size_t>(y) * 4 + x;
                            std::uint8_t* dst =
                                rgba.data() +
                                (static_cast<std::size_t>(by + y) * width_pot + (bx + x)) * 4;
                            dst[0] = rgb[bi * 3 + 0];
                            dst[1] = rgb[bi * 3 + 1];
                            dst[2] = rgb[bi * 3 + 2];
                            dst[3] = alpha[bi];
                        }
                    }
                }
            }
        }
        return rgba;
    }

    std::size_t tile_idx = 0;
    for (std::uint32_t ty = 0; ty < tiles_y; ++ty) {
        for (std::uint32_t tx = 0; tx < tiles_x; ++tx, ++tile_idx) {
            const std::size_t tile_base = tile_idx * 64;
            for (std::uint32_t dy = 0; dy < 8; ++dy) {
                const std::uint32_t sy = ty * 8 + dy;
                for (std::uint32_t dx = 0; dx < 8; ++dx) {
                    const std::uint32_t sx = tx * 8 + dx;
                    std::uint8_t* dst =
                        rgba.data() + (static_cast<std::size_t>(sy) * width_pot + sx) * 4;
                    const std::size_t m = tile_base + morton_8x8(dx, dy);

                    if (format == pocketxp::pal::PixelFormat::RGBA8888) {
                        const std::uint32_t px = read_u32_le(swizzled + m * 4);
                        dst[0] = static_cast<std::uint8_t>((px >> 24) & 0xFFu);
                        dst[1] = static_cast<std::uint8_t>((px >> 16) & 0xFFu);
                        dst[2] = static_cast<std::uint8_t>((px >> 8) & 0xFFu);
                        dst[3] = static_cast<std::uint8_t>(px & 0xFFu);
                    } else if (format == pocketxp::pal::PixelFormat::RGBA5551) {
                        const std::uint16_t px = read_u16_le(swizzled + m * 2);
                        dst[0] = expand_5_to_8(static_cast<std::uint8_t>((px >> 11) & 0x1Fu));
                        dst[1] = expand_5_to_8(static_cast<std::uint8_t>((px >> 6) & 0x1Fu));
                        dst[2] = expand_5_to_8(static_cast<std::uint8_t>((px >> 1) & 0x1Fu));
                        dst[3] = (px & 1u) ? 255 : 0;
                    } else {
                        const std::uint16_t px = read_u16_le(swizzled + m * 2);
                        dst[0] = expand_4_to_8(static_cast<std::uint8_t>((px >> 12) & 0x0Fu));
                        dst[1] = expand_4_to_8(static_cast<std::uint8_t>((px >> 8) & 0x0Fu));
                        dst[2] = expand_4_to_8(static_cast<std::uint8_t>((px >> 4) & 0x0Fu));
                        dst[3] = expand_4_to_8(static_cast<std::uint8_t>(px & 0x0Fu));
                    }
                }
            }
        }
    }
    return rgba;
}

bool pack_texture_pica(const RgbaImage& img,
                       TexFormatOption format_opt,
                       TexPackResult& out,
                       std::string* out_error) {
    out = {};
    if (img.width == 0 || img.height == 0 || img.rgba.size() !=
        static_cast<std::size_t>(img.width) * img.height * 4) {
        if (out_error) {
            *out_error = "invalid source RGBA image buffer";
        }
        return false;
    }
    if (img.width > 65535u || img.height > 65535u) {
        if (out_error) {
            *out_error = "image dimensions exceed uint16 TEX_PICA limit (65535)";
        }
        return false;
    }

    constexpr std::uint32_t kStride = pocketxp::pal::TexPicaHeader::kMaxPageDimension;
    const std::uint16_t page_cols = static_cast<std::uint16_t>((img.width + kStride - 1) / kStride);
    const std::uint16_t page_rows = static_cast<std::uint16_t>((img.height + kStride - 1) / kStride);
    const std::uint32_t page_count32 =
        static_cast<std::uint32_t>(page_cols) * static_cast<std::uint32_t>(page_rows);
    if (page_count32 == 0 || page_count32 > 65535u) {
        if (out_error) {
            *out_error = "texture page count exceeds uint16 limit";
        }
        return false;
    }

    out.alpha = analyze_alpha(img);
    const pocketxp::pal::PixelFormat fmt = choose_pixel_format(out.alpha, format_opt);

    std::uint8_t hdr_flags = kTexFlagRowOrderTopToBottom;
    std::uint16_t asset_flags = kAssetFlagTexTopToBottom;
    if (out.alpha.has_alpha()) {
        hdr_flags |= kTexFlagHasAlpha;
        asset_flags |= kAssetFlagTexHasAlpha;
    }
    if (out.alpha.smooth_alpha()) {
        hdr_flags |= kTexFlagSmoothAlpha;
        asset_flags |= kAssetFlagTexSmoothAlpha;
    }
    if (page_count32 > 1) {
        hdr_flags |= kTexFlagPaginated;
        asset_flags |= kAssetFlagTexPaginated;
    }

    out.header.orig_width = static_cast<std::uint16_t>(img.width);
    out.header.orig_height = static_cast<std::uint16_t>(img.height);
    out.header.page_count = static_cast<std::uint16_t>(page_count32);
    out.header.page_cols = page_cols;
    out.header.page_rows = page_rows;
    out.header.page_stride_x = static_cast<std::uint16_t>(kStride);
    out.header.page_stride_y = static_cast<std::uint16_t>(kStride);
    out.header.pixel_format = fmt;
    out.header.flags = hdr_flags;
    out.asset_flags = asset_flags;

    std::size_t total_payload_size = kTexPicaHeaderSize;
    out.pages.reserve(page_count32);
    for (std::uint16_t row = 0; row < page_rows; ++row) {
        const std::uint32_t y0 = static_cast<std::uint32_t>(row) * kStride;
        const std::uint16_t logical_h = static_cast<std::uint16_t>(std::min(kStride, img.height - y0));
        const std::uint16_t h_pot = next_pot_pica(logical_h);
        for (std::uint16_t col = 0; col < page_cols; ++col) {
            const std::uint32_t x0 = static_cast<std::uint32_t>(col) * kStride;
            const std::uint16_t logical_w =
                static_cast<std::uint16_t>(std::min(kStride, img.width - x0));
            const std::uint16_t w_pot = next_pot_pica(logical_w);
            const std::uint32_t byte_size =
                static_cast<std::uint32_t>(bytes_for_pot_page(w_pot, h_pot, fmt));
            out.pages.push_back({w_pot, h_pot, logical_w, logical_h, byte_size});
            total_payload_size += kTexPageDescSize + byte_size;
        }
    }

    out.payload.resize(total_payload_size, 0);
    write_u16_le(out.payload.data() + 0x00, out.header.orig_width);
    write_u16_le(out.payload.data() + 0x02, out.header.orig_height);
    write_u16_le(out.payload.data() + 0x04, out.header.page_count);
    write_u16_le(out.payload.data() + 0x06, out.header.page_cols);
    write_u16_le(out.payload.data() + 0x08, out.header.page_rows);
    write_u16_le(out.payload.data() + 0x0A, out.header.page_stride_x);
    write_u16_le(out.payload.data() + 0x0C, out.header.page_stride_y);
    out.payload[0x0E] = static_cast<std::uint8_t>(out.header.pixel_format);
    out.payload[0x0F] = out.header.flags;

    std::size_t off = kTexPicaHeaderSize;
    std::vector<std::uint8_t> page_rgba;
    std::size_t page_idx = 0;
    for (std::uint16_t row = 0; row < page_rows; ++row) {
        const std::uint32_t y0 = static_cast<std::uint32_t>(row) * kStride;
        for (std::uint16_t col = 0; col < page_cols; ++col, ++page_idx) {
            const std::uint32_t x0 = static_cast<std::uint32_t>(col) * kStride;
            const auto& desc = out.pages[page_idx];

            // Extract logical page and clamp-pad edges to POT dimensions to avoid filter seams.
            page_rgba.resize(static_cast<std::size_t>(desc.page_w_pot) * desc.page_h_pot * 4);
            for (std::uint32_t py = 0; py < desc.page_h_pot; ++py) {
                const std::uint32_t src_y = y0 + std::min<std::uint32_t>(py, desc.logical_h - 1);
                const std::uint8_t* src_row =
                    img.rgba.data() + static_cast<std::size_t>(src_y) * img.width * 4;
                std::uint8_t* dst_row =
                    page_rgba.data() + static_cast<std::size_t>(py) * desc.page_w_pot * 4;

                const std::size_t copy_bytes = static_cast<std::size_t>(desc.logical_w) * 4;
                std::memcpy(dst_row, src_row + static_cast<std::size_t>(x0) * 4, copy_bytes);

                if (desc.page_w_pot > desc.logical_w) {
                    const std::uint8_t* edge = dst_row + static_cast<std::size_t>(desc.logical_w - 1) * 4;
                    for (std::uint32_t px = desc.logical_w; px < desc.page_w_pot; ++px) {
                        std::memcpy(dst_row + static_cast<std::size_t>(px) * 4, edge, 4);
                    }
                }
            }

            const std::vector<std::uint8_t> swizzled =
                swizzle_pica_8x8(page_rgba.data(), desc.page_w_pot, desc.page_h_pot, fmt);

            write_u16_le(out.payload.data() + off + 0x00, desc.page_w_pot);
            write_u16_le(out.payload.data() + off + 0x02, desc.page_h_pot);
            write_u16_le(out.payload.data() + off + 0x04, desc.logical_w);
            write_u16_le(out.payload.data() + off + 0x06, desc.logical_h);
            write_u32_le(out.payload.data() + off + 0x08, desc.byte_size);
            off += kTexPageDescSize;

            std::memcpy(out.payload.data() + off, swizzled.data(), desc.byte_size);
            off += desc.byte_size;
        }
    }

    return true;
}

bool parse_tex_pica_payload(const std::uint8_t* data,
                            std::size_t size,
                            pocketxp::pal::TexPicaHeader& out_header,
                            std::vector<ParsedTexPage>& out_pages,
                            std::string* out_error) {
    out_header = {};
    out_pages.clear();
    if (data == nullptr || size < kTexPicaHeaderSize) {
        if (out_error) {
            *out_error = "TEX_PICA payload truncated before header";
        }
        return false;
    }

    pocketxp::pal::TexPicaHeader h{};
    h.orig_width = read_u16_le(data + 0x00);
    h.orig_height = read_u16_le(data + 0x02);
    h.page_count = read_u16_le(data + 0x04);
    h.page_cols = read_u16_le(data + 0x06);
    h.page_rows = read_u16_le(data + 0x08);
    h.page_stride_x = read_u16_le(data + 0x0A);
    h.page_stride_y = read_u16_le(data + 0x0C);
    const std::uint8_t fmt_raw = data[0x0E];
    h.flags = data[0x0F];

    if (fmt_raw > static_cast<std::uint8_t>(pocketxp::pal::PixelFormat::RGBA8888)) {
        if (out_error) {
            *out_error = "TEX_PICA invalid pixel format";
        }
        return false;
    }
    h.pixel_format = static_cast<pocketxp::pal::PixelFormat>(fmt_raw);

    if (h.page_count == 0 ||
        static_cast<std::uint32_t>(h.page_cols) * h.page_rows != h.page_count) {
        if (out_error) {
            *out_error = "TEX_PICA page grid mismatch";
        }
        return false;
    }

    std::size_t off = kTexPicaHeaderSize;
    out_pages.reserve(h.page_count);
    for (std::uint16_t i = 0; i < h.page_count; ++i) {
        if (size - off < kTexPageDescSize) {
            if (out_error) {
                *out_error = "TEX_PICA truncated page descriptor";
            }
            return false;
        }
        ParsedTexPage page{};
        page.desc.page_w_pot = read_u16_le(data + off + 0x00);
        page.desc.page_h_pot = read_u16_le(data + off + 0x02);
        page.desc.logical_w = read_u16_le(data + off + 0x04);
        page.desc.logical_h = read_u16_le(data + off + 0x06);
        page.desc.byte_size = read_u32_le(data + off + 0x08);
        off += kTexPageDescSize;
        if (page.desc.byte_size > size - off) {
            if (out_error) {
                *out_error = "TEX_PICA truncated page texels";
            }
            return false;
        }
        page.data_offset = off;
        off += page.desc.byte_size;
        out_pages.push_back(page);
    }

    out_header = h;
    return true;
}

}  // namespace pxp_pack
