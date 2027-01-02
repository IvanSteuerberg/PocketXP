// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pocketxp::vfs {

struct SaveBackupEntry {
    std::string filename;          // Entry filename inside save_dir (e.g. "Save1.rxdata.bak1")
    std::string full_path;         // Full filesystem path
    std::string primary_name;      // Primary save filename (e.g. "Save1.rxdata")
    std::uint64_t size_bytes = 0;  // Regular file size in bytes
    std::int64_t mtime_epoch = 0;  // Last modification timestamp (Unix epoch seconds)
    std::uint8_t backup_slot = 0;  // 0 = live primary, 1..3 = .bak1..3, 254 = .pre_restore.bak
    bool is_backup = false;        // True for .bak1..3 and .pre_restore.bak
    bool is_pre_restore = false;   // True specifically for .pre_restore.bak (undo snapshot)
};

// Crash-safe discovery and 100% reversible atomic restoration of save backups (.bak1..3 + .pre_restore.bak).
class SaveBackupManager {
public:
    // Lists live primary saves and backup snapshots inside `save_dir`, sorted by primary save
    // name and slot order (live -> .bak1 -> .bak2 -> .bak3 -> .pre_restore.bak).
    static std::vector<SaveBackupEntry> list_backups(const std::string& save_dir);

    // Atomically restores `backup_filename` (a .bak1..3 or .pre_restore.bak entry inside `save_dir`)
    // over its primary save. The current live primary save (if present) is stashed safely into
    // `<primary>.pre_restore.bak` so any restore is 100% reversible.
    static bool restore_backup(const std::string& save_dir,
                               const std::string& backup_filename,
                               std::string* out_error = nullptr);

    static std::string format_timestamp(std::int64_t mtime_epoch);
    static std::string format_size(std::uint64_t size_bytes);
};

}  // namespace pocketxp::vfs
