// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "pocketxp/vfs/vfs.hpp"

namespace pocketxp {
namespace vfs {

// Loose directory store backed by the host/3DS filesystem.
//
// `mount()` recursively scans the directory once and builds an in-memory
// `normalized_path -> real_path` index so later opens never walk FAT32 again.
// Directory traversal uses portable `<dirent.h>` + `stat()` and file reads use
// `FILE*`, which are available on both desktop glibc/mingw and devkitARM
// newlib. Lookups are case-insensitive and extension-aware via the IVfs
// helpers.
class LooseDirVfs final : public IVfs {
public:
    LooseDirVfs();
    ~LooseDirVfs() override;
    LooseDirVfs(const LooseDirVfs&) = delete;
    LooseDirVfs& operator=(const LooseDirVfs&) = delete;

    // Scans `root_dir` recursively. Returns VfsError::InvalidPath for an empty
    // root and VfsError::IoError when the directory cannot be opened.
    VfsError mount(const std::string& root_dir);

    bool is_mounted() const noexcept { return mounted_; }
    const std::string& root() const noexcept { return root_; }
    std::size_t entry_count() const noexcept { return files_.size(); }

    bool exists(const std::string& path) const override;
    VfsError stat(const std::string& path, VfsEntry& out) const override;
    VfsError read_file(const std::string& path, std::vector<std::uint8_t>& out) const override;
    std::vector<VfsEntry> list_prefix(const std::string& prefix) const override;

private:
    struct FileInfo {
        std::string real_path;
        mutable std::uint64_t size = 0;
        mutable bool size_known = false;
    };

    static VfsEntry make_entry(const std::string& norm_path, const FileInfo& info);
    void scan_dir(const std::string& real_dir, const std::string& logical_prefix, int depth);
    const FileInfo* find_file(const std::string& normalized_path) const;

    std::unordered_map<std::string, FileInfo> files_;
    std::string root_;
    bool mounted_ = false;
};

}  // namespace vfs
}  // namespace pocketxp
