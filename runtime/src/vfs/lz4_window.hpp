// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>

namespace pocketxp::vfs::lz4 {

// A raw LZ4 match can refer at most 65535 bytes backwards. Keep one window
// even when skipping over earlier texture pages in a compressed PXP entry.
// Source::read(dst, size) must either supply exactly size bytes or return false.
// The caller owns the source and scratch space and discards the reader on error.
inline constexpr std::size_t kWindowSize = 1u << 16;

template<class Source>
class WindowReader {
public:
    constexpr WindowReader(Source& source, std::size_t stored_size, std::size_t decoded_size,
                           std::uint8_t* window) noexcept
        : source_(source), stored_left_(stored_size), decoded_size_(decoded_size), window_(window) {}

    // Read a non-decreasing sequence of ranges. Omitted bytes still enter
    // the history, including matches that overlap a requested boundary.
    constexpr bool read_at(std::size_t offset, std::uint8_t* dst, std::size_t size) {
        if (!window_ || offset < pos_ || offset > decoded_size_ ||
            size > decoded_size_ - offset || (size && !dst)) {
            return false;
        }
        return advance(nullptr, offset - pos_) && advance(dst, size);
    }

    // Metadata checks must validate the entire block, including the last page.
    constexpr bool finish() {
        if (!window_ || !advance(nullptr, decoded_size_ - pos_) || run_left_) return false;
        if (!stored_left_) return true;
        // A final empty literal run can follow a match (including an empty block).
        std::uint8_t last = 0;
        return !need_offset_ && stored_left_ == 1 && take(&last, 1) && (last >> 4) == 0;
    }

private:
    constexpr bool take(std::uint8_t* dst, std::size_t n) {
        if (n > stored_left_ || !source_.read(dst, n)) return false;
        stored_left_ -= n;
        return true;
    }

    constexpr bool length(std::size_t nibble, std::size_t base) {
        const auto limit = decoded_size_ - pos_;
        run_left_ = base + nibble;
        if (run_left_ > limit) return false;
        if (nibble == 15) {
            std::uint8_t extra = 0;
            do {
                if (!take(&extra, 1) || extra > limit - run_left_) return false;
                run_left_ += extra;
            } while (extra == 255);
        }
        return true;
    }

    constexpr bool next_run() {
        if (need_offset_) {
            std::uint8_t pair[2]{};
            if (!take(pair, 2)) return false;
            distance_ = pair[0] | (static_cast<std::size_t>(pair[1]) << 8);
            need_offset_ = false;
            return distance_ && distance_ <= pos_ && length(token_ & 15u, 4);
        }
        if (!take(&token_, 1)) return false;
        distance_ = 0;
        need_offset_ = true;
        return length(token_ >> 4, 0) && run_left_ <= stored_left_;
    }

    constexpr bool advance(std::uint8_t* dst, std::size_t remaining) {
        constexpr std::size_t mask = kWindowSize - 1;
        while (remaining) {
            if (!run_left_) {
                if (!next_run()) return false;
                continue;
            }
            const auto start = pos_ & mask;
            auto n = remaining < run_left_ ? remaining : run_left_;
            if (n > kWindowSize - start) n = kWindowSize - start;
            if (distance_) {
                // Forward copies intentionally allow overlap even across a wrap.
                for (std::size_t i = 0; i < n; ++i) {
                    window_[start + i] = window_[(pos_ - distance_ + i) & mask];
                }
            } else if (!take(window_ + start, n)) {
                return false;
            }
            if (dst) {
                for (std::size_t i = 0; i < n; ++i) dst[i] = window_[start + i];
                dst += n;
            }
            pos_ += n;
            run_left_ -= n;
            remaining -= n;
        }
        return true;
    }

    Source& source_;
    std::size_t stored_left_;
    std::size_t decoded_size_;
    std::uint8_t* window_;
    std::size_t pos_ = 0;
    std::size_t run_left_ = 0;
    std::size_t distance_ = 0;
    std::uint8_t token_ = 0;
    bool need_offset_ = false;
};

}  // namespace pocketxp::vfs::lz4
