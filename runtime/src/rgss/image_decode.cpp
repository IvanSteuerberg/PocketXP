// SPDX-License-Identifier: MIT
#include "image_decode.hpp"

#include <png.h>

#include <algorithm>
#include <array>
#include <csetjmp>
#include <cstring>
#include <fstream>
#include <limits>

namespace pocketxp::rgss::image {
namespace {

constexpr std::uint32_t kMaxDimension = 65536;
constexpr std::uint64_t kMaxPixelCount = 64ULL * 1024ULL * 1024ULL;  // 256 MB RGBA guard

void set_error(std::string* error, const char* msg) {
    if (error) {
        *error = msg;
    }
}

std::uint16_t read_u16_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8U);
}

std::uint32_t read_u32_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) | (static_cast<std::uint32_t>(p[3]) << 24U);
}

std::int32_t read_i32_le(const std::uint8_t* p) noexcept {
    std::uint32_t u = read_u32_le(p);
    std::int32_t v = 0;
    std::memcpy(&v, &u, sizeof(v));
    return v;
}

bool dims_valid(std::uint32_t w, std::uint32_t h) noexcept {
    if (w == 0 || h == 0 || w > kMaxDimension || h > kMaxDimension) {
        return false;
    }
    return static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) <= kMaxPixelCount;
}

struct PngMemReader {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::size_t offset = 0;
};

void png_read_from_memory(png_structp png_ptr, png_bytep out_bytes, png_size_t count) {
    auto* reader = static_cast<PngMemReader*>(png_get_io_ptr(png_ptr));
    if (!reader || reader->offset > reader->size || count > reader->size - reader->offset) {
        png_error(png_ptr, "Truncated PNG stream");
        return;
    }
    std::memcpy(out_bytes, reader->data + reader->offset, count);
    reader->offset += count;
}

void png_silent_error(png_structp png_ptr, png_const_charp /*msg*/) {
    longjmp(png_jmpbuf(png_ptr), 1);
}

void png_silent_warning(png_structp /*png_ptr*/, png_const_charp /*msg*/) {}

std::uint8_t extract_masked_channel(std::uint32_t pixel, std::uint32_t mask) noexcept {
    if (mask == 0) {
        return 0;
    }
    std::uint32_t shift = 0;
    while (((mask >> shift) & 1U) == 0U && shift < 32U) {
        ++shift;
    }
    const std::uint32_t max_val = mask >> shift;
    const std::uint32_t v = (pixel & mask) >> shift;
    if (max_val == 255U) {
        return static_cast<std::uint8_t>(v);
    }
    return static_cast<std::uint8_t>((v * 255U + max_val / 2U) / max_val);
}

class GifBitReader {
public:
    GifBitReader(const std::uint8_t* data, std::size_t size, std::size_t pos) noexcept
        : data_(data), size_(size), pos_(pos) {}

    std::size_t position() const noexcept { return pos_; }
    bool failed() const noexcept { return failed_; }

    int read_code(int code_size) noexcept {
        while (bits_in_buf_ < code_size) {
            if (block_remaining_ == 0) {
                if (pos_ >= size_) {
                    return -1;
                }
                block_remaining_ = data_[pos_++];
                if (block_remaining_ == 0) {
                    subblock_end_ = true;
                    return -1;
                }
                if (block_remaining_ > size_ - pos_) {
                    failed_ = true;
                    return -1;
                }
            }
            bit_buf_ |= static_cast<std::uint32_t>(data_[pos_++]) << bits_in_buf_;
            bits_in_buf_ += 8;
            --block_remaining_;
        }
        const std::uint32_t mask = (1U << code_size) - 1U;
        const int code = static_cast<int>(bit_buf_ & mask);
        bit_buf_ >>= code_size;
        bits_in_buf_ -= code_size;
        return code;
    }

