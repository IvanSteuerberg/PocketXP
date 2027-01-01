// SPDX-License-Identifier: MIT
#include "pocketxp/vfs/loose_dir_vfs.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

namespace pocketxp {
namespace vfs {

namespace {

constexpr int kMaxScanDepth = 32;

std::string join_os_path(const std::string& base, const std::string& name) {
    if (base.empty()) {
        return name;
    }
    const char back = base[base.size() - 1];
    if (back == '/' || back == '\\') {
        return base + name;
    }
    return base + "/" + name;
}

}  // namespace

VfsEntry LooseDirVfs::make_entry(const std::string& norm_path, const FileInfo& info) {
    if (!info.size_known) {
        struct stat st;
        if (::stat(info.real_path.c_str(), &st) == 0 && st.st_size > 0) {
            info.size = static_cast<std::uint64_t>(st.st_size);
        }
        info.size_known = true;
    }
    VfsEntry entry;
    entry.path = norm_path;
    entry.size = info.size;
    entry.asset_type = VfsAssetType::Raw;
    entry.compression = VfsCompression::None;
    entry.flags = 0;
    entry.data_offset = 0;
    entry.stored_size =
        info.size > 0xFFFFFFFFULL ? 0xFFFFFFFFu : static_cast<std::uint32_t>(info.size);
    return entry;
}

LooseDirVfs::LooseDirVfs() = default;

LooseDirVfs::~LooseDirVfs() = default;

VfsError LooseDirVfs::mount(const std::string& root_dir) {
    files_.clear();
    root_.clear();
    mounted_ = false;

    if (root_dir.empty()) {
        return VfsError::InvalidPath;
    }
    std::string cleaned = root_dir;
    while (cleaned.size() > 1 && (cleaned.back() == '/' || cleaned.back() == '\\')) {
        cleaned.pop_back();
    }

    DIR* probe = opendir(cleaned.c_str());
    if (probe == nullptr) {
        return VfsError::IoError;
    }
    closedir(probe);

    root_ = cleaned;
    scan_dir(root_, std::string(), 0);
    mounted_ = true;
    return VfsError::Ok;
}

void LooseDirVfs::scan_dir(const std::string& real_dir, const std::string& logical_prefix,
                           int depth) {
    DIR* dir = opendir(real_dir.c_str());
    if (dir == nullptr) {
        return;
    }
    // Collect and sort child names + d_type so insertion into the
    // case-insensitive index is deterministic and avoids per-file stat() calls
    // on large directories when dirent::d_type is populated.
    struct DirItem {
        std::string name;
        unsigned char d_type = 0;
    };
    std::vector<DirItem> items;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        const char* name = ent->d_name;
        if (name == nullptr || std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) {
            continue;
        }
        DirItem item;
        item.name = name;
#if defined(_DIRENT_HAVE_D_TYPE) || defined(DT_DIR)
        item.d_type = ent->d_type;
#endif
        items.push_back(std::move(item));
    }
    closedir(dir);
    std::sort(items.begin(), items.end(),
              [](const DirItem& a, const DirItem& b) { return a.name < b.name; });

    for (const DirItem& item : items) {
        const std::string real_child = join_os_path(real_dir, item.name);
        bool is_dir = false;
        bool is_reg = false;
        std::uint64_t known_size = 0;
        bool size_known = false;

#if defined(DT_DIR) && defined(DT_REG)
        if (item.d_type == DT_DIR) {
            is_dir = true;
        } else if (item.d_type == DT_REG) {
            is_reg = true;
        } else
#endif
        {
            struct stat st;
            if (::stat(real_child.c_str(), &st) != 0) {
                continue;
            }
            is_dir = S_ISDIR(st.st_mode);
            is_reg = S_ISREG(st.st_mode);
            known_size = st.st_size > 0 ? static_cast<std::uint64_t>(st.st_size) : 0;
            size_known = true;
        }

        const std::string logical =
            logical_prefix.empty() ? item.name : logical_prefix + "/" + item.name;
        std::string norm;
        if (!normalize_vfs_path(logical, norm)) {
            continue;
        }
        if (is_dir) {
            if (depth < kMaxScanDepth) {
                scan_dir(real_child, norm, depth + 1);
            }
        } else if (is_reg) {
            FileInfo info;
            info.real_path = real_child;
            info.size = known_size;
            info.size_known = size_known;
            files_.emplace(std::move(norm), std::move(info));
        }
    }
}

const LooseDirVfs::FileInfo* LooseDirVfs::find_file(const std::string& normalized_path) const {
    const auto it = files_.find(normalized_path);
    if (it == files_.end()) {
        return nullptr;
    }
    return &it->second;
}

bool LooseDirVfs::exists(const std::string& path) const {
    if (!mounted_) {
        return false;
    }
    std::string norm;
    if (!normalize_vfs_path(path, norm)) {
        return false;
    }
    return find_file(norm) != nullptr;
}

VfsError LooseDirVfs::stat(const std::string& path, VfsEntry& out) const {
    out = VfsEntry{};
    if (!mounted_) {
        return VfsError::NotFound;
    }
    std::string norm;
    if (!normalize_vfs_path(path, norm)) {
        return VfsError::InvalidPath;
    }
    const FileInfo* info = find_file(norm);
    if (info == nullptr) {
        return VfsError::NotFound;
    }
    out = make_entry(norm, *info);
    return VfsError::Ok;
}

VfsError LooseDirVfs::read_file(const std::string& path, std::vector<std::uint8_t>& out) const {
    out.clear();
    if (!mounted_) {
        return VfsError::NotFound;
    }
    std::string norm;
    if (!normalize_vfs_path(path, norm)) {
        return VfsError::InvalidPath;
    }
    const FileInfo* info = find_file(norm);
    if (info == nullptr) {
        return VfsError::NotFound;
    }

    std::FILE* file = std::fopen(info->real_path.c_str(), "rb");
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
    const std::size_t size = static_cast<std::size_t>(end_pos);
    out.resize(size);
    if (size > 0) {
        const std::size_t got = std::fread(out.data(), 1, size, file);
        if (got != size) {
            std::fclose(file);
            out.clear();
            return VfsError::IoError;
        }
    }
    std::fclose(file);
    return VfsError::Ok;
}

std::vector<VfsEntry> LooseDirVfs::list_prefix(const std::string& prefix) const {
    std::vector<VfsEntry> results;
    if (!mounted_) {
        return results;
    }
    std::string norm_prefix;
    const bool all = prefix.empty();
    if (!all && !normalize_vfs_path(prefix, norm_prefix)) {
        return results;
    }

    results.reserve(files_.size());
    for (const auto& item : files_) {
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
