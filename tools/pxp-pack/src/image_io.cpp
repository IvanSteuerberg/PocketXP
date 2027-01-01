// SPDX-License-Identifier: MIT
#include "image_io.hpp"

#include <algorithm>
#include <array>
#include <csetjmp>
#include <cstring>
#include <limits>

#include <png.h>

#include "common.hpp"

namespace pxp_pack {
namespace {

constexpr std::uint64_t kMaxImagePixels = 128ULL * 1024ULL * 1024ULL;  // safety guard (512 MB RGBA)

struct PngMemoryReader {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;
};

void png_read_from_memory(png_structp png_ptr, png_bytep out, png_size_t count) {
    auto* reader = static_cast<PngMemoryReader*>(png_get_io_ptr(png_ptr));
    if (reader == nullptr || count > reader->size - reader->pos) {
        png_error(png_ptr, "unexpected end of PNG buffer");
        return;
    }
    std::memcpy(out, reader->data + reader->pos, count);
    reader->pos += count;
}

void png_silent_warning(png_structp /*png_ptr*/, png_const_charp /*msg*/) {}

void png_error_capture(png_structp png_ptr, png_const_charp msg) {
    auto* err = static_cast<std::string*>(png_get_error_ptr(png_ptr));
    if (err != nullptr && msg != nullptr) {
        *err = msg;
    }
    png_longjmp(png_ptr, 1);
}

std::uint32_t trailing_zero_count(std::uint32_t mask) noexcept {
    if (mask == 0) {
        return 0;
    }
    std::uint32_t tz = 0;
    while ((mask & 1u) == 0) {
        mask >>= 1;
        ++tz;
    }
    return tz;
}

std::uint8_t extract_masked_channel(std::uint32_t pixel, std::uint32_t mask) noexcept {
    if (mask == 0) {
        return 255;
    }
    const std::uint32_t shift = trailing_zero_count(mask);
    const std::uint32_t max_val = mask >> shift;
    const std::uint32_t val = (pixel & mask) >> shift;
    if (max_val == 0) {
        return 0;
    }
    return static_cast<std::uint8_t>((val * 255u + max_val / 2u) / max_val);
}

bool read_gif_subblocks(const std::uint8_t* data,
                        std::size_t size,
                        std::size_t& pos,
                        std::vector<std::uint8_t>& out) {
    out.clear();
    while (pos < size) {
        const std::uint8_t len = data[pos++];
        if (len == 0) {
            return true;
        }
        if (len > size - pos) {
            return false;
        }
        out.insert(out.end(), data + pos, data + pos + len);
        pos += len;
    }
    return false;
}

bool skip_gif_subblocks(const std::uint8_t* data, std::size_t size, std::size_t& pos) {
    while (pos < size) {
        const std::uint8_t len = data[pos++];
        if (len == 0) {
            return true;
        }
        if (len > size - pos) {
            return false;
        }
        pos += len;
    }
    return false;
}

struct GifBitReader {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::size_t byte_pos = 0;
    std::uint32_t bit_buf = 0;
    int bit_count = 0;

