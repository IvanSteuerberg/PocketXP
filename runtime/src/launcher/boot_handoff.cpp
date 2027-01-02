// SPDX-License-Identifier: MIT
#include "pocketxp/launcher/boot_handoff.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <vector>

namespace pocketxp::launcher {
namespace {

constexpr std::size_t kMaxHandoffPathLen = 512;
constexpr std::size_t kMaxNextBootFileBytes = 2048;

bool is_ascii_space(unsigned char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool starts_with_ci(std::string_view s, std::string_view prefix) noexcept {
    if (s.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const auto a = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(s[i])));
        const auto b =
            static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(prefix[i])));
        if (a != b) return false;
    }
    return true;
}

bool path_exists_any(const std::string& path) noexcept {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode));
}

}  // namespace

bool validate_handoff_game_path(std::string_view raw_path,
                                std::string& normalized_out,
                                bool require_sdmc_prefix,
                                std::string* error_out) {
    normalized_out.clear();

    // Stop at the first embedded NUL byte (common in fixed-size APT deliver-arg buffers).
    const std::size_t nul_pos = raw_path.find('\0');
    if (nul_pos != std::string_view::npos) {
        raw_path = raw_path.substr(0, nul_pos);
    }

    // Take only the first non-empty line if multiple lines exist.
    std::size_t line_start = 0;
    while (line_start < raw_path.size() &&
           (raw_path[line_start] == '\r' || raw_path[line_start] == '\n')) {
        ++line_start;
    }
    std::size_t line_end = line_start;
    while (line_end < raw_path.size() &&
           raw_path[line_end] != '\r' && raw_path[line_end] != '\n') {
        ++line_end;
    }
    std::string_view trimmed = raw_path.substr(line_start, line_end - line_start);

    // Strip UTF-8 BOM if present.
    if (trimmed.size() >= 3 && static_cast<unsigned char>(trimmed[0]) == 0xEF &&
        static_cast<unsigned char>(trimmed[1]) == 0xBB &&
        static_cast<unsigned char>(trimmed[2]) == 0xBF) {
        trimmed.remove_prefix(3);
    }

    while (!trimmed.empty() && is_ascii_space(static_cast<unsigned char>(trimmed.front()))) {
        trimmed.remove_prefix(1);
    }
    while (!trimmed.empty() && is_ascii_space(static_cast<unsigned char>(trimmed.back()))) {
        trimmed.remove_suffix(1);
    }

    if (trimmed.size() >= 2 &&
        ((trimmed.front() == '"' && trimmed.back() == '"') ||
         (trimmed.front() == '\'' && trimmed.back() == '\''))) {
        trimmed.remove_prefix(1);
        trimmed.remove_suffix(1);
    }

    if (trimmed.empty()) {
        if (error_out) *error_out = "handoff path is empty";
        return false;
    }
    if (trimmed.size() > kMaxHandoffPathLen) {
        if (error_out) *error_out = "handoff path exceeds 512 bytes";
        return false;
    }

    std::string norm;
    norm.reserve(trimmed.size());
    for (char ch : trimmed) {
        const auto uc = static_cast<unsigned char>(ch);
        if (uc < 0x20 || uc == 0x7F) {
            if (error_out) *error_out = "handoff path contains control character";
            return false;
        }
        norm.push_back(ch == '\\' ? '/' : ch);
    }

    // Normalize `sdmc:/` casing if present.
    if (starts_with_ci(norm, "sdmc:/")) {
        norm.replace(0, 6, "sdmc:/");
    } else if (require_sdmc_prefix) {
        if (error_out) *error_out = "handoff path must start with sdmc:/";
        return false;
    }

    // Reject parent-directory traversal segments (`..`).
    std::size_t seg_start = 0;
    if (starts_with_ci(norm, "sdmc:/")) {
        seg_start = 6;
    }
    while (seg_start < norm.size()) {
        std::size_t slash = norm.find('/', seg_start);
        if (slash == std::string::npos) {
            slash = norm.size();
        }
        const std::string_view seg(norm.data() + seg_start, slash - seg_start);
        if (seg == "..") {
            if (error_out) *error_out = "handoff path contains forbidden '..' traversal";
            return false;
        }
        seg_start = slash + 1;
    }

    // Remove trailing slash (except root `/` or `sdmc:/`).
    while (norm.size() > 1 && norm.back() == '/') {
        if (norm == "sdmc:/") break;
        norm.pop_back();
    }
    if (norm == "sdmc:/" || norm == "/") {
        if (error_out) *error_out = "handoff path points to filesystem root";
        return false;
    }

    normalized_out = std::move(norm);
    return true;
}

BootHandoffResult parse_deliver_arg_payload(const void* data,
                                            std::size_t size,
                                            bool require_sdmc_prefix) {
    BootHandoffResult res;
    res.source = "apt_deliver_arg";
    if (!data || size == 0) {
        return res;
    }

    const auto* bytes = static_cast<const char*>(data);
    std::string_view view(bytes, std::min<std::size_t>(size, kMaxNextBootFileBytes));

    // Support structured `PXPBOOT1\0<path>\0` envelope from PocketXP forwarders.
    constexpr std::size_t kMagicLen = sizeof(kDeliverArgMagic) - 1;
    if (view.size() > kMagicLen && std::memcmp(view.data(), kDeliverArgMagic, kMagicLen) == 0) {
        std::size_t offset = kMagicLen;
        while (offset < view.size() &&
               (view[offset] == '\0' || view[offset] == '=' || view[offset] == ':')) {
            ++offset;
        }
        view = view.substr(offset);
    }

    std::string norm;
    std::string err;
    if (!validate_handoff_game_path(view, norm, require_sdmc_prefix, &err)) {
        res.error = err;
        return res;
    }

    res.found = true;
    res.game_path = std::move(norm);
    return res;
}

BootHandoffResult consume_next_boot_file(const std::string& next_boot_path,
                                         bool require_target_exists,
                                         bool require_sdmc_prefix) {
    BootHandoffResult res;
    res.source = "next_boot_file";

    std::FILE* fp = std::fopen(next_boot_path.c_str(), "rb");
    if (!fp) {
        return res;
    }

    std::vector<char> buf(kMaxNextBootFileBytes);
    const std::size_t n = std::fread(buf.data(), 1, buf.size(), fp);
    std::fclose(fp);

    // One-shot contract: ALWAYS remove next_boot.txt immediately so subsequent boots open the
    // launcher even if the requested target is missing, malformed, or crashes during startup.
    std::remove(next_boot_path.c_str());

    std::string norm;
    std::string err;
    if (!validate_handoff_game_path(std::string_view(buf.data(), n),
                                    norm,
                                    require_sdmc_prefix,
                                    &err)) {
        res.error = err;
        return res;
    }

    if (require_target_exists && !path_exists_any(norm)) {
        res.error = "handoff target does not exist: " + norm;
        return res;
    }

    res.found = true;
    res.game_path = std::move(norm);
    return res;
}

}  // namespace pocketxp::launcher
