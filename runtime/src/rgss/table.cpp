// SPDX-License-Identifier: MIT
#include "pocketxp/rgss/table.hpp"

#include <algorithm>
#include <limits>

#include "binary_io.hpp"

namespace pocketxp::rgss {

namespace {

std::int32_t clamp_non_negative(std::int32_t value) noexcept {
    return value < 0 ? 0 : value;
}

bool checked_element_count(std::int32_t x,
                           std::int32_t y,
                           std::int32_t z,
                           std::size_t& out_count) noexcept {
    if (x < 0 || y < 0 || z < 0) {
        return false;
    }
    const std::uint64_t ux = static_cast<std::uint64_t>(x);
    const std::uint64_t uy = static_cast<std::uint64_t>(y);
    const std::uint64_t uz = static_cast<std::uint64_t>(z);

    if (ux > 0 && uy > (std::numeric_limits<std::uint64_t>::max() / ux)) {
        return false;
    }
    const std::uint64_t xy = ux * uy;
    if (xy > 0 && uz > (std::numeric_limits<std::uint64_t>::max() / xy)) {
        return false;
    }
    const std::uint64_t total = xy * uz;
    const std::uint64_t max_int32 = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max());
    const std::uint64_t max_bytes_elems =
        (std::numeric_limits<std::size_t>::max() - Table::kHeaderSize) / sizeof(std::int16_t);
    if (total > max_int32 || total > max_bytes_elems) {
        return false;
    }
    out_count = static_cast<std::size_t>(total);
    return true;
}

}  // namespace

Table::Table() : Table(0) {}

Table::Table(std::int32_t xsize) {
    resize_impl(1, clamp_non_negative(xsize), 1, 1);
}

Table::Table(std::int32_t xsize, std::int32_t ysize) {
    resize_impl(2, clamp_non_negative(xsize), clamp_non_negative(ysize), 1);
}

Table::Table(std::int32_t xsize, std::int32_t ysize, std::int32_t zsize) {
    resize_impl(3, clamp_non_negative(xsize), clamp_non_negative(ysize), clamp_non_negative(zsize));
}

void Table::resize(std::int32_t xsize) {
    resize_impl(1, clamp_non_negative(xsize), 1, 1);
}

void Table::resize(std::int32_t xsize, std::int32_t ysize) {
    resize_impl(2, clamp_non_negative(xsize), clamp_non_negative(ysize), 1);
}

void Table::resize(std::int32_t xsize, std::int32_t ysize, std::int32_t zsize) {
    resize_impl(3, clamp_non_negative(xsize), clamp_non_negative(ysize), clamp_non_negative(zsize));
}

void Table::resize_impl(std::int32_t new_dims,
                        std::int32_t new_x,
                        std::int32_t new_y,
                        std::int32_t new_z) {
    std::size_t new_total = 0;
    if (!checked_element_count(new_x, new_y, new_z, new_total)) {
        dims_ = new_dims;
        xsize_ = 0;
        ysize_ = (new_dims >= 2) ? 0 : 1;
        zsize_ = (new_dims >= 3) ? 0 : 1;
        data_.clear();
        return;
    }

    std::vector<std::int16_t> next(new_total, 0);

    const std::int32_t copy_x = std::min(xsize_, new_x);
    const std::int32_t copy_y = std::min(ysize_, new_y);
    const std::int32_t copy_z = std::min(zsize_, new_z);

    if (!data_.empty() && copy_x > 0 && copy_y > 0 && copy_z > 0) {
        const std::size_t old_stride_y = static_cast<std::size_t>(xsize_);
        const std::size_t old_stride_z = old_stride_y * static_cast<std::size_t>(ysize_);
        const std::size_t new_stride_y = static_cast<std::size_t>(new_x);
        const std::size_t new_stride_z = new_stride_y * static_cast<std::size_t>(new_y);

        for (std::int32_t z = 0; z < copy_z; ++z) {
            const std::size_t old_z = static_cast<std::size_t>(z) * old_stride_z;
            const std::size_t new_z_off = static_cast<std::size_t>(z) * new_stride_z;
            for (std::int32_t y = 0; y < copy_y; ++y) {
                const std::size_t old_row = old_z + static_cast<std::size_t>(y) * old_stride_y;
                const std::size_t new_row = new_z_off + static_cast<std::size_t>(y) * new_stride_y;
                std::copy_n(data_.data() + old_row,
                            static_cast<std::size_t>(copy_x),
                            next.data() + new_row);
            }
        }
    }

    dims_ = new_dims;
    xsize_ = new_x;
    ysize_ = new_y;
    zsize_ = new_z;
    data_.swap(next);
}