    bool read_code(int code_size, std::uint32_t& out_code) noexcept {
        while (bit_count < code_size) {
            if (byte_pos >= size) {
                return false;
            }
            bit_buf |= static_cast<std::uint32_t>(data[byte_pos++]) << bit_count;
            bit_count += 8;
        }
        const std::uint32_t mask = (1u << code_size) - 1u;
        out_code = bit_buf & mask;
        bit_buf >>= code_size;
        bit_count -= code_size;
        return true;
    }
};

}  // namespace

bool decode_png_memory(const std::uint8_t* data,
                       std::size_t size,
                       RgbaImage& out,
                       std::string* out_error) {
    out = {};
    if (data == nullptr || size < 8 || png_sig_cmp(data, 0, 8) != 0) {
        if (out_error) {
            *out_error = "invalid PNG signature";
        }
        return false;
    }

    std::string libpng_err;
    png_structp png_ptr = png_create_read_struct(
        PNG_LIBPNG_VER_STRING, &libpng_err, png_error_capture, png_silent_warning);
    if (png_ptr == nullptr) {
        if (out_error) {
            *out_error = "png_create_read_struct failed";
        }
        return false;
    }
    png_infop info_ptr = png_create_info_struct(png_ptr);
    if (info_ptr == nullptr) {
        png_destroy_read_struct(&png_ptr, nullptr, nullptr);
        if (out_error) {
            *out_error = "png_create_info_struct failed";
        }
        return false;
    }

    std::vector<png_bytep> row_ptrs;
    if (setjmp(png_jmpbuf(png_ptr)) != 0) {
        png_destroy_read_struct(&png_ptr, &info_ptr, nullptr);
        out = {};
        if (out_error) {
            *out_error = libpng_err.empty() ? "libpng decode error" : libpng_err;
        }
        return false;
    }

    PngMemoryReader reader{data, size, 0};
    png_set_read_fn(png_ptr, &reader, png_read_from_memory);
    png_read_info(png_ptr, info_ptr);

    const png_uint_32 width = png_get_image_width(png_ptr, info_ptr);
    const png_uint_32 height = png_get_image_height(png_ptr, info_ptr);
    const png_byte color_type = png_get_color_type(png_ptr, info_ptr);
    const png_byte bit_depth = png_get_bit_depth(png_ptr, info_ptr);

    if (width == 0 || height == 0 ||
        static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) > kMaxImagePixels) {
        png_destroy_read_struct(&png_ptr, &info_ptr, nullptr);
        if (out_error) {
            *out_error = "PNG dimensions out of supported bounds";
        }
        return false;
    }

    if (bit_depth == 16) {
        png_set_strip_16(png_ptr);
    }
    if (color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(png_ptr);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) {
        png_set_expand_gray_1_2_4_to_8(png_ptr);
    }
    if (png_get_valid(png_ptr, info_ptr, PNG_INFO_tRNS) != 0) {
        png_set_tRNS_to_alpha(png_ptr);
    }
    if (color_type == PNG_COLOR_TYPE_RGB || color_type == PNG_COLOR_TYPE_GRAY ||
        color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_filler(png_ptr, 0xFF, PNG_FILLER_AFTER);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(png_ptr);
    }
    png_set_interlace_handling(png_ptr);
    png_read_update_info(png_ptr, info_ptr);

    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4;
    out.width = static_cast<std::uint32_t>(width);
    out.height = static_cast<std::uint32_t>(height);
    out.rgba.resize(row_bytes * static_cast<std::size_t>(height));

    row_ptrs.resize(height);
    for (png_uint_32 y = 0; y < height; ++y) {
        row_ptrs[y] = out.rgba.data() + static_cast<std::size_t>(y) * row_bytes;
    }

    png_read_image(png_ptr, row_ptrs.data());
    png_read_end(png_ptr, nullptr);
    png_destroy_read_struct(&png_ptr, &info_ptr, nullptr);
    return true;
}

