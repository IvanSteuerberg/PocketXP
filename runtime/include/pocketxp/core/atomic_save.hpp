// SPDX-License-Identifier: MIT
#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace pocketxp::core {

inline constexpr std::size_t kDefaultSaveBackups = 3;

namespace detail {

inline bool is_regular_file_path(const std::string& path) noexcept {
    struct stat st{};
    return !path.empty() && ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

inline std::string normalize_lex_path(const std::string& raw) {
    if (raw.empty()) return {};
    std::string s = raw;
    for (char& ch : s) {
        if (ch == '\\') ch = '/';
    }

    // Preserve optional scheme/drive prefix like "sdmc:" or leading "/".
    std::string prefix;
    std::size_t pos = 0;
    const std::size_t colon = s.find(':');
    if (colon != std::string::npos && colon > 0 &&
        s.find('/') > colon) {
        prefix = s.substr(0, colon + 1);
        pos = colon + 1;
    }
    const bool absolute = (pos < s.size() && s[pos] == '/');
    if (absolute) {
        prefix.push_back('/');
        while (pos < s.size() && s[pos] == '/') ++pos;
    }

    std::vector<std::string> parts;
    while (pos < s.size()) {
        const std::size_t next = s.find('/', pos);
        const std::string seg =
            (next == std::string::npos) ? s.substr(pos) : s.substr(pos, next - pos);
        pos = (next == std::string::npos) ? s.size() : next + 1;
        if (seg.empty() || seg == ".") {
            continue;
        }
        if (seg == "..") {
            if (!parts.empty() && parts.back() != "..") {
                parts.pop_back();
            } else if (!absolute) {
                parts.push_back("..");
            }
            continue;
        }
        parts.push_back(seg);
    }

    std::string out = prefix;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out.push_back('/');
        out += parts[i];
    }
    return out;
}

inline void ensure_parent_dirs_for_file(const std::string& path) {
    std::string cur;
    cur.reserve(path.size());
    for (std::size_t i = 0; i < path.size(); ++i) {
        const char ch = path[i];
        cur.push_back(ch);
        if (ch == '/' && cur.size() > 1) {
            if (cur.size() >= 2 && cur[cur.size() - 2] == ':') continue;
            std::string dir = cur.substr(0, cur.size() - 1);
            ::mkdir(dir.c_str(), 0755);
        }
    }
}

inline bool rename_replace_file(const std::string& src, const std::string& dst) noexcept {
    if (std::rename(src.c_str(), dst.c_str()) == 0) {
        return true;
    }
    // FAT32 / newlib rename() can fail with EEXIST if dst already exists.
    std::remove(dst.c_str());
    return std::rename(src.c_str(), dst.c_str()) == 0;
}

inline bool has_suffix(const std::string& s, const char* suffix) noexcept {
    const std::size_t slen = std::strlen(suffix);
    return s.size() >= slen && s.compare(s.size() - slen, slen, suffix) == 0;
}

inline std::string basename_part(const std::string& norm_path) {
    const std::size_t slash = norm_path.find_last_of('/');
    return (slash == std::string::npos) ? norm_path : norm_path.substr(slash + 1);
}

}  // namespace detail

inline std::string save_backup_path(const std::string& target_path, std::size_t index) {
    return target_path + ".bak" + std::to_string(index);
}

inline std::string save_temp_path(const std::string& target_path) {
    return target_path + ".tmp";
}

// Returns true when `file_path` resolves strictly inside `save_dir` and is a
// user/game save file rather than an internal staging, backup, or audio temp file.
inline bool is_protected_save_path(const std::string& file_path, const std::string& save_dir) {
    if (file_path.empty() || save_dir.empty()) {
        return false;
    }
    const std::string norm_file = detail::normalize_lex_path(file_path);
    const std::string norm_dir = detail::normalize_lex_path(save_dir);
    if (norm_file.size() <= norm_dir.size() + 1) {
        return false;
    }
    if (norm_file.compare(0, norm_dir.size(), norm_dir) != 0) {
        return false;
    }
    if (norm_dir.back() != '/' && norm_file[norm_dir.size()] != '/') {
        return false;
    }

    const std::string base = detail::basename_part(norm_file);
    if (base.empty()) {
        return false;
    }
    // Exclude staging files, rolling backups, pre-restore snapshots, INI configs, and runtime audio temps.
    if (detail::has_suffix(base, ".tmp") ||
        detail::has_suffix(base, ".bak1") ||
        detail::has_suffix(base, ".bak2") ||
        detail::has_suffix(base, ".bak3") ||
        detail::has_suffix(base, ".pre_restore.bak") ||
        base == "controls.ini" ||
        base == "config.ini" ||
        base.compare(0, 8, ".pxp_se_") == 0 ||
        base.compare(0, 15, ".pxp_audio_tmp_") == 0) {
        return false;
    }
    return true;
}