    void skip_remaining_subblocks() noexcept {
        if (block_remaining_ > 0 && block_remaining_ <= size_ - pos_) {
            pos_ += block_remaining_;
            block_remaining_ = 0;
        }
        if (subblock_end_) {
            return;
        }
        while (pos_ < size_) {
            const std::uint8_t len = data_[pos_++];
            if (len == 0) {
                break;
            }
            if (len > size_ - pos_) {
                pos_ = size_;
                break;
            }
            pos_ += len;
        }
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t pos_ = 0;
    std::uint32_t bit_buf_ = 0;
    int bits_in_buf_ = 0;
    std::size_t block_remaining_ = 0;
    bool subblock_end_ = false;
    bool failed_ = false;
};

bool decode_gif_lzw(const std::uint8_t* data,
                    std::size_t size,
                    std::size_t& pos,
                    std::size_t expected_pixels,
                    std::vector<std::uint8_t>& out_indices,
                    std::string* error) {
    if (pos >= size) {
        set_error(error, "Truncated GIF LZW min code size");
        return false;
    }
    const int min_code_size = data[pos++];
    if (min_code_size < 2 || min_code_size > 11) {
        set_error(error, "Invalid GIF LZW min code size");
        return false;
    }
    const int clear_code = 1 << min_code_size;
    const int end_code = clear_code + 1;

    std::array<std::int16_t, 4096> prefix{};
    std::array<std::uint8_t, 4096> suffix{};
    std::array<std::uint8_t, 4096> stack{};
    prefix.fill(-1);
    for (int i = 0; i < clear_code; ++i) {
        suffix[i] = static_cast<std::uint8_t>(i);
    }

    int code_size = min_code_size + 1;
    int next_code = end_code + 1;
    int prev_code = -1;
    std::uint8_t first_byte = 0;

    out_indices.clear();
    out_indices.reserve(expected_pixels);

    GifBitReader reader(data, size, pos);
    while (true) {
        const int code = reader.read_code(code_size);
        if (code < 0 || code == end_code) {
            break;
        }
        if (code == clear_code) {
            code_size = min_code_size + 1;
            next_code = end_code + 1;
            prev_code = -1;
            continue;
        }
        int cur = code;
        int stack_len = 0;
        if (code >= next_code) {
            if (prev_code < 0 || code > next_code) {
                set_error(error, "Corrupt GIF LZW stream");
                return false;
            }
            stack[stack_len++] = first_byte;
            cur = prev_code;
        }
        while (cur >= clear_code) {
            if (cur >= 4096 || stack_len >= 4096) {
                set_error(error, "GIF LZW stack overflow");
                return false;
            }
            stack[stack_len++] = suffix[cur];
            cur = prefix[cur];
            if (cur < 0) {
                set_error(error, "Invalid GIF LZW prefix");
                return false;
            }
        }
        first_byte = suffix[cur];
        stack[stack_len++] = first_byte;

        for (int i = stack_len - 1; i >= 0; --i) {
            if (out_indices.size() < expected_pixels) {
                out_indices.push_back(stack[i]);
            }
        }

        if (prev_code >= 0 && next_code < 4096) {
            prefix[next_code] = static_cast<std::int16_t>(prev_code);
            suffix[next_code] = first_byte;
            ++next_code;
            if (next_code == (1 << code_size) && code_size < 12) {
                ++code_size;
            }
        }
        prev_code = code;
    }

    reader.skip_remaining_subblocks();
    pos = reader.position();
    return !reader.failed() && out_indices.size() == expected_pixels;
}

}  // namespace