bool decode_bmp_memory(const std::uint8_t* data,
                       std::size_t size,
                       RgbaImage& out,
                       std::string* out_error) {
    out = {};
    if (data == nullptr || size < 54 || data[0] != 'B' || data[1] != 'M') {
        if (out_error) {
            *out_error = "invalid BMP header";
        }
        return false;
    }

    const std::uint32_t pixel_offset = read_u32_le(data + 10);
    const std::uint32_t dib_size = read_u32_le(data + 14);
    if (dib_size < 40 || dib_size > size - 14) {
        if (out_error) {
            *out_error = "unsupported BMP DIB header";
        }
        return false;
    }

    const std::int32_t raw_w = static_cast<std::int32_t>(read_u32_le(data + 18));
    const std::int32_t raw_h = static_cast<std::int32_t>(read_u32_le(data + 22));
    const std::uint16_t planes = read_u16_le(data + 26);
    const std::uint16_t bpp = read_u16_le(data + 28);
    const std::uint32_t compression = read_u32_le(data + 30);
    const std::uint32_t colors_used = read_u32_le(data + 46);

    if (raw_w <= 0 || raw_h == 0 || planes != 1) {
        if (out_error) {
            *out_error = "invalid BMP geometry";
        }
        return false;
    }
    const bool top_down = raw_h < 0;
    const std::uint32_t width = static_cast<std::uint32_t>(raw_w);
    const std::uint64_t abs_h64 =
        top_down ? static_cast<std::uint64_t>(-static_cast<std::int64_t>(raw_h))
                 : static_cast<std::uint64_t>(raw_h);
    if (abs_h64 > std::numeric_limits<std::uint32_t>::max() ||
        static_cast<std::uint64_t>(width) * abs_h64 > kMaxImagePixels) {
        if (out_error) {
            *out_error = "BMP dimensions out of bounds";
        }
        return false;
    }
    const std::uint32_t height = static_cast<std::uint32_t>(abs_h64);

    if (compression != 0 && compression != 3) {
        if (out_error) {
            *out_error = "unsupported BMP compression (only BI_RGB/BI_BITFIELDS)";
        }
        return false;
    }
    if (bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) {
        if (out_error) {
            *out_error = "unsupported BMP bit depth";
        }
        return false;
    }

    std::uint32_t r_mask = 0x00FF0000u;
    std::uint32_t g_mask = 0x0000FF00u;
    std::uint32_t b_mask = 0x000000FFu;
    std::uint32_t a_mask = 0x00000000u;
    if (bpp == 16 && compression == 0) {
        r_mask = 0x7C00u;
        g_mask = 0x03E0u;
        b_mask = 0x001Fu;
        a_mask = 0x0000u;
    }
    if (compression == 3) {
        if (size < 14 + 52) {
            if (out_error) {
                *out_error = "truncated BMP bitfield masks";
            }
            return false;
        }
        r_mask = read_u32_le(data + 54);
        g_mask = read_u32_le(data + 58);
        b_mask = read_u32_le(data + 62);
        if (dib_size >= 56 && size >= 14 + 56) {
            a_mask = read_u32_le(data + 66);
        }
    }

    std::vector<std::array<std::uint8_t, 4>> palette;
    if (bpp == 8) {
        const std::size_t pal_off = 14 + dib_size;
        const std::uint32_t pal_count = (colors_used == 0) ? 256u : std::min<std::uint32_t>(colors_used, 256u);
        if (pal_off + static_cast<std::size_t>(pal_count) * 4 > size) {
            if (out_error) {
                *out_error = "truncated BMP palette";
            }
            return false;
        }
        palette.resize(256, {0, 0, 0, 255});
        for (std::uint32_t i = 0; i < pal_count; ++i) {
            const std::uint8_t* p = data + pal_off + i * 4;
            palette[i] = {p[2], p[1], p[0], 255};
        }
    }

    const std::uint64_t row_bits = static_cast<std::uint64_t>(width) * bpp;
    const std::size_t src_stride = static_cast<std::size_t>(((row_bits + 31ULL) / 32ULL) * 4ULL);
    if (pixel_offset > size || src_stride > (size - pixel_offset) / height) {
        if (out_error) {
            *out_error = "truncated BMP pixel data";
        }
        return false;
    }

    out.width = width;
    out.height = height;
    out.rgba.resize(static_cast<std::size_t>(width) * height * 4);

    bool any_nonzero_alpha = false;
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint32_t src_y = top_down ? y : (height - 1 - y);
        const std::uint8_t* src_row = data + pixel_offset + static_cast<std::size_t>(src_y) * src_stride;
        std::uint8_t* dst_row = out.rgba.data() + static_cast<std::size_t>(y) * width * 4;

        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint8_t r = 0, g = 0, b = 0, a = 255;
            if (bpp == 8) {
                const auto& c = palette[src_row[x]];
                r = c[0];
                g = c[1];
                b = c[2];
                a = c[3];
            } else if (bpp == 16) {
                const std::uint32_t px = read_u16_le(src_row + x * 2);
                r = extract_masked_channel(px, r_mask);
                g = extract_masked_channel(px, g_mask);
                b = extract_masked_channel(px, b_mask);
                a = (a_mask != 0) ? extract_masked_channel(px, a_mask) : 255;
            } else if (bpp == 24) {
                b = src_row[x * 3 + 0];
                g = src_row[x * 3 + 1];
                r = src_row[x * 3 + 2];
                a = 255;
            } else {
                const std::uint32_t px = read_u32_le(src_row + x * 4);
                if (compression == 3) {
                    r = extract_masked_channel(px, r_mask);
                    g = extract_masked_channel(px, g_mask);
                    b = extract_masked_channel(px, b_mask);
                    a = (a_mask != 0) ? extract_masked_channel(px, a_mask) : 255;
                } else {
                    b = src_row[x * 4 + 0];
                    g = src_row[x * 4 + 1];
                    r = src_row[x * 4 + 2];
                    a = src_row[x * 4 + 3];
                    if (a != 0) {
                        any_nonzero_alpha = true;
                    }
                }
            }
            dst_row[x * 4 + 0] = r;
            dst_row[x * 4 + 1] = g;
            dst_row[x * 4 + 2] = b;
            dst_row[x * 4 + 3] = a;
        }
    }

    // Standard 32-bit BI_RGB BMPs commonly leave the X byte as 0 for opaque images.
    if (bpp == 32 && compression == 0 && !any_nonzero_alpha) {
        for (std::size_t i = 3; i < out.rgba.size(); i += 4) {
            out.rgba[i] = 255;
        }
    }
    return true;
}

