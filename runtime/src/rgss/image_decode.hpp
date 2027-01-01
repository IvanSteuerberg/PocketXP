// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pocketxp::rgss::image {

struct DecodedImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgba;
};

struct GifFrame {
    std::uint32_t delay_ms = 100;
    std::uint8_t disposal = 0;
    std::vector<std::uint8_t> rgba;  // Full canvas (width x height x 4)
};

struct DecodedGif {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<GifFrame> frames;
};

bool decode_png_memory(const std::uint8_t* data,
                       std::size_t size,
                       DecodedImage& out,
                       std::string* error = nullptr);

bool decode_bmp_memory(const std::uint8_t* data,
                       std::size_t size,
                       DecodedImage& out,
                       std::string* error = nullptr);

bool decode_gif_memory(const std::uint8_t* data,
                       std::size_t size,
                       DecodedGif& out,
                       bool first_frame_only,
                       std::string* error = nullptr);

bool decode_image_memory(const std::uint8_t* data,
                         std::size_t size,
                         DecodedImage& out,
                         std::string* error = nullptr);

bool decode_image_file(const std::string& path,
                       DecodedImage& out,
                       std::string* error = nullptr);

}  // namespace pocketxp::rgss::image
