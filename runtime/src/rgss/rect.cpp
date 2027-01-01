// SPDX-License-Identifier: MIT
#include "pocketxp/rgss/rect.hpp"

#include "binary_io.hpp"

namespace pocketxp::rgss {

Rect::Rect(std::int32_t x_, std::int32_t y_, std::int32_t width_, std::int32_t height_) noexcept
    : x(x_), y(y_), width(width_), height(height_) {}

void Rect::set(std::int32_t x_,
               std::int32_t y_,
               std::int32_t width_,
               std::int32_t height_) noexcept {
    x = x_;
    y = y_;
    width = width_;
    height = height_;
}

void Rect::empty() noexcept {
    x = 0;
    y = 0;
    width = 0;
    height = 0;
}

std::array<std::uint8_t, Rect::kSerializedSize> Rect::dump_bytes() const noexcept {
    std::array<std::uint8_t, kSerializedSize> out{};
    detail::write_i32_le(out.data() + 0, x);
    detail::write_i32_le(out.data() + 4, y);
    detail::write_i32_le(out.data() + 8, width);
    detail::write_i32_le(out.data() + 12, height);
    return out;
}

bool Rect::load_bytes(const std::uint8_t* data, std::size_t size, Rect& out) noexcept {
    if (data == nullptr || size != kSerializedSize) {
        return false;
    }
    Rect parsed;
    parsed.set(detail::read_i32_le(data + 0),
               detail::read_i32_le(data + 4),
               detail::read_i32_le(data + 8),
               detail::read_i32_le(data + 12));
    out = parsed;
    return true;
}

bool Rect::operator==(const Rect& other) const noexcept {
    return x == other.x &&
           y == other.y &&
           width == other.width &&
           height == other.height;
}

}  // namespace pocketxp::rgss