// Rotates target -> .bak1 -> .bak2 -> .bak3 (up to `max_backups`).
// Only rotates if `target_path` currently exists on disk as a regular file.
inline bool rotate_save_backups(const std::string& target_path,
                                std::size_t max_backups = kDefaultSaveBackups,
                                std::string* out_error = nullptr) {
    if (max_backups == 0 || !detail::is_regular_file_path(target_path)) {
        return true;
    }
    const std::string oldest = save_backup_path(target_path, max_backups);
    if (detail::is_regular_file_path(oldest)) {
        std::remove(oldest.c_str());
    }
    for (std::size_t idx = max_backups; idx >= 2; --idx) {
        const std::string src = save_backup_path(target_path, idx - 1);
        const std::string dst = save_backup_path(target_path, idx);
        if (detail::is_regular_file_path(src)) {
            if (!detail::rename_replace_file(src, dst)) {
                if (out_error) {
                    *out_error = "failed to rotate backup " + src + " -> " + dst;
                }
                return false;
            }
        }
    }
    const std::string bak1 = save_backup_path(target_path, 1);
    if (!detail::rename_replace_file(target_path, bak1)) {
        if (out_error) {
            *out_error = "failed to move existing save to " + bak1;
        }
        return false;
    }
    return true;
}

// Commits an already-flushed and closed staging file (`tmp_path`) to `target_path`,
// rotating any prior `target_path` into `.bak1`..`.bakN` first. If the final rename
// fails, attempts to restore `.bak1` back to `target_path` so the prior save survives.
inline bool commit_staged_save_file(const std::string& tmp_path,
                                    const std::string& target_path,
                                    std::size_t max_backups = kDefaultSaveBackups,
                                    std::string* out_error = nullptr) {
    if (!detail::is_regular_file_path(tmp_path)) {
        if (out_error) *out_error = "staged temp file missing: " + tmp_path;
        return false;
    }
    const bool had_existing = detail::is_regular_file_path(target_path);
    if (had_existing && max_backups > 0) {
        if (!rotate_save_backups(target_path, max_backups, out_error)) {
            return false;
        }
    }
    if (!detail::rename_replace_file(tmp_path, target_path)) {
        if (out_error) {
            *out_error = "failed to commit staged save " + tmp_path + " -> " + target_path;
        }
        if (had_existing && max_backups > 0) {
            const std::string bak1 = save_backup_path(target_path, 1);
            if (detail::is_regular_file_path(bak1)) {
                detail::rename_replace_file(bak1, target_path);
            }
        }
        return false;
    }
    return true;
}

// Atomically writes `size` bytes to `target_path` via sibling `.tmp` + fflush/fsync +
// `.bak1`..`.bakN` backup rotation + rename. On write failure, removes `.tmp` and
// leaves `target_path` and all existing backups completely untouched.
inline bool write_atomic_with_backups(const std::string& target_path,
                                      const void* data,
                                      std::size_t size,
                                      std::size_t max_backups = kDefaultSaveBackups,
                                      std::string* out_error = nullptr) {
    if (target_path.empty()) {
        if (out_error) *out_error = "empty save target path";
        return false;
    }
    if (size > 0 && !data) {
        if (out_error) *out_error = "null save data buffer";
        return false;
    }
    detail::ensure_parent_dirs_for_file(target_path);
    const std::string tmp_path = save_temp_path(target_path);

    std::FILE* fp = std::fopen(tmp_path.c_str(), "wb");
    if (!fp) {
        if (out_error) *out_error = "failed to open temp save file: " + tmp_path;
        return false;
    }

    bool write_ok = true;
    if (size > 0) {
        write_ok = (std::fwrite(data, 1, size, fp) == size);
    }
    if (write_ok) {
        write_ok = (std::fflush(fp) == 0);
    }
#if !defined(_WIN32) && !defined(__3DS__)
    if (write_ok) {
        ::fsync(fileno(fp));
    }
#endif
    const bool close_ok = (std::fclose(fp) == 0);
    if (!write_ok || !close_ok) {
        std::remove(tmp_path.c_str());
        if (out_error) *out_error = "failed to flush temp save file: " + tmp_path;
        return false;
    }

    return commit_staged_save_file(tmp_path, target_path, max_backups, out_error);
}

// Returns the path to the newest existing rolling backup (.bak1 .. .bakN), or empty.
inline std::string find_latest_save_backup(const std::string& target_path,
                                           std::size_t max_backups = kDefaultSaveBackups) {
    for (std::size_t idx = 1; idx <= max_backups; ++idx) {
        const std::string candidate = save_backup_path(target_path, idx);
        if (detail::is_regular_file_path(candidate)) {
            return candidate;
        }
    }
    return {};
}

// Restores the newest available rolling backup (.bak1 .. .bakN) into `target_path`
// atomically via a temporary copy, leaving the backup file intact as a safety net.
inline bool restore_latest_save_backup(const std::string& target_path,
                                       std::size_t max_backups = kDefaultSaveBackups,
                                       std::string* out_error = nullptr) {
    const std::string backup = find_latest_save_backup(target_path, max_backups);
    if (backup.empty()) {
        if (out_error) *out_error = "no rolling backup found for: " + target_path;
        return false;
    }
    std::FILE* in = std::fopen(backup.c_str(), "rb");
    if (!in) {
        if (out_error) *out_error = "failed to open backup: " + backup;
        return false;
    }
    std::vector<std::uint8_t> bytes;
    std::uint8_t chunk[4096];
    for (;;) {
        const std::size_t n = std::fread(chunk, 1, sizeof(chunk), in);
        if (n > 0) bytes.insert(bytes.end(), chunk, chunk + n);
        if (n < sizeof(chunk)) {
            if (std::ferror(in)) {
                std::fclose(in);
                if (out_error) *out_error = "read error while restoring backup: " + backup;
                return false;
            }
            break;
        }
    }
    std::fclose(in);

    // Stage and commit directly without re-rotating backups (preserves .bak1..N intact).
    return write_atomic_with_backups(target_path, bytes.data(), bytes.size(), 0, out_error);
}

}  // namespace pocketxp::core
