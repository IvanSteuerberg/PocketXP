// SPDX-License-Identifier: MIT
#include "pocketxp/vfs/composite_vfs.hpp"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace pocketxp {
namespace vfs {

void CompositeVfs::mount(const IVfs* store) {
    if (store != nullptr && store != this) {
        mounts_.push_back(store);
    }
}

bool CompositeVfs::exists(const std::string& path) const {
    if (mounts_.empty()) {
        return false;
    }
    std::string norm;
    if (!normalize_vfs_path(path, norm)) {
        return false;
    }
    for (const IVfs* store : mounts_) {
        if (store->exists(norm)) {
            return true;
        }
    }
    return false;
}

VfsError CompositeVfs::stat(const std::string& path, VfsEntry& out) const {
    const IVfs* source = nullptr;
    return stat_with_source(path, out, source);
}

VfsError CompositeVfs::stat_with_source(const std::string& path, VfsEntry& out,
                                        const IVfs*& source) const {
    source = nullptr;
    out = VfsEntry{};
    if (mounts_.empty()) {
        return VfsError::NotFound;
    }
    std::string norm;
    if (!normalize_vfs_path(path, norm)) {
        return VfsError::InvalidPath;
    }
    VfsError first_error = VfsError::Ok;
    for (const IVfs* store : mounts_) {
        VfsEntry candidate;
        const VfsError err = store->stat(norm, candidate);
        if (err == VfsError::Ok) {
            source = store;
            out = std::move(candidate);
            return VfsError::Ok;
        }
        if (err != VfsError::NotFound && first_error == VfsError::Ok) {
            first_error = err;
        }
    }
    return first_error != VfsError::Ok ? first_error : VfsError::NotFound;
}

VfsError CompositeVfs::read_file(const std::string& path,
                                 std::vector<std::uint8_t>& out) const {
    out.clear();
    if (mounts_.empty()) {
        return VfsError::NotFound;
    }
    std::string norm;
    if (!normalize_vfs_path(path, norm)) {
        return VfsError::InvalidPath;
    }
    VfsError first_error = VfsError::Ok;
    for (const IVfs* store : mounts_) {
        std::vector<std::uint8_t> candidate;
        const VfsError err = store->read_file(norm, candidate);
        if (err == VfsError::Ok) {
            out = std::move(candidate);
            return VfsError::Ok;
        }
        if (err != VfsError::NotFound && first_error == VfsError::Ok) {
            first_error = err;
        }
    }
    return first_error != VfsError::Ok ? first_error : VfsError::NotFound;
}

std::vector<VfsEntry> CompositeVfs::list_prefix(const std::string& prefix) const {
    std::vector<VfsEntry> results;
    if (mounts_.empty()) {
        return results;
    }
    std::string norm_prefix;
    const bool all = prefix.empty();
    if (!all && !normalize_vfs_path(prefix, norm_prefix)) {
        return results;
    }
    const std::string& query = all ? prefix : norm_prefix;

    std::unordered_set<std::string> seen;
    for (const IVfs* store : mounts_) {
        const std::vector<VfsEntry> local = store->list_prefix(query);
        for (const VfsEntry& entry : local) {
            if (seen.insert(entry.path).second) {
                results.push_back(entry);
            }
        }
    }
    std::sort(results.begin(), results.end(),
              [](const VfsEntry& a, const VfsEntry& b) { return a.path < b.path; });
    return results;
}

std::string CompositeVfs::find_with_extensions(
    const std::string& logical_path, const std::vector<std::string>& extensions) const {
    if (mounts_.empty()) {
        return std::string();
    }
    std::string norm;
    if (!normalize_vfs_path(logical_path, norm)) {
        return std::string();
    }
    std::vector<std::string> norm_exts;
    norm_exts.reserve(extensions.size());
    for (const std::string& ext : extensions) {
        const std::string ne = normalize_vfs_extension(ext);
        if (!ne.empty()) {
            norm_exts.push_back(ne);
        }
    }
    // Store priority first, then exact name, then extension order.
    for (const IVfs* store : mounts_) {
        if (store->exists(norm)) {
            return norm;
        }
        for (const std::string& ext : norm_exts) {
            const std::string candidate = norm + ext;
            if (store->exists(candidate)) {
                return candidate;
            }
        }
    }
    return std::string();
}

}  // namespace vfs
}  // namespace pocketxp