bool decode_png_memory(const std::uint8_t* data,
                       std::size_t size,
                       DecodedImage& out,
                       std::string* error) {
    if (!data || size < 8 || png_sig_cmp(data, 0, 8) != 0) {
        set_error(error, "Invalid PNG signature");
        return false;
    }

    png_structp png_ptr =
        png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, png_silent_error, png_silent_warning);
    if (!png_ptr) {
        set_error(error, "Failed to allocate libpng read struct");
        return false;
    }
    png_infop info_ptr = png_create_info_struct(png_ptr);
    if (!info_ptr) {
        png_destroy_read_struct(&png_ptr, nullptr, nullptr);
        set_error(error, "Failed to allocate libpng info struct");
        return false;
    }

    std::vector<png_bytep> row_ptrs;
    std::vector<std::uint8_t> rgba;
    if (setjmp(png_jmpbuf(png_ptr))) {
        png_destroy_read_struct(&png_ptr, &info_ptr, nullptr);
        set_error(error, "libpng failed while decoding PNG");
        return false;
    }

    PngMemReader reader{data, size, 8};
    png_set_read_fn(png_ptr, &reader, png_read_from_memory);
    png_set_sig_bytes(png_ptr, 8);
    png_read_info(png_ptr, info_ptr);

    const png_uint_32 w = png_get_image_width(png_ptr, info_ptr);
    const png_uint_32 h = png_get_image_height(png_ptr, info_ptr);
    const int bit_depth = png_get_bit_depth(png_ptr, info_ptr);
    const int color_type = png_get_color_type(png_ptr, info_ptr);

    if (!dims_valid(w, h)) {
        png_destroy_read_struct(&png_ptr, &info_ptr, nullptr);
        set_error(error, "PNG dimensions out of range");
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
    if (png_get_valid(png_ptr, info_ptr, PNG_INFO_tRNS)) {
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

    const std::size_t stride = static_cast<std::size_t>(w) * 4U;
    rgba.resize(stride * h);
    row_ptrs.resize(h);
    for (png_uint_32 y = 0; y < h; ++y) {
        row_ptrs[y] = rgba.data() + static_cast<std::size_t>(y) * stride;
    }
    png_read_image(png_ptr, row_ptrs.data());
    png_read_end(png_ptr, nullptr);
    png_destroy_read_struct(&png_ptr, &info_ptr, nullptr);

    out.width = w;
    out.height = h;
    out.rgba = std::move(rgba);
    return true;
}

bool decode_bmp_memory(const std::uint8_t* data,
                       std::size_t size,
                       DecodedImage& out,
                       std::string* error) {
    if (!data || size < 54 || data[0] != 'B' || data[1] != 'M') {
        set_error(error, "Invalid BMP header");
        return false;
    }
    const std::uint32_t pixel_offset = read_u32_le(data + 10);
    const std::uint32_t dib_size = read_u32_le(data + 14);
    if (dib_size < 40 || 14 + dib_size > size) {
        set_error(error, "Unsupported BMP DIB header");
        return false;
    }
    const std::int32_t raw_w = read_i32_le(data + 18);
    const std::int32_t raw_h = read_i32_le(data + 22);
    const std::uint16_t planes = read_u16_le(data + 26);
    const std::uint16_t bpp = read_u16_le(data + 28);
    const std::uint32_t compression = read_u32_le(data + 30);
    const std::uint32_t colors_used = read_u32_le(data + 46);

    if (planes != 1 || raw_w <= 0 || raw_h == 0 ||
        raw_h == std::numeric_limits<std::int32_t>::min()) {
        set_error(error, "Invalid BMP dimensions");
        return false;
    }
    const std::uint32_t w = static_cast<std::uint32_t>(raw_w);
    const bool top_down = raw_h < 0;
    const std::uint32_t h = static_cast<std::uint32_t>(top_down ? -raw_h : raw_h);
    if (!dims_valid(w, h)) {
        set_error(error, "BMP dimensions out of range");
        return false;
    }
    if (compression != 0 && compression != 3) {
        set_error(error, "Unsupported BMP compression");
        return false;
    }
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) {
        set_error(error, "Unsupported BMP bit depth");
        return false;
    }

    std::uint32_t r_mask = 0x00FF0000U;
    std::uint32_t g_mask = 0x0000FF00U;
    std::uint32_t b_mask = 0x000000FFU;
    std::uint32_t a_mask = (bpp == 32) ? 0xFF000000U : 0U;
    std::size_t header_end = 14 + static_cast<std::size_t>(dib_size);
    if (compression == 3) {
        if (dib_size >= 52) {
            r_mask = read_u32_le(data + 54);
            g_mask = read_u32_le(data + 58);
            b_mask = read_u32_le(data + 62);
            a_mask = (dib_size >= 56) ? read_u32_le(data + 66) : 0U;
        } else if (header_end + 12 <= size) {
            r_mask = read_u32_le(data + header_end);
            g_mask = read_u32_le(data + header_end + 4);
            b_mask = read_u32_le(data + header_end + 8);
            a_mask = 0U;
            header_end += 12;
        } else {
            set_error(error, "Truncated BMP bitfields");
            return false;
        }
    } else if (bpp == 16) {
        r_mask = 0x7C00U;
        g_mask = 0x03E0U;
        b_mask = 0x001FU;
        a_mask = 0U;
    }

    std::vector<std::array<std::uint8_t, 4>> palette;
    if (bpp <= 8) {
        const std::uint32_t entry_count = (colors_used != 0) ? colors_used : (1U << bpp);
        if (entry_count > 256 || header_end + static_cast<std::size_t>(entry_count) * 4U > size) {
            set_error(error, "Invalid BMP palette");
            return false;
        }
        palette.resize(entry_count);
        for (std::uint32_t i = 0; i < entry_count; ++i) {
            const std::uint8_t* entry = data + header_end + static_cast<std::size_t>(i) * 4U;
            palette[i] = {entry[2], entry[1], entry[0], 255};
        }
    }

    const std::size_t row_bits = static_cast<std::size_t>(w) * bpp;
    const std::size_t row_stride = ((row_bits + 31U) / 32U) * 4U;
    if (pixel_offset > size || row_stride * h > size - pixel_offset) {
        set_error(error, "Truncated BMP pixel array");
        return false;
    }

    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * h * 4U, 0);
    bool any_nonzero_alpha = false;
    for (std::uint32_t sy = 0; sy < h; ++sy) {
        const std::uint32_t dy = top_down ? sy : (h - 1U - sy);
        const std::uint8_t* src = data + pixel_offset + static_cast<std::size_t>(sy) * row_stride;
        std::uint8_t* dst = rgba.data() + static_cast<std::size_t>(dy) * w * 4U;

        for (std::uint32_t x = 0; x < w; ++x) {
            std::uint8_t r = 0;
            std::uint8_t g = 0;
            std::uint8_t b = 0;
            std::uint8_t a = 255;
            if (bpp == 32) {
                const std::uint32_t px = read_u32_le(src + static_cast<std::size_t>(x) * 4U);
                r = extract_masked_channel(px, r_mask);
                g = extract_masked_channel(px, g_mask);
                b = extract_masked_channel(px, b_mask);
                a = a_mask ? extract_masked_channel(px, a_mask) : 255;
                if (a != 0) {
                    any_nonzero_alpha = true;
                }
            } else if (bpp == 24) {
                const std::size_t off = static_cast<std::size_t>(x) * 3U;
                b = src[off];
                g = src[off + 1];
                r = src[off + 2];
            } else if (bpp == 16) {
                const std::uint32_t px = read_u16_le(src + static_cast<std::size_t>(x) * 2U);
                r = extract_masked_channel(px, r_mask);
                g = extract_masked_channel(px, g_mask);
                b = extract_masked_channel(px, b_mask);
                a = a_mask ? extract_masked_channel(px, a_mask) : 255;
            } else {
                std::uint32_t idx = 0;
                if (bpp == 8) {
                    idx = src[x];
                } else if (bpp == 4) {
                    const std::uint8_t byte = src[x >> 1U];
                    idx = (x & 1U) ? (byte & 0x0FU) : (byte >> 4U);
                } else {
                    const std::uint8_t byte = src[x >> 3U];
                    idx = (byte >> (7U - (x & 7U))) & 1U;
                }
                if (idx < palette.size()) {
                    r = palette[idx][0];
                    g = palette[idx][1];
                    b = palette[idx][2];
                    a = palette[idx][3];
                }
            }
            const std::size_t out_off = static_cast<std::size_t>(x) * 4U;
            dst[out_off] = r;
            dst[out_off + 1] = g;
            dst[out_off + 2] = b;
            dst[out_off + 3] = a;
        }
    }

    // Many legacy 32-bit BI_RGB BMP files store 0 in the unused X channel.
    if (bpp == 32 && compression == 0 && !any_nonzero_alpha) {
        for (std::size_t i = 3; i < rgba.size(); i += 4) {
            rgba[i] = 255;
        }
    }

    out.width = w;
    out.height = h;
    out.rgba = std::move(rgba);
    return true;
}