bool Table::in_bounds(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept {
    return x >= 0 && y >= 0 && z >= 0 && x < xsize_ && y < ysize_ && z < zsize_;
}

std::int16_t Table::get(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept {
    if (!in_bounds(x, y, z)) {
        return 0;
    }
    const std::size_t idx =
        static_cast<std::size_t>(x) +
        static_cast<std::size_t>(y) * static_cast<std::size_t>(xsize_) +
        static_cast<std::size_t>(z) * static_cast<std::size_t>(xsize_) *
            static_cast<std::size_t>(ysize_);
    return data_[idx];
}

bool Table::set(std::int32_t x, std::int32_t y, std::int32_t z, std::int16_t value) noexcept {
    if (!in_bounds(x, y, z)) {
        return false;
    }
    const std::size_t idx =
        static_cast<std::size_t>(x) +
        static_cast<std::size_t>(y) * static_cast<std::size_t>(xsize_) +
        static_cast<std::size_t>(z) * static_cast<std::size_t>(xsize_) *
            static_cast<std::size_t>(ysize_);
    data_[idx] = value;
    return true;
}

std::vector<std::uint8_t> Table::dump_bytes() const {
    const std::size_t byte_count = kHeaderSize + data_.size() * sizeof(std::int16_t);
    std::vector<std::uint8_t> out(byte_count);

    detail::write_i32_le(out.data() + 0, dims_);
    detail::write_i32_le(out.data() + 4, xsize_);
    detail::write_i32_le(out.data() + 8, ysize_);
    detail::write_i32_le(out.data() + 12, zsize_);
    detail::write_i32_le(out.data() + 16, static_cast<std::int32_t>(data_.size()));

    for (std::size_t i = 0; i < data_.size(); ++i) {
        detail::write_i16_le(out.data() + kHeaderSize + i * sizeof(std::int16_t), data_[i]);
    }
    return out;
}

bool Table::load_bytes(const std::uint8_t* data, std::size_t size, Table& out) {
    if (data == nullptr || size < kHeaderSize) {
        return false;
    }

    const std::int32_t dims = detail::read_i32_le(data + 0);
    const std::int32_t xsize = detail::read_i32_le(data + 4);
    const std::int32_t ysize = detail::read_i32_le(data + 8);
    const std::int32_t zsize = detail::read_i32_le(data + 12);
    const std::int32_t declared_total = detail::read_i32_le(data + 16);

    if (dims < 1 || dims > 3 || xsize < 0 || ysize < 0 || zsize < 0 || declared_total < 0) {
        return false;
    }
    if (dims == 1 && (ysize != 1 || zsize != 1)) {
        return false;
    }
    if (dims == 2 && zsize != 1) {
        return false;
    }

    std::size_t computed_total = 0;
    if (!checked_element_count(xsize, ysize, zsize, computed_total)) {
        return false;
    }
    if (computed_total != static_cast<std::size_t>(declared_total)) {
        return false;
    }

    const std::size_t expected_size = kHeaderSize + computed_total * sizeof(std::int16_t);
    if (size != expected_size) {
        return false;
    }

    Table parsed;
    parsed.dims_ = dims;
    parsed.xsize_ = xsize;
    parsed.ysize_ = ysize;
    parsed.zsize_ = zsize;
    parsed.data_.resize(computed_total);

    for (std::size_t i = 0; i < computed_total; ++i) {
        parsed.data_[i] = detail::read_i16_le(data + kHeaderSize + i * sizeof(std::int16_t));
    }

    out = std::move(parsed);
    return true;
}

bool Table::operator==(const Table& other) const noexcept {
    return dims_ == other.dims_ &&
           xsize_ == other.xsize_ &&
           ysize_ == other.ysize_ &&
           zsize_ == other.zsize_ &&
           data_ == other.data_;
}

}  // namespace pocketxp::rgss
