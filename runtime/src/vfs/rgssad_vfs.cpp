// SPDX-License-Identifier: MIT
#include "pocketxp/vfs/rgssad_vfs.hpp"

#include <algorithm>
#include <climits>
#include <cstring>
#include <utility>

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

bool seek_file(std::FILE* file, std::uint64_t offset) {
    if (offset > static_cast<std::uint64_t>(LONG_MAX)) {
        return false;
    }
    return std::fseek(file, static_cast<long>(offset), SEEK_SET) == 0;
}

bool read_at(std::FILE* file, std::uint64_t offset, std::uint8_t* dst, std::size_t size) {
    if (size == 0) {
        return true;
    }
    if (!seek_file(file, offset)) {
        return false;
    }
    return std::fread(dst, 1, size, file) == size;
}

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
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        return VfsError::IoError;
    }
    const long end_pos = std::ftell(file);
    if (end_pos < 0) {
        std::fclose(file);
        return VfsError::IoError;
    }
    if (std::fseek(file, 0, SEEK_SET) != 0) {
        std::fclose(file);
        return VfsError::IoError;
    }
    const std::uint64_t file_length = static_cast<std::uint64_t>(end_pos);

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
    if (version != 1 && version != 2) {
        return fail(VfsError::Unsupported);
    }

    std::uint32_t key = kInitialKey;
    std::uint64_t pos = 8;
    std::unordered_map<std::string, Entry> entries;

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
            const std::uint8_t mask = static_cast<std::uint8_t>(rgssad_advance(key) & 0xFFu);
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

        // Filenames in archives are not trusted; reject NUL bytes and traversal.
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
