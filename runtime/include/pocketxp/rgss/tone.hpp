// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pocketxp::rgss {

// RGSS1 Tone with RGB clamped to [-255.0, 255.0] and gray clamped to [0.0, 255.0].
// Wire format: 32 bytes = 4 x IEEE-754 double little-endian (red, green, blue, gray).
class Tone {
public:
    static constexpr std::size_t kSerializedSize = 32;

    Tone() noexcept = default;
    Tone(double red, double green, double blue, double gray = 0.0) noexcept;

    double red() const noexcept { return red_; }
    double green() const noexcept { return green_; }
    double blue() const noexcept { return blue_; }
    double gray() const noexcept { return gray_; }

    void set_red(double value) noexcept;
    void set_green(double value) noexcept;
    void set_blue(double value) noexcept;
    void set_gray(double value) noexcept;
    void set(double red, double green, double blue, double gray = 0.0) noexcept;

    std::array<std::uint8_t, kSerializedSize> dump_bytes() const noexcept;
    static bool load_bytes(const std::uint8_t* data, std::size_t size, Tone& out) noexcept;
    static bool load_bytes(const std::array<std::uint8_t, kSerializedSize>& bytes,
                           Tone& out) noexcept {
        return load_bytes(bytes.data(), bytes.size(), out);
    }
    static bool load_bytes(const std::vector<std::uint8_t>& bytes, Tone& out) noexcept {
        return load_bytes(bytes.data(), bytes.size(), out);
    }

    bool operator==(const Tone& other) const noexcept;
    bool operator!=(const Tone& other) const noexcept { return !(*this == other); }

private:
    double red_ = 0.0;
    double green_ = 0.0;
    double blue_ = 0.0;
    double gray_ = 0.0;
};

}  // namespace pocketxp::rgss
