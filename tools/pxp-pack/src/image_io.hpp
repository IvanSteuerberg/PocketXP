// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pxp_pack {

// Straight (non-premultiplied) RGBA8888 image, top-to-bottom (row 0 = top).
struct RgbaImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgba;  // size == width * height * 4
};

// Decodes PNG (via libpng), BMP, or GIF (clean-room MIT first-frame decoder).
bool decode_image_memory(const std::uint8_t* data,
                         std::size_t size,
                         std::string_view hint_ext,
                         RgbaImage& out,
                         std::string* out_error = nullptr);

bool decode_png_memory(const std::uint8_t* data,
                       std::size_t size,
                       RgbaImage& out,
                       std::string* out_error = nullptr);

bool decode_bmp_memory(const std::uint8_t* data,
                       std::size_t size,
                       RgbaImage& out,
                       std::string* out_error = nullptr);

bool decode_gif_memory(const std::uint8_t* data,
                       std::size_t size,
                       RgbaImage& out,
                       std::string* out_error = nullptr);

}  // namespace pxp_pack
