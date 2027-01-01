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
    // Collect and sort child names so that insertion into the case-insensitive
    // index is deterministic regardless of readdir() order.
    std::vector<std::string> names;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        const char* name = ent->d_name;
        if (name == nullptr || std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) {
            continue;
        }
        names.emplace_back(name);
    }
    closedir(dir);
    std::sort(names.begin(), names.end());

    for (const std::string& name : names) {
        const std::string real_child = join_os_path(real_dir, name);
        struct stat st;
        if (::stat(real_child.c_str(), &st) != 0) {
            continue;
        }
        const std::string logical =
            logical_prefix.empty() ? std::string(name) : logical_prefix + "/" + name;
        std::string norm;
        if (!normalize_vfs_path(logical, norm)) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (depth < kMaxScanDepth) {
                scan_dir(real_child, norm, depth + 1);
            }
        } else if (S_ISREG(st.st_mode)) {
            FileInfo info;
            info.real_path = real_child;
            info.size = st.st_size > 0 ? static_cast<std::uint64_t>(st.st_size) : 0;
            // Names are visited in sorted order, so the first match for
            // duplicate case-insensitive names is deterministic.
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
