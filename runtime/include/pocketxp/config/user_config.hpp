// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <sys/stat.h>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace pocketxp::config {

// Persistent user preferences stored in sdmc:/3ds/pocketxp/config.ini.
// Autorun overrides still take precedence when present.
struct UserConfig {
    bool stretch = false;                 // false = FIT (aspect-preserving), true = FULL (full-width)
    bool smooth = true;                   // true = SMOOTH (linear), false = SHARP (nearest)
    bool turbo = false;                   // false = 1X, true = 2X frame-skip
    bool touch_relative = false;          // false = abs, true = rel
    bool hud_expanded = true;             // true = expanded HUD, false = collapsed trackpad
    std::uint32_t autosave_minutes = 0;   // 0 (OFF), 5, 10, or 15
    bool plugins_enabled = false;         // opt-in SD drop-in Ruby plugins
};

// Snaps an arbitrary minute value to the supported autosave intervals {0, 5, 10, 15}.
inline std::uint32_t normalize_autosave_minutes(std::uint32_t minutes) noexcept {
    if (minutes == 0) return 0;
    if (minutes <= 7) return 5;
    if (minutes <= 12) return 10;
    return 15;
}

// Cycles autosave interval: 0 -> 5 -> 10 -> 15 -> 0.
inline std::uint32_t next_autosave_minutes(std::uint32_t current) noexcept {
    switch (normalize_autosave_minutes(current)) {
        case 0: return 5;
        case 5: return 10;
        case 10: return 15;
        default: return 0;
    }
}

namespace detail {

inline std::string uc_trim(const std::string& s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

inline std::string uc_lower(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

inline bool uc_parse_bool(const std::string& raw, bool& out) noexcept {
    const std::string v = uc_lower(uc_trim(raw));
    if (v == "1" || v == "true" || v == "yes" || v == "on") {
        out = true;
        return true;
    }
    if (v == "0" || v == "false" || v == "no" || v == "off") {
        out = false;
        return true;
    }
    return false;
}

inline void uc_ensure_parent_dirs(const std::string& path) {
    std::string cur;
    cur.reserve(path.size());
    for (std::size_t i = 0; i < path.size(); ++i) {
        const char ch = path[i];
        cur.push_back(ch);
        if (ch == '/' && cur.size() > 1) {
            // Skip "sdmc:/" drive prefix.
            if (cur.size() >= 2 && cur[cur.size() - 2] == ':') continue;
            std::string dir = cur.substr(0, cur.size() - 1);
            ::mkdir(dir.c_str(), 0755);
        }
    }
}

}  // namespace detail

inline bool parse_user_config_ini(const std::string& text, UserConfig& out) {
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string trimmed = detail::uc_trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';' || trimmed[0] == '[') {
            continue;
        }
        const std::size_t eq = trimmed.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = detail::uc_lower(detail::uc_trim(trimmed.substr(0, eq)));
        std::string val = detail::uc_trim(trimmed.substr(eq + 1));
        // Strip inline '#' or ';' comment.
        const std::size_t cpos = val.find_first_of("#;");
        if (cpos != std::string::npos) {
            val = detail::uc_trim(val.substr(0, cpos));
        }
        if (val.empty()) {
            continue;
        }
        const std::string lval = detail::uc_lower(val);

        if (key == "stretch" || key == "scaling") {
            bool b = false;
            if (detail::uc_parse_bool(lval, b)) {
                out.stretch = b;
            } else if (lval == "full") {
                out.stretch = true;
            } else if (lval == "fit") {
                out.stretch = false;
            }
        } else if (key == "smooth" || key == "filter") {
            bool b = false;
            if (detail::uc_parse_bool(lval, b)) {
                out.smooth = b;
            } else if (lval == "smooth" || lval == "linear") {
                out.smooth = true;
            } else if (lval == "sharp" || lval == "nearest") {
                out.smooth = false;
            }
        } else if (key == "turbo") {
            bool b = false;
            if (detail::uc_parse_bool(lval, b)) {
                out.turbo = b;
            } else if (lval == "2x") {
                out.turbo = true;
            } else if (lval == "1x") {
                out.turbo = false;
            }
        } else if (key == "touch_mode") {
            if (lval == "rel" || lval == "relative") {
                out.touch_relative = true;
            } else if (lval == "abs" || lval == "absolute") {
                out.touch_relative = false;
            }
        } else if (key == "hud_expanded" || key == "hud") {
            bool b = false;
            if (detail::uc_parse_bool(lval, b)) {
                out.hud_expanded = b;
            }
        } else if (key == "autosave_minutes" || key == "autosave") {
            if (lval == "off" || lval == "none") {
                out.autosave_minutes = 0;
            } else {
                char* end = nullptr;
                const unsigned long parsed = std::strtoul(lval.c_str(), &end, 10);
                if (end != lval.c_str() && (*end == '\0' || *end == 'm')) {
                    out.autosave_minutes = normalize_autosave_minutes(
                        static_cast<std::uint32_t>(std::min<unsigned long>(parsed, 60UL)));
                }
            }
        } else if (key == "plugins" || key == "enable_plugins") {
            bool b = false;
            if (detail::uc_parse_bool(lval, b)) {
                out.plugins_enabled = b;
            }
        }
    }
    return true;
}

