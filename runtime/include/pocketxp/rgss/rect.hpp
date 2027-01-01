// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pocketxp::rgss {

// RGSS1 integer rectangle.
// Wire format: 16 bytes = 4 x int32_le (x, y, width, height).
struct Rect {
    static constexpr std::size_t kSerializedSize = 16;

    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;

    Rect() noexcept = default;
    Rect(std::int32_t x_, std::int32_t y_, std::int32_t width_, std::int32_t height_) noexcept;

    void set(std::int32_t x_, std::int32_t y_, std::int32_t width_, std::int32_t height_) noexcept;

    // Resets x, y, width, and height to 0 (matching RGSS1 Rect#empty).
    void empty() noexcept;

    // Predicate helper checking for non-positive dimensions.
    bool is_empty() const noexcept { return width <= 0 || height <= 0; }

    std::array<std::uint8_t, kSerializedSize> dump_bytes() const noexcept;
    static bool load_bytes(const std::uint8_t* data, std::size_t size, Rect& out) noexcept;
    static bool load_bytes(const std::array<std::uint8_t, kSerializedSize>& bytes,
                           Rect& out) noexcept {
        return load_bytes(bytes.data(), bytes.size(), out);
    }
    static bool load_bytes(const std::vector<std::uint8_t>& bytes, Rect& out) noexcept {
        return load_bytes(bytes.data(), bytes.size(), out);
    }

    bool operator==(const Rect& other) const noexcept;
    bool operator!=(const Rect& other) const noexcept { return !(*this == other); }
};

}  // namespace pocketxp::rgss
