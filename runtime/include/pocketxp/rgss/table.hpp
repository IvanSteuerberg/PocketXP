// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pocketxp::rgss {

// RGSS1 1D/2D/3D signed 16-bit integer array with Marshal 4.8 _dump/_load codec.
// Wire format: 5 x int32_le (dims, xsize, ysize, zsize, total_elements)
// followed by total_elements x int16_le in X-fastest order (x + y*xsize + z*xsize*ysize).
class Table {
public:
    static constexpr std::size_t kHeaderSize = 20;

    Table();
    explicit Table(std::int32_t xsize);
    Table(std::int32_t xsize, std::int32_t ysize);
    Table(std::int32_t xsize, std::int32_t ysize, std::int32_t zsize);

    std::int32_t dims() const noexcept { return dims_; }
    std::int32_t xsize() const noexcept { return xsize_; }
    std::int32_t ysize() const noexcept { return ysize_; }
    std::int32_t zsize() const noexcept { return zsize_; }
    std::size_t total_elements() const noexcept { return data_.size(); }
    const std::vector<std::int16_t>& data() const noexcept { return data_; }

    // Changes table dimensions, defaulting omitted axes to 1, preserving overlapping cells.
    void resize(std::int32_t xsize);
    void resize(std::int32_t xsize, std::int32_t ysize);
    void resize(std::int32_t xsize, std::int32_t ysize, std::int32_t zsize);

    bool in_bounds(std::int32_t x, std::int32_t y = 0, std::int32_t z = 0) const noexcept;
    std::int16_t get(std::int32_t x, std::int32_t y = 0, std::int32_t z = 0) const noexcept;
    bool set(std::int32_t x, std::int32_t y, std::int32_t z, std::int16_t value) noexcept;
    bool set(std::int32_t x, std::int32_t y, std::int16_t value) noexcept {
        return set(x, y, 0, value);
    }
    bool set(std::int32_t x, std::int16_t value) noexcept {
        return set(x, 0, 0, value);
    }

    std::vector<std::uint8_t> dump_bytes() const;
    static bool load_bytes(const std::uint8_t* data, std::size_t size, Table& out);
    static bool load_bytes(const std::vector<std::uint8_t>& bytes, Table& out) {
        return load_bytes(bytes.data(), bytes.size(), out);
    }

    bool operator==(const Table& other) const noexcept;
    bool operator!=(const Table& other) const noexcept { return !(*this == other); }

private:
    void resize_impl(std::int32_t new_dims,
                     std::int32_t new_x,
                     std::int32_t new_y,
                     std::int32_t new_z);

    std::int32_t dims_ = 1;
    std::int32_t xsize_ = 0;
    std::int32_t ysize_ = 1;
    std::int32_t zsize_ = 1;
    std::vector<std::int16_t> data_;
};

}  // namespace pocketxp::rgss