inline std::string format_user_config_ini(const UserConfig& cfg) {
    std::ostringstream oss;
    oss << "# PocketXP User Preferences\n"
        << "[PocketXP]\n"
        << "stretch=" << (cfg.stretch ? 1 : 0) << "\n"
        << "smooth=" << (cfg.smooth ? 1 : 0) << "\n"
        << "turbo=" << (cfg.turbo ? 1 : 0) << "\n"
        << "touch_mode=" << (cfg.touch_relative ? "rel" : "abs") << "\n"
        << "hud_expanded=" << (cfg.hud_expanded ? 1 : 0) << "\n"
        << "autosave_minutes=" << normalize_autosave_minutes(cfg.autosave_minutes) << "\n"
        << "plugins=" << (cfg.plugins_enabled ? 1 : 0) << "\n";
    return oss.str();
}

inline bool load_user_config_file(const std::string& path, UserConfig& out) {
    std::FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        return false;
    }
    std::string content;
    char buf[512];
    for (;;) {
        const std::size_t n = std::fread(buf, 1, sizeof(buf), fp);
        if (n > 0) {
            content.append(buf, n);
        }
        if (n < sizeof(buf)) {
            break;
        }
    }
    std::fclose(fp);
    return parse_user_config_ini(content, out);
}

inline bool save_user_config_file(const std::string& path, const UserConfig& cfg) {
    if (path.empty()) {
        return false;
    }
    detail::uc_ensure_parent_dirs(path);
    const std::string content = format_user_config_ini(cfg);
    const std::string tmp_path = path + ".tmp";

    std::FILE* fp = std::fopen(tmp_path.c_str(), "wb");
    if (!fp) {
        return false;
    }
    const bool write_ok =
        std::fwrite(content.data(), 1, content.size(), fp) == content.size() &&
        std::fflush(fp) == 0;
#if !defined(_WIN32) && !defined(__3DS__)
    if (write_ok) {
        ::fsync(fileno(fp));
    }
#endif
    const bool close_ok = (std::fclose(fp) == 0);
    if (!write_ok || !close_ok) {
        std::remove(tmp_path.c_str());
        return false;
    }

    if (std::rename(tmp_path.c_str(), path.c_str()) == 0) {
        return true;
    }
    // FAT32 / non-POSIX rename fallback when destination already exists.
    std::remove(path.c_str());
    if (std::rename(tmp_path.c_str(), path.c_str()) == 0) {
        return true;
    }
    std::remove(tmp_path.c_str());
    return false;
}

}  // namespace pocketxp::config