bool decode_gif_memory(const std::uint8_t* data,
                       std::size_t size,
                       DecodedGif& out,
                       bool first_frame_only,
                       std::string* error) {
    if (!data || size < 13 ||
        (std::memcmp(data, "GIF87a", 6) != 0 && std::memcmp(data, "GIF89a", 6) != 0)) {
        set_error(error, "Invalid GIF signature");
        return false;
    }

    const std::uint32_t canvas_w = read_u16_le(data + 6);
    const std::uint32_t canvas_h = read_u16_le(data + 8);
    if (!dims_valid(canvas_w, canvas_h)) {
        set_error(error, "GIF dimensions out of range");
        return false;
    }
    const std::uint8_t packed = data[10];
    const bool has_gct = (packed & 0x80U) != 0U;
    const std::size_t gct_count = has_gct ? (1ULL << ((packed & 0x07U) + 1U)) : 0U;
    std::size_t pos = 13;

    std::vector<std::array<std::uint8_t, 3>> gct;
    if (has_gct) {
        if (gct_count * 3U > size - pos) {
            set_error(error, "Truncated GIF global color table");
            return false;
        }
        gct.resize(gct_count);
        for (std::size_t i = 0; i < gct_count; ++i) {
            gct[i] = {data[pos], data[pos + 1], data[pos + 2]};
            pos += 3;
        }
    }

    std::vector<std::uint8_t> canvas(static_cast<std::size_t>(canvas_w) * canvas_h * 4U, 0);
    bool has_gce = false;
    std::uint8_t disposal = 0;
    bool has_transparent = false;
    std::uint8_t transparent_index = 0;
    std::uint32_t delay_ms = 100;

    out.width = canvas_w;
    out.height = canvas_h;
    out.frames.clear();

    while (pos < size) {
        const std::uint8_t introducer = data[pos++];
        if (introducer == 0x3B) {
            break;  // Trailer
        }
        if (introducer == 0x21) {
            if (pos >= size) {
                set_error(error, "Truncated GIF extension");
                return false;
            }
            const std::uint8_t label = data[pos++];
            if (label == 0xF9 && pos < size) {
                const std::uint8_t block_size = data[pos++];
                if (block_size >= 4 && block_size <= size - pos) {
                    const std::uint8_t flags = data[pos];
                    disposal = static_cast<std::uint8_t>((flags >> 2U) & 0x07U);
                    has_transparent = (flags & 0x01U) != 0U;
                    const std::uint16_t delay_cs = read_u16_le(data + pos + 1);
                    delay_ms = (delay_cs == 0) ? 100U : static_cast<std::uint32_t>(delay_cs) * 10U;
                    transparent_index = data[pos + 3];
                    has_gce = true;
                    pos += block_size;
                }
            }
            // Skip remaining extension sub-blocks
            while (pos < size) {
                const std::uint8_t sub_len = data[pos++];
                if (sub_len == 0) break;
                if (sub_len > size - pos) {
                    pos = size;
                    break;
                }
                pos += sub_len;
            }
            continue;
        }
        if (introducer != 0x2C) {
            set_error(error, "Unexpected GIF block introducer");
            return false;
        }
        if (size - pos < 9) {
            set_error(error, "Truncated GIF image descriptor");
            return false;
        }
        const std::uint32_t img_x = read_u16_le(data + pos);
        const std::uint32_t img_y = read_u16_le(data + pos + 2);
        const std::uint32_t img_w = read_u16_le(data + pos + 4);
        const std::uint32_t img_h = read_u16_le(data + pos + 6);
        const std::uint8_t img_packed = data[pos + 8];
        pos += 9;

        const bool has_lct = (img_packed & 0x80U) != 0U;
        const bool interlaced = (img_packed & 0x40U) != 0U;
        const std::size_t lct_count = has_lct ? (1ULL << ((img_packed & 0x07U) + 1U)) : 0U;

        std::vector<std::array<std::uint8_t, 3>> lct;
        const auto* color_table = &gct;
        if (has_lct) {
            if (lct_count * 3U > size - pos) {
                set_error(error, "Truncated GIF local color table");
                return false;
            }
            lct.resize(lct_count);
            for (std::size_t i = 0; i < lct_count; ++i) {
                lct[i] = {data[pos], data[pos + 1], data[pos + 2]};
                pos += 3;
            }
            color_table = &lct;
        }
        if (color_table->empty()) {
            set_error(error, "GIF missing color table");
            return false;
        }

        const std::size_t pixel_count = static_cast<std::size_t>(img_w) * img_h;
        std::vector<std::uint8_t> indices;
        if (!decode_gif_lzw(data, size, pos, pixel_count, indices, error)) {
            return false;
        }

        std::vector<std::uint8_t> prev_canvas;
        if (has_gce && disposal == 3) {
            prev_canvas = canvas;
        }

        auto map_interlace_row = [img_h](std::uint32_t src_row) noexcept -> std::uint32_t {
            std::uint32_t y = 0;
            std::uint32_t row = 0;
            for (int pass = 0; pass < 4; ++pass) {
                const std::uint32_t start = (pass == 0) ? 0U : (pass == 1) ? 4U : (pass == 2) ? 2U : 1U;
                const std::uint32_t step = (pass <= 1) ? 8U : (pass == 2) ? 4U : 2U;
                for (y = start; y < img_h; y += step) {
                    if (row == src_row) return y;
                    ++row;
                }
            }
            return src_row;
        };

        for (std::uint32_t sy = 0; sy < img_h; ++sy) {
            const std::uint32_t dy = img_y + (interlaced ? map_interlace_row(sy) : sy);
            if (dy >= canvas_h) continue;
            for (std::uint32_t sx = 0; sx < img_w; ++sx) {
                const std::uint32_t dx = img_x + sx;
                if (dx >= canvas_w) continue;
                const std::uint8_t idx = indices[static_cast<std::size_t>(sy) * img_w + sx];
                if (has_gce && has_transparent && idx == transparent_index) {
                    continue;
                }
                if (idx < color_table->size()) {
                    const auto& rgb = (*color_table)[idx];
                    const std::size_t out_off =
                        (static_cast<std::size_t>(dy) * canvas_w + dx) * 4U;
                    canvas[out_off] = rgb[0];
                    canvas[out_off + 1] = rgb[1];
                    canvas[out_off + 2] = rgb[2];
                    canvas[out_off + 3] = 255;
                }
            }
        }

        GifFrame frame;
        frame.delay_ms = has_gce ? delay_ms : 100U;
        frame.disposal = has_gce ? disposal : 0U;
        frame.rgba = canvas;
        out.frames.push_back(std::move(frame));

        if (first_frame_only) {
            break;
        }

        if (has_gce && disposal == 2) {
            for (std::uint32_t sy = 0; sy < img_h; ++sy) {
                const std::uint32_t dy = img_y + sy;
                if (dy >= canvas_h) continue;
                for (std::uint32_t sx = 0; sx < img_w; ++sx) {
                    const std::uint32_t dx = img_x + sx;
                    if (dx >= canvas_w) continue;
                    const std::size_t out_off =
                        (static_cast<std::size_t>(dy) * canvas_w + dx) * 4U;
                    canvas[out_off] = 0;
                    canvas[out_off + 1] = 0;
                    canvas[out_off + 2] = 0;
                    canvas[out_off + 3] = 0;
                }
            }
        } else if (has_gce && disposal == 3 && !prev_canvas.empty()) {
            canvas = std::move(prev_canvas);
        }

        has_gce = false;
        disposal = 0;
        has_transparent = false;
        transparent_index = 0;
        delay_ms = 100;
    }

    if (out.frames.empty()) {
        set_error(error, "GIF contained no image frames");
        return false;
    }
    return true;
}

