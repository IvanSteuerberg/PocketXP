// SPDX-License-Identifier: MIT
#include "pocketxp/rgss/tone.hpp"

#include <cmath>

#include "binary_io.hpp"

namespace pocketxp::rgss {

namespace {

double clamp_range(double value, double min_val, double max_val) noexcept {
    if (std::isnan(value)) {
        return 0.0;
    }
    if (value < min_val) {
        return min_val;
    }
    if (value > max_val) {
        return max_val;
    }
    return value;
}

}  // namespace

Tone::Tone(double red, double green, double blue, double gray) noexcept {
    set(red, green, blue, gray);
}

void Tone::set_red(double value) noexcept {
    red_ = clamp_range(value, -255.0, 255.0);
}

void Tone::set_green(double value) noexcept {
    green_ = clamp_range(value, -255.0, 255.0);
}

void Tone::set_blue(double value) noexcept {
    blue_ = clamp_range(value, -255.0, 255.0);
}

void Tone::set_gray(double value) noexcept {
    gray_ = clamp_range(value, 0.0, 255.0);
}

void Tone::set(double red, double green, double blue, double gray) noexcept {
    red_ = clamp_range(red, -255.0, 255.0);
    green_ = clamp_range(green, -255.0, 255.0);
    blue_ = clamp_range(blue, -255.0, 255.0);
    gray_ = clamp_range(gray, 0.0, 255.0);
}

std::array<std::uint8_t, Tone::kSerializedSize> Tone::dump_bytes() const noexcept {
    std::array<std::uint8_t, kSerializedSize> out{};
    detail::write_f64_le(out.data() + 0, red_);
    detail::write_f64_le(out.data() + 8, green_);
    detail::write_f64_le(out.data() + 16, blue_);
    detail::write_f64_le(out.data() + 24, gray_);
    return out;
}

bool Tone::load_bytes(const std::uint8_t* data, std::size_t size, Tone& out) noexcept {
    if (data == nullptr || size != kSerializedSize) {
        return false;
    }
    Tone parsed;
    parsed.set(detail::read_f64_le(data + 0),
               detail::read_f64_le(data + 8),
               detail::read_f64_le(data + 16),
               detail::read_f64_le(data + 24));
    out = parsed;
    return true;
}

bool Tone::operator==(const Tone& other) const noexcept {
    return red_ == other.red_ &&
           green_ == other.green_ &&
           blue_ == other.blue_ &&
           gray_ == other.gray_;
}

}  // namespace pocketxp::rgss
