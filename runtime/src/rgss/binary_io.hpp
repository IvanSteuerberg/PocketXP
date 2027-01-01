// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace pocketxp::rgss::detail {

inline void write_u16_le(std::uint8_t* dst, std::uint16_t value) noexcept {
    dst[0] = static_cast<std::uint8_t>(value & 0xFFu);
    dst[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

inline std::uint16_t read_u16_le(const std::uint8_t* src) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(src[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(src[1]) << 8));
}

inline void write_i16_le(std::uint8_t* dst, std::int16_t value) noexcept {
    std::uint16_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    write_u16_le(dst, bits);
}

inline std::int16_t read_i16_le(const std::uint8_t* src) noexcept {
    const std::uint16_t bits = read_u16_le(src);
    std::int16_t value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline void write_u32_le(std::uint8_t* dst, std::uint32_t value) noexcept {
    dst[0] = static_cast<std::uint8_t>(value & 0xFFu);
    dst[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    dst[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    dst[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

inline std::uint32_t read_u32_le(const std::uint8_t* src) noexcept {
    return static_cast<std::uint32_t>(src[0]) |
           (static_cast<std::uint32_t>(src[1]) << 8) |
           (static_cast<std::uint32_t>(src[2]) << 16) |
           (static_cast<std::uint32_t>(src[3]) << 24);
}

inline void write_i32_le(std::uint8_t* dst, std::int32_t value) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    write_u32_le(dst, bits);
}

inline std::int32_t read_i32_le(const std::uint8_t* src) noexcept {
    const std::uint32_t bits = read_u32_le(src);
    std::int32_t value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline void write_u64_le(std::uint8_t* dst, std::uint64_t value) noexcept {
    for (std::size_t i = 0; i < 8; ++i) {
        dst[i] = static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFu);
    }
}

inline std::uint64_t read_u64_le(const std::uint8_t* src) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(src[i]) << (i * 8);
    }
    return value;
}

inline void write_f64_le(std::uint8_t* dst, double value) noexcept {
    static_assert(sizeof(double) == 8, "IEEE-754 64-bit double required");
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    write_u64_le(dst, bits);
}

inline double read_f64_le(const std::uint8_t* src) noexcept {
    static_assert(sizeof(double) == 8, "IEEE-754 64-bit double required");
    const std::uint64_t bits = read_u64_le(src);
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

}  // namespace pocketxp::rgss::detail
