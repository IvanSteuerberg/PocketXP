// SPDX-License-Identifier: MIT
#pragma once

// Internal helpers for 64-bit-safe positioned reads on stdio streams.
// Not part of the public VFS API.

#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#if !defined(_WIN32)
#include <sys/types.h>
#endif

namespace pocketxp {
namespace vfs {
namespace detail {

#if !defined(_WIN32) &&                                                                          \
    (defined(__unix__) || defined(__APPLE__) ||                                                  \
     (defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200112L) || defined(_GNU_SOURCE) ||         \
     (defined(__POSIX_VISIBLE) && __POSIX_VISIBLE >= 200112) ||                                  \
     (defined(__LARGEFILE_VISIBLE) && __LARGEFILE_VISIBLE))
#define POCKETXP_VFS_HAS_FSEEKO 1
#else
#define POCKETXP_VFS_HAS_FSEEKO 0
#endif

// Seeks to an absolute offset, using 64-bit seek primitives where available
// and rejecting offsets that do not fit the platform's file offset type.
inline bool seek_file(std::FILE* file, std::uint64_t offset) {
#if defined(_WIN32)
    if (offset > static_cast<std::uint64_t>(INT64_MAX)) {
        return false;
    }
    return _fseeki64(file, static_cast<__int64>(offset), SEEK_SET) == 0;
#elif POCKETXP_VFS_HAS_FSEEKO
    // off_t is a signed integer type (32-bit on some embedded targets, 64-bit
    // on modern desktop platforms); compute its maximum without overflow.
    constexpr std::uint64_t kOffMax =
        (static_cast<std::uint64_t>(1) << (sizeof(off_t) * 8 - 1)) - 1u;
    if (offset > kOffMax) {
        return false;
    }
    return ::fseeko(file, static_cast<off_t>(offset), SEEK_SET) == 0;
#else
    if (offset > static_cast<std::uint64_t>(LONG_MAX)) {
        return false;
    }
    return std::fseek(file, static_cast<long>(offset), SEEK_SET) == 0;
#endif
}

// Returns the total length of the stream; the position is left at the start.
inline bool file_length(std::FILE* file, std::uint64_t& out) {
#if defined(_WIN32)
    if (_fseeki64(file, 0, SEEK_END) != 0) {
        return false;
    }
    const __int64 end_pos = _ftelli64(file);
#elif POCKETXP_VFS_HAS_FSEEKO
    if (::fseeko(file, 0, SEEK_END) != 0) {
        return false;
    }
    const off_t end_pos = ::ftello(file);
#else
    if (std::fseek(file, 0, SEEK_END) != 0) {
        return false;
    }
    const long end_pos = std::ftell(file);
#endif
    if (end_pos < 0) {
        return false;
    }
    out = static_cast<std::uint64_t>(end_pos);
    return seek_file(file, 0);
}

#undef POCKETXP_VFS_HAS_FSEEKO

inline bool read_at(std::FILE* file, std::uint64_t offset, std::uint8_t* dst, std::size_t size) {
    if (size == 0) {
        return true;
    }
    if (!seek_file(file, offset)) {
        return false;
    }
    return std::fread(dst, 1, size, file) == size;
}

}  // namespace detail
}  // namespace vfs
}  // namespace pocketxp
