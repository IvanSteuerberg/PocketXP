// SPDX-License-Identifier: MIT
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "pocketxp/vfs/rgssad_vfs.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

#include "vfs_file_io.hpp"

namespace pocketxp {
namespace vfs {

namespace {

constexpr std::uint32_t kMaxNameLength = 4096;

// Multiplies the key by 7 and adds 3; returns the previous key value.
inline std::uint32_t rgssad_advance(std::uint32_t& key) noexcept {
    const std::uint32_t old = key;
    key = key * 7u + 3u;
    return old;
}

inline void rgssad_apply_stream(std::uint8_t* data, std::size_t size, std::uint32_t key) noexcept {
    std::size_t i = 0;
    while (i < size) {
        const std::uint32_t word = rgssad_advance(key);
        for (int b = 0; b < 4 && i < size; ++b, ++i) {
            data[i] ^= static_cast<std::uint8_t>((word >> (8 * b)) & 0xFFu);
        }
    }
}

using detail::read_at;

}  // namespace

RgssadVfs::RgssadVfs() = default;

RgssadVfs::~RgssadVfs() {
    close();
}

void RgssadVfs::close() noexcept {
    if (file_ != nullptr) {
        std::fclose(file_);
        file_ = nullptr;
    }
    entries_.clear();
    version_ = 0;
    file_length_ = 0;
}

VfsError RgssadVfs::open(const std::string& archive_path) {
    close();
    if (archive_path.empty()) {
        return VfsError::InvalidPath;
    }

    std::FILE* file = std::fopen(archive_path.c_str(), "rb");
    if (file == nullptr) {
        return VfsError::IoError;
    }
    std::uint64_t file_length = 0;
    if (!detail::file_length(file, file_length)) {
        std::fclose(file);
        return VfsError::IoError;
    }

    const auto fail = [&](VfsError err) {
        std::fclose(file);
        return err;
    };

    if (file_length < 8) {
        return fail(VfsError::CorruptArchive);
    }
    std::uint8_t header[8];
    if (std::fread(header, 1, sizeof(header), file) != sizeof(header)) {
        return fail(VfsError::IoError);
    }
    static const std::uint8_t kMagic[7] = {'R', 'G', 'S', 'S', 'A', 'D', 0x00};
    if (std::memcmp(header, kMagic, sizeof(kMagic)) != 0) {
        return fail(VfsError::CorruptArchive);
    }
    const std::uint8_t version = header[7];
    if (version != 1 && version != 3) {
        return fail(VfsError::Unsupported);
    }

    std::unordered_map<std::string, Entry> entries;

    if (version == 3) {
        // Random-access layout: header continues with a raw key; entry table
        // records are each XOR-obfuscated with base_key and terminated by an
        // entry whose decoded offset is 0.
        if (file_length < 12) {
            return fail(VfsError::CorruptArchive);
        }
        std::uint8_t raw[4];
        if (!read_at(file, 8, raw, sizeof(raw))) {
            return fail(VfsError::IoError);
        }
        const std::uint32_t raw_key = detail::read_le32(raw);
        const std::uint32_t base_key = raw_key * 9u + 3u;
        const std::uint8_t key_bytes[4] = {
            static_cast<std::uint8_t>(base_key & 0xFFu),
            static_cast<std::uint8_t>((base_key >> 8) & 0xFFu),
            static_cast<std::uint8_t>((base_key >> 16) & 0xFFu),
            static_cast<std::uint8_t>((base_key >> 24) & 0xFFu),
        };

        std::uint64_t pos = 12;
        for (;;) {
            if (file_length - pos < 4) {
                return fail(VfsError::CorruptArchive);  // missing terminator
            }
            if (!read_at(file, pos, raw, sizeof(raw))) {
                return fail(VfsError::IoError);
            }
            pos += 4;
            const std::uint32_t offset = detail::read_le32(raw) ^ base_key;
            if (offset == 0) {
                break;  // end-of-table marker
            }
            if (file_length - pos < 12) {
                return fail(VfsError::CorruptArchive);
            }
            std::uint8_t entry_header[12];
            if (!read_at(file, pos, entry_header, sizeof(entry_header))) {
                return fail(VfsError::IoError);
            }
            pos += 12;
            const std::uint32_t file_size = detail::read_le32(entry_header) ^ base_key;
            const std::uint32_t entry_key = detail::read_le32(entry_header + 4) ^ base_key;
            const std::uint32_t name_len =
                detail::read_le32(entry_header + 8) ^ base_key;

            const std::uint64_t data_offset = offset;
            if (data_offset > file_length ||
                static_cast<std::uint64_t>(file_size) > file_length - data_offset) {
                return fail(VfsError::CorruptArchive);
            }
            if (name_len == 0 || name_len > kMaxNameLength ||
                static_cast<std::uint64_t>(name_len) > file_length - pos) {
                return fail(VfsError::CorruptArchive);
            }

            std::string name(name_len, '\0');
            if (!read_at(file, pos, reinterpret_cast<std::uint8_t*>(&name[0]), name_len)) {
                return fail(VfsError::IoError);
            }
            pos += name_len;
            for (std::uint32_t i = 0; i < name_len; ++i) {
                name[i] = static_cast<char>(static_cast<std::uint8_t>(name[i]) ^
                                            key_bytes[i & 3u]);
            }

            // Filenames in archives are not trusted; reject NUL bytes and
            // traversal.
            if (name.find('\0') != std::string::npos) {
                return fail(VfsError::CorruptArchive);
            }
            std::string norm;
            if (!normalize_vfs_path(name, norm)) {
                return fail(VfsError::CorruptArchive);
            }

            Entry entry;
            entry.data_offset = data_offset;
            entry.file_size = file_size;
            entry.entry_key = entry_key;
            entries.emplace(std::move(norm), entry);
        }
    } else {
        // Sequential layout: entries follow the header back to back until EOF.
        std::uint32_t key = kInitialKey;
        std::uint64_t pos = 8;

        while (pos < file_length) {
            if (file_length - pos < 4) {
                return fail(VfsError::CorruptArchive);
            }
            std::uint8_t raw[4];
            if (!read_at(file, pos, raw, sizeof(raw))) {
                return fail(VfsError::IoError);
            }
            pos += 4;
            const std::uint32_t name_len = detail::read_le32(raw) ^ rgssad_advance(key);
            if (name_len == 0 || name_len > kMaxNameLength) {
                return fail(VfsError::CorruptArchive);
            }
            if (static_cast<std::uint64_t>(name_len) + 4 > file_length - pos) {
                return fail(VfsError::CorruptArchive);
            }

            std::string name(name_len, '\0');
            if (!read_at(file, pos, reinterpret_cast<std::uint8_t*>(&name[0]), name_len)) {
                return fail(VfsError::IoError);
            }
            pos += name_len;
            for (std::uint32_t i = 0; i < name_len; ++i) {
                const std::uint8_t mask =
                    static_cast<std::uint8_t>(rgssad_advance(key) & 0xFFu);
                name[i] = static_cast<char>(static_cast<std::uint8_t>(name[i]) ^ mask);
            }

            if (!read_at(file, pos, raw, sizeof(raw))) {
                return fail(VfsError::IoError);
            }
            pos += 4;
            const std::uint32_t file_size = detail::read_le32(raw) ^ rgssad_advance(key);
            if (static_cast<std::uint64_t>(file_size) > file_length - pos) {
                return fail(VfsError::CorruptArchive);
            }

            // Filenames in archives are not trusted; reject NUL bytes and
            // traversal.
            if (name.find('\0') != std::string::npos) {
                return fail(VfsError::CorruptArchive);
            }
            std::string norm;
            if (!normalize_vfs_path(name, norm)) {
                return fail(VfsError::CorruptArchive);
            }

            Entry entry;
            entry.data_offset = pos;
            entry.file_size = file_size;
            entry.entry_key = key;
            entries.emplace(std::move(norm), entry);

            pos += file_size;
        }
    }

    file_ = file;
    version_ = version;
    file_length_ = file_length;
    entries_ = std::move(entries);
    return VfsError::Ok;
}

VfsEntry RgssadVfs::make_entry(const std::string& norm_path, const Entry& entry) {
    VfsEntry out;
    out.path = norm_path;
    out.size = entry.file_size;
    out.asset_type = VfsAssetType::Raw;
    out.compression = VfsCompression::None;
    out.flags = 0;
    out.data_offset = entry.data_offset;
    out.stored_size = entry.file_size;
    return out;
}

const RgssadVfs::Entry* RgssadVfs::find_entry(const std::string& normalized_path) const {
    const auto it = entries_.find(normalized_path);
    if (it == entries_.end()) {
        return nullptr;
    }
    return &it->second;
}

bool RgssadVfs::exists(const std::string& path) const {
    if (file_ == nullptr) {
        return false;
    }
    std::string norm;
    if (!normalize_vfs_path(path, norm)) {
        return false;
    }
    return find_entry(norm) != nullptr;
}

VfsError RgssadVfs::stat(const std::string& path, VfsEntry& out) const {
    out = VfsEntry{};
    if (file_ == nullptr) {
        return VfsError::NotFound;
    }
    std::string norm;
    if (!normalize_vfs_path(path, norm)) {
        return VfsError::InvalidPath;
    }
    const Entry* entry = find_entry(norm);
    if (entry == nullptr) {
        return VfsError::NotFound;
    }
    out = make_entry(norm, *entry);
    return VfsError::Ok;
}

VfsError RgssadVfs::read_file(const std::string& path, std::vector<std::uint8_t>& out) const {
    out.clear();
    if (file_ == nullptr) {
        return VfsError::NotFound;
    }
    std::string norm;
    if (!normalize_vfs_path(path, norm)) {
        return VfsError::InvalidPath;
    }
    const Entry* entry = find_entry(norm);
    if (entry == nullptr) {
        return VfsError::NotFound;
    }

    out.resize(entry->file_size);
    if (entry->file_size > 0) {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!read_at(file_, entry->data_offset, out.data(), entry->file_size)) {
            out.clear();
            return VfsError::IoError;
        }
    }
    rgssad_apply_stream(out.data(), out.size(), entry->entry_key);
    return VfsError::Ok;
}

std::vector<VfsEntry> RgssadVfs::list_prefix(const std::string& prefix) const {
    std::vector<VfsEntry> results;
    if (file_ == nullptr) {
        return results;
    }
    std::string norm_prefix;
    const bool all = prefix.empty();
    if (!all && !normalize_vfs_path(prefix, norm_prefix)) {
        return results;
    }
    results.reserve(entries_.size());
    for (const auto& item : entries_) {
        const std::string& path = item.first;
        bool match = all;
        if (!all) {
            if (path == norm_prefix) {
                match = true;
            } else if (path.size() > norm_prefix.size() &&
                       path.compare(0, norm_prefix.size(), norm_prefix) == 0 &&
                       path[norm_prefix.size()] == '/') {
                match = true;
            }
        }
        if (match) {
            results.push_back(make_entry(path, item.second));
        }
    }
    std::sort(results.begin(), results.end(),
              [](const VfsEntry& a, const VfsEntry& b) { return a.path < b.path; });
    return results;
}

}  // namespace vfs
}  // namespace pocketxp
