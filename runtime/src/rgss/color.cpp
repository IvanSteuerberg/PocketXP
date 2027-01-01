// SPDX-License-Identifier: MIT
#include "pocketxp/rgss/color.hpp"

#include <cmath>

#include "binary_io.hpp"

namespace pocketxp::rgss {

namespace {

double clamp_channel(double value) noexcept {
    if (std::isnan(value)) {
        return 0.0;
    }
    if (value < 0.0) {
        return 0.0;
    }
    if (value > 255.0) {
        return 255.0;
    }
    return value;
}

}  // namespace

Color::Color(double red, double green, double blue, double alpha) noexcept {
    set(red, green, blue, alpha);
}

void Color::set_red(double value) noexcept {
    red_ = clamp_channel(value);
}

void Color::set_green(double value) noexcept {
    green_ = clamp_channel(value);
}

void Color::set_blue(double value) noexcept {
    blue_ = clamp_channel(value);
}

void Color::set_alpha(double value) noexcept {
    alpha_ = clamp_channel(value);
}

void Color::set(double red, double green, double blue, double alpha) noexcept {
    red_ = clamp_channel(red);
    green_ = clamp_channel(green);
    blue_ = clamp_channel(blue);
    alpha_ = clamp_channel(alpha);
}

std::array<std::uint8_t, Color::kSerializedSize> Color::dump_bytes() const noexcept {
    std::array<std::uint8_t, kSerializedSize> out{};
    detail::write_f64_le(out.data() + 0, red_);
    detail::write_f64_le(out.data() + 8, green_);
    detail::write_f64_le(out.data() + 16, blue_);
    detail::write_f64_le(out.data() + 24, alpha_);
    return out;
}

bool Color::load_bytes(const std::uint8_t* data, std::size_t size, Color& out) noexcept {
    if (data == nullptr || size != kSerializedSize) {
        return false;
    }
    Color parsed;
    parsed.set(detail::read_f64_le(data + 0),
               detail::read_f64_le(data + 8),
               detail::read_f64_le(data + 16),
               detail::read_f64_le(data + 24));
    out = parsed;
    return true;
}

bool Color::operator==(const Color& other) const noexcept {
    return red_ == other.red_ &&
           green_ == other.green_ &&
           blue_ == other.blue_ &&
           alpha_ == other.alpha_;
}

}  // namespace pocketxp::rgss