bool decode_image_memory(const std::uint8_t* data,
                         std::size_t size,
                         DecodedImage& out,
                         std::string* error) {
    if (!data || size < 6) {
        set_error(error, "Empty or truncated image buffer");
        return false;
    }
    if (size >= 8 && png_sig_cmp(data, 0, 8) == 0) {
        return decode_png_memory(data, size, out, error);
    }
    if (data[0] == 'B' && data[1] == 'M') {
        return decode_bmp_memory(data, size, out, error);
    }
    if (std::memcmp(data, "GIF87a", 6) == 0 || std::memcmp(data, "GIF89a", 6) == 0) {
        DecodedGif gif;
        if (!decode_gif_memory(data, size, gif, true, error)) {
            return false;
        }
        out.width = gif.width;
        out.height = gif.height;
        out.rgba = std::move(gif.frames[0].rgba);
        return true;
    }
    set_error(error, "Unsupported image format");
    return false;
}

bool decode_image_file(const std::string& path, DecodedImage& out, std::string* error) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        set_error(error, "Failed to open image file");
        return false;
    }
    const std::streamoff file_size = ifs.tellg();
    if (file_size <= 0) {
        set_error(error, "Image file is empty");
        return false;
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(file_size));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), file_size)) {
        set_error(error, "Failed to read image file");
        return false;
    }
    return decode_image_memory(buf.data(), buf.size(), out, error);
}

}  // namespace pocketxp::rgss::image