bool decode_gif_memory(const std::uint8_t* data,
                       std::size_t size,
                       RgbaImage& out,
                       std::string* out_error) {
    out = {};
    if (data == nullptr || size < 14 ||
        (std::memcmp(data, "GIF87a", 6) != 0 && std::memcmp(data, "GIF89a", 6) != 0)) {
        if (out_error) {
            *out_error = "invalid GIF header";
        }
        return false;
    }

    const std::uint16_t screen_w = read_u16_le(data + 6);
    const std::uint16_t screen_h = read_u16_le(data + 8);
    const std::uint8_t lsd_packed = data[10];
    if (screen_w == 0 || screen_h == 0 ||
        static_cast<std::uint64_t>(screen_w) * static_cast<std::uint64_t>(screen_h) > kMaxImagePixels) {
        if (out_error) {
            *out_error = "invalid GIF dimensions";
        }
        return false;
    }

    std::size_t pos = 13;
    std::vector<std::array<std::uint8_t, 3>> gct;
    if ((lsd_packed & 0x80u) != 0) {
        const std::size_t gct_count = std::size_t{1} << ((lsd_packed & 0x07u) + 1);
        if (gct_count * 3 > size - pos) {
            if (out_error) {
                *out_error = "truncated GIF global color table";
            }
            return false;
        }
        gct.resize(gct_count);
        for (std::size_t i = 0; i < gct_count; ++i) {
            gct[i] = {data[pos + i * 3], data[pos + i * 3 + 1], data[pos + i * 3 + 2]};
        }
        pos += gct_count * 3;
    }

    bool has_transparency = false;
    std::uint8_t trans_index = 0;

    while (pos < size) {
        const std::uint8_t introducer = data[pos++];
        if (introducer == 0x3B) {
            break;
        }
        if (introducer == 0x21) {
            if (pos >= size) {
                break;
            }
            const std::uint8_t label = data[pos++];
            if (label == 0xF9) {
                std::vector<std::uint8_t> ext;
                if (!read_gif_subblocks(data, size, pos, ext)) {
                    if (out_error) {
                        *out_error = "truncated GIF graphics control extension";
                    }
                    return false;
                }
                if (ext.size() >= 4) {
                    has_transparency = (ext[0] & 0x01u) != 0;
                    trans_index = ext[3];
                }
            } else {
                if (!skip_gif_subblocks(data, size, pos)) {
                    if (out_error) {
                        *out_error = "truncated GIF extension block";
                    }
                    return false;
                }
            }
            continue;
        }
        if (introducer != 0x2C) {
            if (out_error) {
                *out_error = "unexpected GIF block marker";
            }
            return false;
        }

        if (size - pos < 10) {
            if (out_error) {
                *out_error = "truncated GIF image descriptor";
            }
            return false;
        }
        const std::uint16_t left = read_u16_le(data + pos);
        const std::uint16_t top = read_u16_le(data + pos + 2);
        const std::uint16_t img_w = read_u16_le(data + pos + 4);
        const std::uint16_t img_h = read_u16_le(data + pos + 6);
        const std::uint8_t img_packed = data[pos + 8];
        pos += 9;

        const std::vector<std::array<std::uint8_t, 3>>* active_ct = &gct;
        std::vector<std::array<std::uint8_t, 3>> lct;
        if ((img_packed & 0x80u) != 0) {
            const std::size_t lct_count = std::size_t{1} << ((img_packed & 0x07u) + 1);
            if (lct_count * 3 > size - pos) {
                if (out_error) {
                    *out_error = "truncated GIF local color table";
                }
                return false;
            }
            lct.resize(lct_count);
            for (std::size_t i = 0; i < lct_count; ++i) {
                lct[i] = {data[pos + i * 3], data[pos + i * 3 + 1], data[pos + i * 3 + 2]};
            }
            pos += lct_count * 3;
            active_ct = &lct;
        }
        if (active_ct->empty()) {
            if (out_error) {
                *out_error = "GIF image has no color table";
            }
            return false;
        }
        if (pos >= size) {
            if (out_error) {
                *out_error = "truncated GIF LZW minimum code size";
            }
            return false;
        }

        const int min_code_size = static_cast<int>(data[pos++]);
        if (min_code_size < 1 || min_code_size > 8) {
            if (out_error) {
                *out_error = "invalid GIF LZW minimum code size";
            }
            return false;
        }

        std::vector<std::uint8_t> compressed;
        if (!read_gif_subblocks(data, size, pos, compressed)) {
            if (out_error) {
                *out_error = "truncated GIF image data";
            }
            return false;
        }

        const std::size_t pixel_count = static_cast<std::size_t>(img_w) * img_h;
        std::vector<std::uint8_t> indices;
        indices.reserve(pixel_count);

        const std::uint32_t clear_code = 1u << min_code_size;
        const std::uint32_t eoi_code = clear_code + 1u;
        int code_size = min_code_size + 1;
        std::uint32_t next_code = eoi_code + 1u;

        std::array<std::int16_t, 4096> prefix{};
        std::array<std::uint8_t, 4096> suffix{};
        prefix.fill(-1);
        for (std::uint32_t i = 0; i < clear_code; ++i) {
            suffix[i] = static_cast<std::uint8_t>(i);
        }

        std::vector<std::uint8_t> stack;
        stack.reserve(4096);

        GifBitReader br{compressed.data(), compressed.size(), 0, 0, 0};
        std::int32_t prev_code = -1;
        std::uint8_t first_byte = 0;

        std::uint32_t code = 0;
        while (indices.size() < pixel_count && br.read_code(code_size, code)) {
            if (code == clear_code) {
                code_size = min_code_size + 1;
                next_code = eoi_code + 1u;
                prev_code = -1;
                continue;
            }
            if (code == eoi_code) {
                break;
            }

            stack.clear();
            std::uint32_t cur = code;
            if (prev_code < 0) {
                if (code >= clear_code) {
                    if (out_error) {
                        *out_error = "invalid initial GIF LZW code";
                    }
                    return false;
                }
                first_byte = static_cast<std::uint8_t>(code);
                indices.push_back(first_byte);
                prev_code = static_cast<std::int32_t>(code);
                continue;
            }

            if (cur == next_code) {
                stack.push_back(first_byte);
                cur = static_cast<std::uint32_t>(prev_code);
            } else if (cur > next_code) {
                if (out_error) {
                    *out_error = "invalid GIF LZW code stream";
                }
                return false;
            }

            std::size_t guard = 0;
            while (cur >= clear_code) {
                if (cur >= 4096 || ++guard > 4096) {
                    if (out_error) {
                        *out_error = "corrupted GIF LZW dictionary";
                    }
                    return false;
                }
                stack.push_back(suffix[cur]);
                const std::int16_t p = prefix[cur];
                if (p < 0) {
                    if (out_error) {
                        *out_error = "corrupted GIF LZW prefix";
                    }
                    return false;
                }
                cur = static_cast<std::uint32_t>(p);
            }
            first_byte = suffix[cur];
            stack.push_back(first_byte);

            for (auto it = stack.rbegin(); it != stack.rend() && indices.size() < pixel_count; ++it) {
                indices.push_back(*it);
            }

            if (next_code < 4096) {
                prefix[next_code] = static_cast<std::int16_t>(prev_code);
                suffix[next_code] = first_byte;
                ++next_code;
                if (next_code == (1u << code_size) && code_size < 12) {
                    ++code_size;
                }
            }
            prev_code = static_cast<std::int32_t>(code);
        }

        if (indices.size() < pixel_count) {
            indices.resize(pixel_count, 0);
        }

        out.width = screen_w;
        out.height = screen_h;
        out.rgba.assign(static_cast<std::size_t>(screen_w) * screen_h * 4, 0);

        const bool interlaced = (img_packed & 0x40u) != 0;
        auto map_row = [interlaced, img_h](std::uint32_t logical_row) -> std::uint32_t {
            if (!interlaced) {
                return logical_row;
            }
            const std::uint32_t pass_starts[4] = {0, 4, 2, 1};
            const std::uint32_t pass_steps[4] = {8, 8, 4, 2};
            std::uint32_t rem = logical_row;
            for (int p = 0; p < 4; ++p) {
                const std::uint32_t count =
                    (img_h > pass_starts[p])
                        ? ((img_h - 1 - pass_starts[p]) / pass_steps[p] + 1)
                        : 0;
                if (rem < count) {
                    return pass_starts[p] + rem * pass_steps[p];
                }
                rem -= count;
            }
            return logical_row;
        };

        for (std::uint32_t sy = 0; sy < img_h; ++sy) {
            const std::uint32_t dy = static_cast<std::uint32_t>(top) + map_row(sy);
            if (dy >= screen_h) {
                continue;
            }
            for (std::uint32_t sx = 0; sx < img_w; ++sx) {
                const std::uint32_t dx = static_cast<std::uint32_t>(left) + sx;
                if (dx >= screen_w) {
                    continue;
                }
                const std::uint8_t idx = indices[static_cast<std::size_t>(sy) * img_w + sx];
                if (has_transparency && idx == trans_index) {
                    continue;
                }
                if (idx >= active_ct->size()) {
                    continue;
                }
                const auto& c = (*active_ct)[idx];
                std::uint8_t* dst =
                    out.rgba.data() + (static_cast<std::size_t>(dy) * screen_w + dx) * 4;
                dst[0] = c[0];
                dst[1] = c[1];
                dst[2] = c[2];
                dst[3] = 255;
            }
        }
        return true;
    }

    if (out_error) {
        *out_error = "GIF contains no image frame";
    }
    return false;
}

bool decode_image_memory(const std::uint8_t* data,
                         std::size_t size,
                         std::string_view hint_ext,
                         RgbaImage& out,
                         std::string* out_error) {
    if (data == nullptr || size < 6) {
        if (out_error) {
            *out_error = "image buffer too small";
        }
        return false;
    }
    if (size >= 8 && png_sig_cmp(data, 0, 8) == 0) {
        return decode_png_memory(data, size, out, out_error);
    }
    if (data[0] == 'B' && data[1] == 'M') {
        return decode_bmp_memory(data, size, out, out_error);
    }
    if (std::memcmp(data, "GIF87a", 6) == 0 || std::memcmp(data, "GIF89a", 6) == 0) {
        return decode_gif_memory(data, size, out, out_error);
    }

    const std::string ext = to_lower_ascii(hint_ext);
    if (ext == ".png") {
        return decode_png_memory(data, size, out, out_error);
    }
    if (ext == ".bmp") {
        return decode_bmp_memory(data, size, out, out_error);
    }
    if (ext == ".gif") {
        return decode_gif_memory(data, size, out, out_error);
    }
    if (out_error) {
        *out_error = "unrecognized image format";
    }
    return false;
}

}  // namespace pxp_pack
