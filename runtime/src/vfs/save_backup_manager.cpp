// SPDX-License-Identifier: MIT
#include "pocketxp/vfs/save_backup_manager.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string_view>

#if (defined(__unix__) || defined(__APPLE__)) && !defined(__3DS__)
#include <unistd.h>
#endif

namespace pocketxp::vfs {
namespace {

constexpr std::string_view kPreRestoreSuffix = ".pre_restore.bak";

bool has_suffix(std::string_view s, std::string_view suffix) noexcept {
    return s.size() >= suffix.size() &&
           s.substr(s.size() - suffix.size()) == suffix;
}

bool has_prefix(std::string_view s, std::string_view prefix) noexcept {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool is_safe_single_filename(std::string_view name) noexcept {
    if (name.empty() || name == "." || name == "..") return false;
    for (char c : name) {
        if (c == '/' || c == '\\' || c == '\0') return false;
    }
    return true;
}

bool classify_save_filename(std::string_view name,
                            std::string& out_primary,
                            std::uint8_t& out_slot,
                            bool& out_is_backup,
                            bool& out_is_pre_restore) {
    if (!is_safe_single_filename(name)) return false;
    // Ignore runtime temp/staging files, audio temp caches, and per-game INI files.
    if (has_suffix(name, ".tmp") ||
        has_prefix(name, ".pxp_se_") ||
        has_prefix(name, ".pxp_audio_tmp_") ||
        name == "controls.ini" ||
        name == "config.ini") {
        return false;
    }

    if (has_suffix(name, kPreRestoreSuffix) && name.size() > kPreRestoreSuffix.size()) {
        out_primary = std::string(name.substr(0, name.size() - kPreRestoreSuffix.size()));
        out_slot = 254;
        out_is_backup = true;
        out_is_pre_restore = true;
        return true;
    }

    for (std::uint8_t slot = 1; slot <= 3; ++slot) {
        const std::string suffix = ".bak" + std::to_string(slot);
        if (has_suffix(name, suffix) && name.size() > suffix.size()) {
            out_primary = std::string(name.substr(0, name.size() - suffix.size()));
            out_slot = slot;
            out_is_backup = true;
            out_is_pre_restore = false;
            return true;
        }
    }

    // Live primary save file (skip hidden dotfiles).
    if (name[0] == '.') return false;
    out_primary = std::string(name);
    out_slot = 0;
    out_is_backup = false;
    out_is_pre_restore = false;
    return true;
}

bool is_regular_file(const std::string& path, std::uint64_t* out_size = nullptr) noexcept {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    if (out_size) {
        *out_size = static_cast<std::uint64_t>(st.st_size >= 0 ? st.st_size : 0);
    }
    return true;
}

bool rename_replace(const std::string& src, const std::string& dst) noexcept {
    if (std::rename(src.c_str(), dst.c_str()) == 0) {
        return true;
    }
    std::remove(dst.c_str());
    return std::rename(src.c_str(), dst.c_str()) == 0;
}

bool copy_file_flushed(const std::string& src_path,
                       const std::string& dst_path,
                       std::string* out_error) {
    std::FILE* in = std::fopen(src_path.c_str(), "rb");
    if (!in) {
        if (out_error) *out_error = "Failed to open source backup: " + src_path;
        return false;
    }
    std::FILE* out = std::fopen(dst_path.c_str(), "wb");
    if (!out) {
        std::fclose(in);
        if (out_error) *out_error = "Failed to create staging file: " + dst_path;
        return false;
    }

    unsigned char buf[16384];
    bool ok = true;
    for (;;) {
        const std::size_t n = std::fread(buf, 1, sizeof(buf), in);
        if (n > 0) {
            if (std::fwrite(buf, 1, n, out) != n) {
                ok = false;
                break;
            }
        }
        if (n < sizeof(buf)) {
            if (std::ferror(in)) {
                ok = false;
            }
            break;
        }
    }

    if (ok && std::fflush(out) != 0) {
        ok = false;
    }
#if (defined(__unix__) || defined(__APPLE__)) && !defined(__3DS__)
    if (ok) {
        const int fd = fileno(out);
        if (fd >= 0) {
            (void)::fsync(fd);
        }
    }
#endif
    const bool close_out_ok = (std::fclose(out) == 0);
    std::fclose(in);

    if (!ok || !close_out_ok) {
        std::remove(dst_path.c_str());
        if (out_error) *out_error = "I/O error while staging restore file";
        return false;
    }
    return true;
}

std::string join_path(const std::string& dir, const std::string& name) {
    if (dir.empty()) return name;
    if (dir.back() == '/' || dir.back() == '\\') return dir + name;
    return dir + "/" + name;
}

}  // namespace

std::vector<SaveBackupEntry> SaveBackupManager::list_backups(const std::string& save_dir) {
    std::vector<SaveBackupEntry> entries;
    if (save_dir.empty()) return entries;

    DIR* dir = ::opendir(save_dir.c_str());
    if (!dir) return entries;

    while (const dirent* ent = ::readdir(dir)) {
        const std::string name = ent->d_name;
        std::string primary;
        std::uint8_t slot = 0;
        bool is_backup = false;
        bool is_pre_restore = false;
        if (!classify_save_filename(name, primary, slot, is_backup, is_pre_restore)) {
            continue;
        }

        const std::string full = join_path(save_dir, name);
        struct stat st{};
        if (::stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }

        SaveBackupEntry item{};
        item.filename = name;
        item.full_path = full;
        item.primary_name = std::move(primary);
        item.size_bytes = static_cast<std::uint64_t>(st.st_size >= 0 ? st.st_size : 0);
        item.mtime_epoch = static_cast<std::int64_t>(st.st_mtime);
        item.backup_slot = slot;
        item.is_backup = is_backup;
        item.is_pre_restore = is_pre_restore;
        entries.push_back(std::move(item));
    }
    ::closedir(dir);

    std::sort(entries.begin(), entries.end(),
              [](const SaveBackupEntry& a, const SaveBackupEntry& b) {
                  if (a.primary_name != b.primary_name) return a.primary_name < b.primary_name;
                  if (a.backup_slot != b.backup_slot) return a.backup_slot < b.backup_slot;
                  return a.filename < b.filename;
              });
    return entries;
}

bool SaveBackupManager::restore_backup(const std::string& save_dir,
                                       const std::string& backup_filename,
                                       std::string* out_error) {
    if (save_dir.empty() || !is_safe_single_filename(backup_filename)) {
        if (out_error) *out_error = "Invalid save directory or backup filename";
        return false;
    }

    std::string primary_name;
    std::uint8_t slot = 0;
    bool is_backup = false;
    bool is_pre_restore = false;
    if (!classify_save_filename(backup_filename, primary_name, slot, is_backup, is_pre_restore) ||
        !is_backup) {
        if (out_error) *out_error = "Selected file is not a restorable backup (.bak1..3 / .pre_restore.bak)";
        return false;
    }

    const std::string backup_path = join_path(save_dir, backup_filename);
    std::uint64_t expected_size = 0;
    if (!is_regular_file(backup_path, &expected_size)) {
        if (out_error) *out_error = "Backup file does not exist: " + backup_filename;
        return false;
    }

    const std::string primary_path = join_path(save_dir, primary_name);
    const std::string pre_restore_path = primary_path + std::string(kPreRestoreSuffix);
    const std::string staged_path = primary_path + ".restore.tmp";

    // Step 1: Copy backup payload to a flushed sibling staging file first (source stays untouched).
    if (!copy_file_flushed(backup_path, staged_path, out_error)) {
        return false;
    }
    std::uint64_t staged_size = 0;
    if (!is_regular_file(staged_path, &staged_size) || staged_size != expected_size) {
        std::remove(staged_path.c_str());
        if (out_error) *out_error = "Staged restore file size verification failed";
        return false;
    }

    // Step 2: Stash the current live primary save (if present) into `.pre_restore.bak`
    // so the restore is 100% reversible even if restoring from `.pre_restore.bak` itself.
    const bool had_primary = is_regular_file(primary_path);
    if (had_primary) {
        if (!rename_replace(primary_path, pre_restore_path)) {
            std::remove(staged_path.c_str());
            if (out_error) *out_error = "Failed to stash current save into .pre_restore.bak";
            return false;
        }
    }

    // Step 3: Atomically promote staged backup into the live primary save path.
    if (!rename_replace(staged_path, primary_path)) {
        std::remove(staged_path.c_str());
        if (had_primary) {
            (void)rename_replace(pre_restore_path, primary_path);
        }
        if (out_error) *out_error = "Failed to promote staged backup to primary save";
        return false;
    }

    return true;
}

std::string SaveBackupManager::format_timestamp(std::int64_t mtime_epoch) {
    if (mtime_epoch <= 0) return "----/--/-- --:--";
    const std::time_t t = static_cast<std::time_t>(mtime_epoch);
    const std::tm* lt = std::localtime(&t);
    if (!lt) return "----/--/-- --:--";
    const int yr = std::clamp(lt->tm_year + 1900, 1970, 9999);
    const int mo = std::clamp(lt->tm_mon + 1, 1, 12);
    const int dy = std::clamp(lt->tm_mday, 1, 31);
    const int hr = std::clamp(lt->tm_hour, 0, 23);
    const int mn = std::clamp(lt->tm_min, 0, 59);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d", yr, mo, dy, hr, mn);
    return buf;
}

std::string SaveBackupManager::format_size(std::uint64_t size_bytes) {
    char buf[24];
    if (size_bytes < 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%lluB", static_cast<unsigned long long>(size_bytes));
    } else if (size_bytes < 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1fK", static_cast<double>(size_bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1fM", static_cast<double>(size_bytes) / (1024.0 * 1024.0));
    }
    return buf;
}

}  // namespace pocketxp::vfs
