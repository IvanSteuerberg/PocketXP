// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pocketxp {
namespace vfs {

// ---------------------------------------------------------------------------
// Error codes
// ---------------------------------------------------------------------------

enum class VfsError : std::uint8_t {
    Ok = 0,
    NotFound,
    InvalidPath,
    IoError,
    CorruptArchive,
    Unsupported,
};

inline const char* vfs_error_string(VfsError err) noexcept {
    switch (err) {
        case VfsError::Ok:
            return "ok";
        case VfsError::NotFound:
            return "not found";
        case VfsError::InvalidPath:
            return "invalid path";
        case VfsError::IoError:
            return "i/o error";
        case VfsError::CorruptArchive:
            return "corrupt archive";
        case VfsError::Unsupported:
            return "unsupported";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// Archive metadata enums
// ---------------------------------------------------------------------------

enum class VfsAssetType : std::uint8_t {
    Raw = 0,
    TexPica = 1,
    AudAdpcm = 2,
    ScriptPatch = 3,
};

enum class VfsCompression : std::uint8_t {
    None = 0,
    Lz4 = 1,
};

// ---------------------------------------------------------------------------
// Little-endian byte helpers
// ---------------------------------------------------------------------------

namespace detail {

inline std::uint16_t read_le16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                      (static_cast<std::uint16_t>(p[1]) << 8));
}

inline std::uint32_t read_le32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t read_le64(const std::uint8_t* p) noexcept {
    return static_cast<std::uint64_t>(read_le32(p)) |
           (static_cast<std::uint64_t>(read_le32(p + 4)) << 32);
}

inline void write_le16(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

inline void write_le32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

inline void write_le64(std::uint8_t* p, std::uint64_t v) noexcept {
    write_le32(p, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
    write_le32(p + 4, static_cast<std::uint32_t>((v >> 32) & 0xFFFFFFFFu));
}

}  // namespace detail

// ---------------------------------------------------------------------------
// Path helpers
// ---------------------------------------------------------------------------

inline char vfs_ascii_lower(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

inline bool vfs_is_ascii_upper(char c) noexcept {
    return c >= 'A' && c <= 'Z';
}

// Normalizes a logical VFS path:
//   * backslashes become forward slashes
//   * leading '/' and './' segments are removed
//   * duplicate slashes are collapsed
//   * '.' segments are dropped
//   * '..' segments are rejected (path traversal)
//   * ASCII letters are lowercased
//   * empty results (e.g. "" or ".") are rejected
// Returns true and fills `out` when the path is valid.
inline bool normalize_vfs_path(const std::string& input, std::string& out) {
    out.clear();
    std::string segment;
    std::size_t i = 0;
    const std::size_t n = input.size();
    while (i < n) {
        const char c = input[i];
        if (c == '\\' || c == '/') {
            ++i;
            continue;
        }
        segment.clear();
        while (i < n) {
            const char d = input[i];
            if (d == '\\' || d == '/') {
                break;
            }
            if (d == '\0') {
                out.clear();
                return false;
            }
            segment.push_back(vfs_ascii_lower(d));
            ++i;
        }
        if (segment.empty() || segment == ".") {
            continue;
        }
        if (segment == "..") {
            out.clear();
            return false;
        }
        if (!out.empty()) {
            out.push_back('/');
        }
        out += segment;
    }
    if (out.empty()) {
        return false;
    }
    return true;
}

// Normalizes an extension used with find_with_extensions: lowercases ASCII,
// ensures a single leading '.', and rejects empty / path-bearing values.
// Returns an empty string when the extension is invalid.
inline std::string normalize_vfs_extension(const std::string& ext) {
    std::string lowered;
    lowered.reserve(ext.size() + 1);
    for (char c : ext) {
        if (c == '\0' || c == '/' || c == '\\') {
            return std::string();
        }
        lowered.push_back(vfs_ascii_lower(c));
    }
    if (lowered.empty() || lowered == "." || lowered == "..") {
        return std::string();
    }
    if (lowered[0] != '.') {
        lowered.insert(lowered.begin(), '.');
    }
    if (lowered.size() == 1) {
        return std::string();
    }
    return lowered;
}

// ---------------------------------------------------------------------------
// Hashing
// ---------------------------------------------------------------------------

inline constexpr std::uint64_t kFnv1a64OffsetBasis = 14695981039346656037ULL;
inline constexpr std::uint64_t kFnv1a64Prime = 1099511628211ULL;

inline std::uint64_t fnv1a_64(const void* data, std::size_t len) noexcept {
    const std::uint8_t* bytes = static_cast<const std::uint8_t*>(data);
    std::uint64_t hash = kFnv1a64OffsetBasis;
    for (std::size_t i = 0; i < len; ++i) {
        hash ^= static_cast<std::uint64_t>(bytes[i]);
        hash *= kFnv1a64Prime;
    }
    return hash;
}

inline std::uint64_t fnv1a_64(const std::string& text) noexcept {
    return fnv1a_64(text.data(), text.size());
}

// ---------------------------------------------------------------------------
// Entry description
// ---------------------------------------------------------------------------

struct VfsEntry {
    // Normalized logical path (lowercase, forward slashes, no leading './').
    std::string path;
    // Logical (uncompressed) payload size in bytes.
    std::uint64_t size = 0;
    VfsAssetType asset_type = VfsAssetType::Raw;
    VfsCompression compression = VfsCompression::None;
    std::uint16_t flags = 0;
    // Byte offset of the stored payload inside its backing archive (0 when the
    // source has no single backing offset, as with loose directories).
    std::uint64_t data_offset = 0;
    // Payload size as stored on disk (compressed size for LZ4 entries).
    std::uint32_t stored_size = 0;
};

// ---------------------------------------------------------------------------
// Virtual filesystem interface
// ---------------------------------------------------------------------------

class IVfs {
public:
    virtual ~IVfs() = default;

    // Returns true when `path` resolves to an asset. Invalid paths return false.
    virtual bool exists(const std::string& path) const = 0;

    // Resolves `path` and fills `out`. Returns VfsError::InvalidPath when the
    // path cannot be normalized.
    virtual VfsError stat(const std::string& path, VfsEntry& out) const = 0;

    // Reads the full (decompressed) payload of `path` into `out`. On failure
    // `out` is left empty.
    virtual VfsError read_file(const std::string& path, std::vector<std::uint8_t>& out) const = 0;

    // Returns every entry whose normalized path equals `prefix` or starts with
    // `prefix + "/"`. An empty prefix lists all entries. Output is sorted by
    // path and free of duplicates.
    virtual std::vector<VfsEntry> list_prefix(const std::string& prefix) const = 0;

    // Resolves an extension-agnostic logical path. Checks the exact normalized
    // path first, then appends each extension in priority order (e.g.
    // {".png", ".jpg", ".gif", ".bmp"}). Returns the normalized resolved path
    // or an empty string when nothing matches.
    virtual std::string find_with_extensions(const std::string& logical_path,
                                             const std::vector<std::string>& extensions) const {
        std::string norm;
        if (!normalize_vfs_path(logical_path, norm)) {
            return std::string();
        }
        if (exists(norm)) {
            return norm;
        }
        for (const std::string& ext : extensions) {
            const std::string ne = normalize_vfs_extension(ext);
            if (ne.empty()) {
                continue;
            }
            const std::string candidate = norm + ne;
            if (exists(candidate)) {
                return candidate;
            }
        }
        return std::string();
    }
};

}  // namespace vfs
}  // namespace pocketxp
