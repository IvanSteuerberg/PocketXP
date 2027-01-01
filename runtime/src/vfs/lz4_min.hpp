// SPDX-License-Identifier: MIT
#pragma once

// Minimal, self-contained LZ4 block-format codec (no frame format, no
// dependencies beyond the C++17 standard library). Used for `.pxp` payloads
// with `compression == 1` and for synthetic test fixtures.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace pocketxp {
namespace vfs {
namespace lz4 {

// Upper bound for a compressed block produced by compress_block().
inline std::size_t compress_bound(std::size_t src_size) noexcept {
    return src_size + (src_size / 255u) + 16u;
}

// Decodes one raw LZ4 block from [src, src + src_size) into `dst`.
// Writes the number of produced bytes to `out_size`. Returns false on any
// malformed input or when the output would exceed `dst_capacity`.
inline bool decompress_block(const std::uint8_t* src, std::size_t src_size, std::uint8_t* dst,
                             std::size_t dst_capacity, std::size_t& out_size) noexcept {
    out_size = 0;
    if (src_size > 0 && src == nullptr) {
        return false;
    }
    if (dst_capacity > 0 && dst == nullptr) {
        return false;
    }

    std::size_t ip = 0;
    std::size_t op = 0;
    while (ip < src_size) {
        const std::uint8_t token = src[ip++];

        // Literal length.
        std::size_t lit_len = static_cast<std::size_t>(token >> 4);
        if (lit_len == 15) {
            std::uint8_t add = 0;
            do {
                if (ip >= src_size) {
                    return false;
                }
                add = src[ip++];
                lit_len += static_cast<std::size_t>(add);
                if (lit_len > dst_capacity) {
                    return false;
                }
            } while (add == 255);
        }
        if (lit_len > src_size - ip) {
            return false;
        }
        if (lit_len > dst_capacity - op) {
            return false;
        }
        if (lit_len > 0) {
            std::memcpy(dst + op, src + ip, lit_len);
        }
        ip += lit_len;
        op += lit_len;

        // A sequence with no following match terminates the block.
        if (ip == src_size) {
            break;
        }
        if (src_size - ip < 2) {
            return false;
        }
        const std::size_t offset =
            static_cast<std::size_t>(src[ip]) | (static_cast<std::size_t>(src[ip + 1]) << 8);
        ip += 2;
        if (offset == 0 || offset > op) {
            return false;
        }

        // Match length (stored minus the 4-byte minimum).
        std::size_t match_len = static_cast<std::size_t>(token & 0x0Fu);
        if (match_len == 15) {
            std::uint8_t add = 0;
            do {
                if (ip >= src_size) {
                    return false;
                }
                add = src[ip++];
                match_len += static_cast<std::size_t>(add);
                if (match_len > dst_capacity) {
                    return false;
                }
            } while (add == 255);
        }
        match_len += 4;
        if (match_len > dst_capacity - op) {
            return false;
        }

        // Byte-wise copy handles overlapping matches (offset < match_len).
        const std::size_t ref = op - offset;
        for (std::size_t i = 0; i < match_len; ++i) {
            dst[op + i] = dst[ref + i];
        }
        op += match_len;
    }

    out_size = op;
    return true;
}

// Convenience overload that allocates exactly `expected_size` bytes and fails
// if the block does not decode to that size. `out` is cleared on failure.
inline bool decompress_block(const std::uint8_t* src, std::size_t src_size,
                             std::vector<std::uint8_t>& out, std::size_t expected_size) {
    out.assign(expected_size, 0);
    std::uint8_t dummy = 0;
    std::uint8_t* dst = expected_size > 0 ? out.data() : &dummy;
    std::size_t actual = 0;
    if (!decompress_block(src, src_size, dst, expected_size, actual) || actual != expected_size) {
        out.clear();
        return false;
    }
    return true;
}

// Encodes one raw LZ4 block (greedy single-probe matcher, 4 KiB hash table).
// The output respects the standard LZ4 block end-of-block constraints: the
// last 5 bytes are literals and the last match starts at least 12 bytes
// before the end of the input. Empty input produces an empty block.
inline bool compress_block(const std::uint8_t* src, std::size_t src_size,
                           std::vector<std::uint8_t>& out) {
    out.clear();
    if (src_size == 0) {
        return true;
    }
    if (src == nullptr) {
        return false;
    }
    out.reserve(compress_bound(src_size));

    constexpr std::size_t kMinMatch = 4;
    constexpr std::size_t kLastLiterals = 5;
    constexpr std::size_t kMfLimit = 12;
    constexpr std::size_t kHashBits = 12;
    constexpr std::size_t kHashSize = std::size_t(1) << kHashBits;
    constexpr std::size_t kMaxOffset = 65535;
    constexpr std::size_t kNoPos = static_cast<std::size_t>(-1);

    std::vector<std::size_t> table(kHashSize, kNoPos);

    auto read_u32 = [src](std::size_t pos) -> std::uint32_t {
        return static_cast<std::uint32_t>(src[pos]) |
               (static_cast<std::uint32_t>(src[pos + 1]) << 8) |
               (static_cast<std::uint32_t>(src[pos + 2]) << 16) |
               (static_cast<std::uint32_t>(src[pos + 3]) << 24);
    };
    auto hash_pos = [&read_u32](std::size_t pos) -> std::size_t {
        const std::uint32_t v = read_u32(pos);
        return static_cast<std::size_t>((v * 2654435761u) >> (32u - kHashBits));
    };
    auto emit_extra_length = [&out](std::size_t len) {
        while (len >= 255) {
            out.push_back(255);
            len -= 255;
        }
        out.push_back(static_cast<std::uint8_t>(len));
    };
    auto emit_sequence = [&](std::size_t lit_start, std::size_t lit_len, std::size_t offset,
                             std::size_t match_len) {
        const std::size_t token_pos = out.size();
        out.push_back(0);
        const std::uint8_t lit_nib =
            lit_len < 15 ? static_cast<std::uint8_t>(lit_len) : static_cast<std::uint8_t>(15);
        std::uint8_t match_nib = 0;
        if (match_len != 0) {
            const std::size_t ml = match_len - kMinMatch;
            match_nib = ml < 15 ? static_cast<std::uint8_t>(ml) : static_cast<std::uint8_t>(15);
        }
        out[token_pos] = static_cast<std::uint8_t>((lit_nib << 4) | match_nib);
        if (lit_len >= 15) {
            emit_extra_length(lit_len - 15);
        }
        if (lit_len > 0) {
            out.insert(out.end(), src + lit_start, src + lit_start + lit_len);
        }
        if (match_len != 0) {
            out.push_back(static_cast<std::uint8_t>(offset & 0xFFu));
            out.push_back(static_cast<std::uint8_t>((offset >> 8) & 0xFFu));
            if (match_len - kMinMatch >= 15) {
                emit_extra_length(match_len - kMinMatch - 15);
            }
        }
    };

    std::size_t anchor = 0;
    if (src_size >= kMfLimit + 1) {
        const std::size_t match_limit = src_size - kMfLimit;
        const std::size_t match_end_limit = src_size - kLastLiterals;
        std::size_t ip = 1;
        while (ip <= match_limit) {
            const std::size_t h = hash_pos(ip);
            const std::size_t ref = table[h];
            table[h] = ip;
            if (ref != kNoPos && ip > ref && ip - ref <= kMaxOffset &&
                read_u32(ref) == read_u32(ip)) {
                std::size_t match_len = kMinMatch;
                while (ip + match_len < match_end_limit &&
                       src[ref + match_len] == src[ip + match_len]) {
                    ++match_len;
                }
                emit_sequence(anchor, ip - anchor, ip - ref, match_len);
                ip += match_len;
                anchor = ip;
                // Populate one entry near the end of the match for better ratio.
                if (ip >= 2 && ip - 2 <= match_limit) {
                    table[hash_pos(ip - 2)] = ip - 2;
                }
            } else {
                ++ip;
            }
        }
    }
    emit_sequence(anchor, src_size - anchor, 0, 0);
    return true;
}

}  // namespace lz4
}  // namespace vfs
}  // namespace pocketxp
