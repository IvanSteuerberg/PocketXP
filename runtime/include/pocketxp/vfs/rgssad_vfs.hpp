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

// Reader for RGSSAD version 1 (RMXP/VX-era sequential layout) and version 3
// (VX Ace-era random-access layout) archives.
//
// On-disk layout:
//   magic "RGSSAD\0" (7 bytes) + version (uint8: 1 or 3)
//
// Version 1: entries follow the header back to back until EOF.
//     name_len  = u32_le ^ advance(key)
//     name[i]   = u8     ^ (advance(key) & 0xFF)
//     file_size = u32_le ^ advance(key)
//     payload   = file_size bytes XOR-encrypted with the key state at entry
//                 start, consuming one little-endian u32 per 4-byte block.
//   `key` starts at 0xDEADCAFE and advances via key = key * 7 + 3, where each
//   advance() returns the value *before* the update.
//
// Version 3: header continues with u32_le `raw_key`; base_key = raw_key * 9 + 3.
//   An entry table follows, terminated by an entry whose decoded offset is 0:
//     offset    = u32_le ^ base_key   (payload location, absolute)
//     file_size = u32_le ^ base_key
//     entry_key = u32_le ^ base_key
//     name_len  = u32_le ^ base_key
//     name[i]   = u8     ^ byte (i % 4) of base_key (little-endian order)
//   Each payload lives at `offset` and is decrypted with `entry_key` using
//   the same key = key * 7 + 3 little-endian stream as version 1.
//
// Any other version (including 2) is rejected as Unsupported.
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
