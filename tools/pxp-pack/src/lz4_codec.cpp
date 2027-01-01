// SPDX-License-Identifier: MIT
#include "lz4_codec.hpp"

#include <algorithm>
#include <cstring>

namespace pxp_pack {
namespace {

inline constexpr std::size_t kMinMatch = 4;
inline constexpr std::size_t kLastLiterals = 5;
inline constexpr std::size_t kMfLimit = 12;
inline constexpr std::size_t kMaxDistance = 65535;
inline constexpr std::size_t kHashLog = 14;
inline constexpr std::size_t kHashSize = 1u << kHashLog;

std::uint32_t read_u32_unaligned(const std::uint8_t* p) noexcept {
    std::uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

std::uint32_t hash_u32(std::uint32_t v) noexcept {
    return (v * 2654435761u) >> (32u - kHashLog);
}

void write_extra_length(std::vector<std::uint8_t>& out, std::size_t extra) {
    while (extra >= 255) {
        out.push_back(255);
        extra -= 255;
    }
    out.push_back(static_cast<std::uint8_t>(extra));
}

}  // namespace

std::vector<std::uint8_t> lz4_compress_block(const std::uint8_t* src, std::size_t src_size) {
    std::vector<std::uint8_t> out;
    if (src == nullptr || src_size == 0) {
        return out;
    }

    out.reserve(src_size + (src_size / 255) + 16);

    if (src_size < kMfLimit + 1) {
        const std::uint8_t token = static_cast<std::uint8_t>(std::min<std::size_t>(src_size, 15) << 4);
        out.push_back(token);
        if (src_size >= 15) {
            write_extra_length(out, src_size - 15);
        }
        out.insert(out.end(), src, src + src_size);
        return out;
    }

    // Hash table stores (position + 1); 0 means empty.
    std::vector<std::uint32_t> table(kHashSize, 0);

    std::size_t anchor = 0;
    std::size_t pos = 0;
    const std::size_t match_start_limit = src_size - kMfLimit;
    const std::size_t match_end_limit = src_size - kLastLiterals;

    while (pos <= match_start_limit) {
        const std::uint32_t h = hash_u32(read_u32_unaligned(src + pos));
        const std::uint32_t ref_plus_one = table[h];
        table[h] = static_cast<std::uint32_t>(pos + 1);

        if (ref_plus_one == 0) {
            ++pos;
            continue;
        }
        const std::size_t ref = static_cast<std::size_t>(ref_plus_one - 1);
        const std::size_t distance = pos - ref;
        if (distance == 0 || distance > kMaxDistance ||
            std::memcmp(src + ref, src + pos, kMinMatch) != 0) {
            ++pos;
            continue;
        }

        // Extend match forward.
        std::size_t match_len = kMinMatch;
        while (pos + match_len < match_end_limit &&
               src[ref + match_len] == src[pos + match_len]) {
            ++match_len;
        }

        // Emit literals + match token.
        const std::size_t lit_len = pos - anchor;
        const std::size_t ml_code = match_len - kMinMatch;
        const std::uint8_t token = static_cast<std::uint8_t>(
            (std::min<std::size_t>(lit_len, 15) << 4) | std::min<std::size_t>(ml_code, 15));
        out.push_back(token);
        if (lit_len >= 15) {
            write_extra_length(out, lit_len - 15);
        }
        if (lit_len > 0) {
            out.insert(out.end(), src + anchor, src + anchor + lit_len);
        }

        // Match offset (little-endian uint16).
        out.push_back(static_cast<std::uint8_t>(distance & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((distance >> 8) & 0xFFu));

        if (ml_code >= 15) {
            write_extra_length(out, ml_code - 15);
        }

        pos += match_len;
        anchor = pos;
        if (pos <= match_start_limit && pos >= 2) {
            const std::uint32_t h_prev = hash_u32(read_u32_unaligned(src + pos - 2));
            table[h_prev] = static_cast<std::uint32_t>(pos - 1);
        }
    }

    // Emit final literals sequence (no match offset/length).
    const std::size_t last_lit_len = src_size - anchor;
    const std::uint8_t token =
        static_cast<std::uint8_t>(std::min<std::size_t>(last_lit_len, 15) << 4);
    out.push_back(token);
    if (last_lit_len >= 15) {
        write_extra_length(out, last_lit_len - 15);
    }
    out.insert(out.end(), src + anchor, src + src_size);
    return out;
}

bool lz4_decompress_block(const std::uint8_t* src,
                          std::size_t src_size,
                          std::size_t uncompressed_size,
                          std::vector<std::uint8_t>& out,
                          std::string* out_error) {
    out.clear();
    if (uncompressed_size == 0) {
        return src_size == 0;
    }
    if (src == nullptr || src_size == 0) {
        if (out_error) {
            *out_error = "LZ4 input buffer is empty";
        }
        return false;
    }

    out.resize(uncompressed_size);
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
                    if (out_error) {
                        *out_error = "LZ4 truncated literal length";
                    }
                    return false;
                }
                add = src[ip++];
                if (add > uncompressed_size - lit_len) {
                    if (out_error) {
                        *out_error = "LZ4 literal length overflow";
                    }
                    return false;
                }
                lit_len += add;
            } while (add == 255);
        }

        if (lit_len > src_size - ip || lit_len > uncompressed_size - op) {
            if (out_error) {
                *out_error = "LZ4 literals exceed buffer bounds";
            }
            return false;
        }
        if (lit_len > 0) {
            std::memcpy(out.data() + op, src + ip, lit_len);
            ip += lit_len;
            op += lit_len;
        }

        if (ip == src_size) {
            break;
        }

        // Match offset (little-endian uint16).
        if (src_size - ip < 2) {
            if (out_error) {
                *out_error = "LZ4 truncated match offset";
            }
            return false;
        }
        const std::size_t offset = static_cast<std::size_t>(src[ip]) |
                                   (static_cast<std::size_t>(src[ip + 1]) << 8);
        ip += 2;
        if (offset == 0 || offset > op) {
            if (out_error) {
                *out_error = "LZ4 invalid match offset";
            }
            return false;
        }

        // Match length.
        std::size_t match_len = static_cast<std::size_t>(token & 0x0Fu) + kMinMatch;
        if ((token & 0x0Fu) == 15) {
            std::uint8_t add = 0;
            do {
                if (ip >= src_size) {
                    if (out_error) {
                        *out_error = "LZ4 truncated match length";
                    }
                    return false;
                }
                add = src[ip++];
                if (add > uncompressed_size - match_len) {
                    if (out_error) {
                        *out_error = "LZ4 match length overflow";
                    }
                    return false;
                }
                match_len += add;
            } while (add == 255);
        }

        if (match_len > uncompressed_size - op) {
            if (out_error) {
                *out_error = "LZ4 match exceeds output buffer";
            }
            return false;
        }

        // Copy byte-by-byte to support overlapping RLE-style matches cleanly.
        const std::size_t match_start = op - offset;
        for (std::size_t i = 0; i < match_len; ++i) {
            out[op + i] = out[match_start + i];
        }
        op += match_len;
    }

    if (op != uncompressed_size) {
        if (out_error) {
            *out_error = "LZ4 output size mismatch";
        }
        return false;
    }
    return true;
}

}  // namespace pxp_pack
