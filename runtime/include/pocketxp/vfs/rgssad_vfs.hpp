// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "pocketxp/vfs/vfs.hpp"

namespace pocketxp {
namespace vfs {

// Reader for RGSSAD v1 (RMXP-era) and RGSSAD v2 (VX-era) archives.
//
// On-disk layout:
//   magic "RGSSAD\0" (7 bytes) + version (uint8: 1 or 2)
//   repeated entries until EOF:
//     name_len  = u32_le ^ advance(key)
//     name[i]   = u8     ^ (advance(key) & 0xFF)
//     file_size = u32_le ^ advance(key)
//     payload   = file_size bytes XOR-encrypted with the key state at entry
//                 start, consuming one little-endian u32 per 4-byte block.
//
// `key` starts at 0xDEADCAFE and advances via key = key * 7 + 3, where each
// advance() returns the value *before* the update.
class RgssadVfs final : public IVfs {
public:
    static constexpr std::uint32_t kInitialKey = 0xDEADCAFEu;

    RgssadVfs();
    ~RgssadVfs() override;
    RgssadVfs(const RgssadVfs&) = delete;
    RgssadVfs& operator=(const RgssadVfs&) = delete;

    // Opens and indexes an archive. On failure the VFS stays closed.
    VfsError open(const std::string& archive_path);
    void close() noexcept;

    bool is_open() const noexcept { return file_ != nullptr; }
    std::uint32_t version() const noexcept { return version_; }
    std::size_t entry_count() const noexcept { return entries_.size(); }

    bool exists(const std::string& path) const override;
    VfsError stat(const std::string& path, VfsEntry& out) const override;
    VfsError read_file(const std::string& path, std::vector<std::uint8_t>& out) const override;
    std::vector<VfsEntry> list_prefix(const std::string& prefix) const override;

private:
    struct Entry {
        std::uint64_t data_offset = 0;
        std::uint32_t file_size = 0;
        std::uint32_t entry_key = 0;
    };

    static VfsEntry make_entry(const std::string& norm_path, const Entry& entry);
    const Entry* find_entry(const std::string& normalized_path) const;

    mutable std::mutex io_mutex_;
    std::FILE* file_ = nullptr;
    std::uint32_t version_ = 0;
    std::uint64_t file_length_ = 0;
    std::unordered_map<std::string, Entry> entries_;
};

}  // namespace vfs
}  // namespace pocketxp
