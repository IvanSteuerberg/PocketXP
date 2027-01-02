// SPDX-License-Identifier: MIT
#include <3ds.h>
#include <dirent.h>
#include <malloc.h>
#include <sys/stat.h>
#include <unwind.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

#include "pocketxp/version.hpp"

#if defined(POCKETXP_HAS_RUBY) && POCKETXP_HAS_RUBY
#include <sys/statvfs.h>

#include "3ds/audio_ndsp.hpp"
#include "3ds/graphics_citro3d.hpp"
#include "3ds/input_3ds.hpp"
#include "pocketxp/config/user_config.hpp"
#include "pocketxp/core/frame_timing.hpp"
#include "pocketxp/core/hud_companion.hpp"
#include "pocketxp/input/control_profile.hpp"
#include "pocketxp/launcher/boot_handoff.hpp"
#include "pocketxp/launcher/game_library.hpp"
#include "pocketxp/launcher/launcher_ui.hpp"
#include "pocketxp/net/release_updater.hpp"
#include "pocketxp/ruby/engine.hpp"
#include "pocketxp/vfs/save_backup_manager.hpp"
#include "sprite2d_embedded.h"

// Keep 2 MiB for CRuby recursion and Marshal.load on the main thread.
// 22 MiB linear heap keeps large Marshal/TEX_PICA/script buffers out of newlib FCRAM
// and gives ~19 MiB GPU texture pool so heavy animated scenes stay eviction-free.
u32 __stacksize__ = 2 * 1024 * 1024;
u32 __ctru_linear_heap_size = 22 * 1024 * 1024;
extern "C" {
const char* rb_sourcefile(void);
int rb_sourceline(void);
}
#endif

namespace {

constexpr const char* kLogPath = "sdmc:/pocketxp_3ds.log";
#if defined(POCKETXP_HAS_RUBY) && POCKETXP_HAS_RUBY
constexpr const char* kAutorunPath = "sdmc:/pocketxp_3ds_autorun";
constexpr const char* kDefaultScreenshotPath = "sdmc:/pocketxp_3ds_frame.png";
constexpr const char* kBaseDir = "sdmc:/3ds/pocketxp";
constexpr const char* kDefault3dsxPath = "sdmc:/3ds/pocketxp/pocketxp.3dsx";
constexpr const char* kConfigIniPath = "sdmc:/3ds/pocketxp/config.ini";
constexpr const char* kControlsIniPath = "sdmc:/3ds/pocketxp/controls.ini";
constexpr const char* kNextBootPath = "sdmc:/3ds/pocketxp/next_boot.txt";
constexpr const char* kBootPxpPath = "sdmc:/3ds/pocketxp/boot.pxp";
constexpr const char* kGamesDir = "sdmc:/3ds/pocketxp/games";
constexpr const char* kSavesDir = "sdmc:/3ds/pocketxp/saves";
constexpr const char* kCoversDir = "sdmc:/3ds/pocketxp/covers";
constexpr const char* kCacheDir = "sdmc:/3ds/pocketxp/cache";
constexpr const char* kThumbCacheDir = "sdmc:/3ds/pocketxp/cache/thumbs";
constexpr const char* kPluginsDir = "sdmc:/3ds/pocketxp/plugins";
constexpr const char* kDspFirmPath = "sdmc:/3ds/dspfirm.cdc";
#endif

class DeviceLogger {
public:
    DeviceLogger() : boot_ms_(osGetTime()) {}
    ~DeviceLogger() { close(); }

    DeviceLogger(const DeviceLogger&) = delete;
    DeviceLogger& operator=(const DeviceLogger&) = delete;

    void open(const char* path) {
        close();
        fp_ = std::fopen(path, "wb");
    }

    void close() {
        if (fp_) {
            std::fflush(fp_);
            std::fclose(fp_);
            fp_ = nullptr;
        }
    }

    void logf(const char* fmt, ...) {
        char msg[1024];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(msg, sizeof(msg), fmt, ap);
        va_end(ap);
        write_raw(msg);
    }

    void log_line(const std::string& msg) {
        write_raw(msg.c_str());
    }

private:
    void write_raw(const char* msg) {
        const unsigned long long elapsed =
            static_cast<unsigned long long>(osGetTime() - boot_ms_);
        char line[1152];
        const int n = std::snprintf(line, sizeof(line), "[+%llums] %s\n", elapsed, msg ? msg : "");
        if (n <= 0) return;
        const std::size_t len = std::min<std::size_t>(static_cast<std::size_t>(n), sizeof(line) - 1);
        svcOutputDebugString(line, static_cast<s32>(len));
        if (fp_) {
            std::fwrite(line, 1, len, fp_);
            std::fflush(fp_);
        }
    }

    u64 boot_ms_ = 0;
    std::FILE* fp_ = nullptr;
};

#if defined(POCKETXP_HAS_RUBY) && POCKETXP_HAS_RUBY
_Unwind_Reason_Code trace_unwind_cb(struct _Unwind_Context* ctx, void* arg) {
    auto* logger = static_cast<DeviceLogger*>(arg);
    const uintptr_t pc = _Unwind_GetIP(ctx);
    if (pc != 0 && logger) {
        logger->logf("  bt_pc=0x%08lx", static_cast<unsigned long>(pc));
    }
    return _URC_NO_REASON;
}
#endif

#if defined(POCKETXP_HAS_RUBY) && POCKETXP_HAS_RUBY
void ensure_dir(const char* path) {
    ::mkdir(path, 0755);
}

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string trim_ascii(const std::string& s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string lower_ext(const std::string& name) {
    const std::size_t dot = name.find_last_of('.');
    const std::size_t sep = name.find_last_of("/\\");
    if (dot == std::string::npos || (sep != std::string::npos && dot < sep)) return {};
    return lower_ascii(name.substr(dot));
}

bool file_exists(const char* path) {
    struct stat st{};
    return ::stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

unsigned long long file_size_bytes(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return 0;
    return static_cast<unsigned long long>(st.st_size);
}

std::string sanitize_game_slug(const std::string& game_path) {
    std::string base = game_path;
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) {
        base.pop_back();
    }
    const std::size_t sep = base.find_last_of("/\\");
    if (sep != std::string::npos) {
        base = base.substr(sep + 1);
    }
    const std::string ext = lower_ext(base);
    if (ext == ".pxp" || ext == ".rgssad" || ext == ".rgss2a" || ext == ".rgss3a") {
        base = base.substr(0, base.size() - ext.size());
    }
    std::string slug;
    slug.reserve(base.size());
    bool last_underscore = false;
    for (char ch : base) {
        const unsigned char uc = static_cast<unsigned char>(ch);
        if (std::isalnum(uc)) {
            slug.push_back(static_cast<char>(std::tolower(uc)));
            last_underscore = false;
        } else if (ch == '-' || ch == '_') {
            if (!slug.empty() && !last_underscore) {
                slug.push_back(ch);
                last_underscore = (ch == '_');
            }
        } else if (!slug.empty() && !last_underscore) {
            slug.push_back('_');
            last_underscore = true;
        }
        if (slug.size() >= 40) break;
    }
    while (!slug.empty() && (slug.back() == '_' || slug.back() == '-')) {
        slug.pop_back();
    }
    if (slug.empty()) {
        return "default";
    }
    return slug;
}

std::size_t query_heap_used_bytes() {
    const struct mallinfo mi = ::mallinfo();
    return static_cast<std::size_t>(static_cast<unsigned int>(mi.uordblks));
}

bool heap_looks_sane(std::size_t heap_used) noexcept {
    // Standard New 3DS app FCRAM is 124 MiB (178 MiB extended). Values above 256 MiB indicate corruption.
    return heap_used <= (256ULL * 1024ULL * 1024ULL);
}

struct AutorunConfig {
    bool enabled = false;
    std::uint64_t max_frames = 60;
    std::string game_path = kBootPxpPath;
    std::string screenshot_path = kDefaultScreenshotPath;
    bool has_hud_expanded = false;
    bool hud_expanded = true;
    bool has_stretch = false;
    bool stretch_top_screen = false;
    bool has_smooth = false;
    bool smooth_scaling = true;
    bool has_turbo = false;
    bool turbo_mode = false;
    bool has_touch_relative = false;
    bool touch_relative = false;
    bool has_autosave_minutes = false;
    std::uint32_t autosave_minutes = 0;
};

AutorunConfig load_autorun_config() {
    AutorunConfig cfg;
    std::FILE* fp = std::fopen(kAutorunPath, "rb");
    if (!fp) {
        return cfg;
    }
    cfg.enabled = true;
    char line_buf[512];
    while (std::fgets(line_buf, sizeof(line_buf), fp)) {
        std::string line = trim_ascii(line_buf);
        if (line.empty() || line[0] == '#') continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = lower_ascii(trim_ascii(line.substr(0, eq)));
        const std::string val = trim_ascii(line.substr(eq + 1));
        if (key == "max_frames" && !val.empty()) {
            const unsigned long long parsed = std::strtoull(val.c_str(), nullptr, 10);
            if (parsed > 0) cfg.max_frames = static_cast<std::uint64_t>(parsed);
        } else if (key == "game" && !val.empty()) {
            cfg.game_path = val;
        } else if (key == "screenshot" && !val.empty()) {
            cfg.screenshot_path = val;
        } else if ((key == "hud" || key == "hud_expanded") && !val.empty()) {
            cfg.has_hud_expanded = true;
            cfg.hud_expanded = (val != "0" && lower_ascii(val) != "false");
        } else if (key == "stretch" && !val.empty()) {
            cfg.has_stretch = true;
            const std::string lv = lower_ascii(val);
            cfg.stretch_top_screen = (lv == "1" || lv == "true" || lv == "full");
        } else if (key == "smooth" && !val.empty()) {
            cfg.has_smooth = true;
            const std::string lv = lower_ascii(val);
            cfg.smooth_scaling = (lv != "0" && lv != "false" && lv != "sharp");
        } else if (key == "turbo" && !val.empty()) {
            cfg.has_turbo = true;
            const std::string lv = lower_ascii(val);
            cfg.turbo_mode = (lv != "0" && lv != "false" && lv != "1x");
        } else if (key == "touch_mode" && !val.empty()) {
            cfg.has_touch_relative = true;
            const std::string lv = lower_ascii(val);
            cfg.touch_relative = (lv == "rel" || lv == "relative");
        } else if ((key == "autosave_minutes" || key == "autosave") && !val.empty()) {
            cfg.has_autosave_minutes = true;
            const unsigned long parsed = std::strtoul(val.c_str(), nullptr, 10);
            cfg.autosave_minutes = pocketxp::config::normalize_autosave_minutes(
                static_cast<std::uint32_t>(std::min<unsigned long>(parsed, 60UL)));
        }
    }
    std::fclose(fp);
    return cfg;
}

struct GameEntry {
    std::string label;
    std::string path;
    bool is_archive = false;
};

std::vector<GameEntry> scan_games_dir(const char* dir_path) {
    std::vector<GameEntry> entries;
    DIR* dir = ::opendir(dir_path);
    if (!dir) return entries;
    while (const dirent* ent = ::readdir(dir)) {
        const std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        const std::string full = std::string(dir_path) + "/" + name;
        struct stat st{};
        if (::stat(full.c_str(), &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            const std::string ext = lower_ext(name);
            if (ext == ".pxp" || ext == ".rgssad" || ext == ".rgss2a" || ext == ".rgss3a") {
                entries.push_back({name, full, true});
            }
        } else if (S_ISDIR(st.st_mode)) {
            entries.push_back({name + "/", full, false});
        }
    }
    ::closedir(dir);
    std::sort(entries.begin(), entries.end(),
              [](const GameEntry& a, const GameEntry& b) { return a.label < b.label; });
    return entries;
}

void run_save_backup_manager(const std::string& game_label, const std::string& save_dir) {
    using pocketxp::vfs::SaveBackupManager;
    std::vector<pocketxp::vfs::SaveBackupEntry> entries = SaveBackupManager::list_backups(save_dir);
    std::size_t selected = 0;
    bool dirty = true;
    bool confirming = false;
    std::string status_msg;

    while (aptMainLoop()) {
        hidScanInput();
        const u32 k_down = hidKeysDown();

        if (confirming) {
            if (k_down & KEY_B) {
                confirming = false;
                status_msg = "Restore cancelled.";
                dirty = true;
            } else if ((k_down & KEY_A) && selected < entries.size()) {
                std::string err;
                const auto& chosen = entries[selected];
                if (SaveBackupManager::restore_backup(save_dir, chosen.filename, &err)) {
                    status_msg = "Restored " + chosen.filename + " (undo saved as .pre_restore.bak)";
                    entries = SaveBackupManager::list_backups(save_dir);
                    if (selected >= entries.size() && !entries.empty()) {
                        selected = entries.size() - 1;
                    }
                } else {
                    status_msg = "Restore failed: " + err;
                }
                confirming = false;
                dirty = true;
            }
        } else {
            if (k_down & (KEY_B | KEY_START)) {
                return;
            }
            if (!entries.empty()) {
                if ((k_down & KEY_DOWN) && selected + 1 < entries.size()) {
                    ++selected;
                    dirty = true;
                }
                if ((k_down & KEY_UP) && selected > 0) {
                    --selected;
                    dirty = true;
                }
                if (k_down & KEY_A) {
                    if (entries[selected].is_backup) {
                        confirming = true;
                        dirty = true;
                    } else {
                        status_msg = "Select a .bak1..3 or .pre_restore.bak entry to restore.";
                        dirty = true;
                    }
                }
            }
        }

        if (dirty) {
            std::printf("\x1b[2J\x1b[H");
            std::printf("==============================================\n");
            std::printf("  SAVE BACKUP MANAGER: %.22s\n", game_label.c_str());
            std::printf("  UP/DOWN: Select   A: Restore   B: Back\n");
            std::printf("==============================================\n");
            if (!status_msg.empty()) {
                std::printf("  [*] %.42s\n", status_msg.c_str());
            }
            std::printf("\n");
            if (confirming && selected < entries.size()) {
                const auto& item = entries[selected];
                std::printf("  CONFIRM ATOMIC RESTORE?\n\n");
                std::printf("  Backup : %s\n", item.filename.c_str());
                std::printf("  Target : %s\n", item.primary_name.c_str());
                std::printf("  Size   : %s   Date: %s\n\n",
                            SaveBackupManager::format_size(item.size_bytes).c_str(),
                            SaveBackupManager::format_timestamp(item.mtime_epoch).c_str());
                std::printf("  Current live save will be stashed as\n");
                std::printf("  %s.pre_restore.bak (reversible).\n\n", item.primary_name.c_str());
                std::printf("  [A] Confirm Restore    [B] Cancel\n");
            } else if (entries.empty()) {
                std::printf("  No save files or backups found in:\n  %s\n\n", save_dir.c_str());
                std::printf("  Press B to return to the game list.\n");
            } else {
                const std::size_t max_rows = 14;
                const std::size_t start = (selected >= max_rows) ? (selected - max_rows + 1) : 0;
                const std::size_t end = std::min(entries.size(), start + max_rows);
                for (std::size_t i = start; i < end; ++i) {
                    const auto& e = entries[i];
                    const char* tag = "[LIVE]";
                    if (e.is_pre_restore) tag = "[UNDO]";
                    else if (e.backup_slot == 1) tag = "[BAK1]";
                    else if (e.backup_slot == 2) tag = "[BAK2]";
                    else if (e.backup_slot == 3) tag = "[BAK3]";
                    std::printf("%s %-6s %-16.16s %6s %10.10s\n",
                                (i == selected) ? ">" : " ",
                                tag,
                                e.primary_name.c_str(),
                                SaveBackupManager::format_size(e.size_bytes).c_str(),
                                SaveBackupManager::format_timestamp(e.mtime_epoch).c_str());
                }
            }
            dirty = false;
        }

        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
}

void run_update_checker(const std::string& target_3dsx_path, DeviceLogger& logger) {
    using namespace pocketxp::net;
    std::printf("\x1b[2J\x1b[H");
    std::printf("==============================================\n");
    std::printf("  POCKETXP WI-FI RELEASE UPDATER\n");
    std::printf("==============================================\n\n");
    std::printf("  Current version : v%s\n", pocketxp::kVersionString);
    std::printf("  Target binary   : %s\n\n", target_3dsx_path.c_str());
    std::printf("  Checking GitHub Releases...\n");
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();

    const HttpGetFn transport = make_default_http_get();
    const UpdateCheckResult chk =
        check_github_release_update(pocketxp::kVersionString, transport);

    if (!chk.ok) {
        logger.logf("[updater] check failed: %s", chk.error_message.c_str());
        std::printf("\n  [!] Update check failed:\n      %s\n\n", chk.error_message.c_str());
        std::printf("  Tip: You can also update over Wi-Fi via\n");
        std::printf("  Universal-Updater (pocketxp.unistore).\n\n");
        std::printf("  Press B to return.\n");
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & (KEY_B | KEY_START)) break;
            gfxFlushBuffers();
            gfxSwapBuffers();
            gspWaitForVBlank();
        }
        return;
    }

    logger.logf("[updater] current=v%s latest=%s update_available=%d",
                pocketxp::kVersionString,
                chk.latest.tag_name.c_str(),
                chk.update_available ? 1 : 0);

    std::printf("  Latest release  : %s\n\n", chk.latest.tag_name.c_str());
    if (!chk.update_available) {
        std::printf("  PocketXP is already up to date!\n\n");
        std::printf("  Press B to return.\n");
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & (KEY_B | KEY_START)) break;
            gfxFlushBuffers();
            gfxSwapBuffers();
            gspWaitForVBlank();
        }
        return;
    }

    const ReleaseAsset* asset_3dsx = find_release_asset(chk.latest, "pocketxp.3dsx");
    if (!asset_3dsx) asset_3dsx = find_release_asset(chk.latest, ".3dsx");
    if (asset_3dsx) {
        std::printf("  Asset           : %s (%.2f MiB)\n",
                    asset_3dsx->name.c_str(),
                    static_cast<double>(asset_3dsx->size_bytes) / (1024.0 * 1024.0));
    }
    std::printf("  Integrity check : SHA256SUMS.txt + atomic swap\n\n");
    std::printf("  [A] Download & Install Update\n");
    std::printf("  [B] Cancel\n");

    while (aptMainLoop()) {
        hidScanInput();
        const u32 kd = hidKeysDown();
        if (kd & (KEY_B | KEY_START)) {
            return;
        }
        if (kd & KEY_A) {
            break;
        }
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }

    std::printf("\n");
    const UpdateInstallResult inst = download_and_install_3dsx_update(
        chk.latest,
        target_3dsx_path,
        transport,
        true,
        [](std::string_view stage) {
            std::printf("  > %.*s\n", static_cast<int>(stage.size()), stage.data());
            gfxFlushBuffers();
            gfxSwapBuffers();
            gspWaitForVBlank();
        });

    if (inst.ok) {
        logger.logf("[updater] installed tag=%s sha256=%s target=%s",
                    inst.installed_tag.c_str(),
                    inst.actual_sha256.c_str(),
                    target_3dsx_path.c_str());
        std::printf("\n  [OK] Updated to %s!\n", inst.installed_tag.c_str());
        std::printf("  SHA-256 verified (%s...)\n", inst.actual_sha256.substr(0, 16).c_str());
        std::printf("  Restart PocketXP to run the new version.\n");
    } else {
        logger.logf("[updater] install failed: %s", inst.error_message.c_str());
        std::printf("\n  [!] Update failed:\n      %s\n", inst.error_message.c_str());
        std::printf("  Existing binary was left untouched.\n");
    }
    std::printf("\n  Press B to return.\n");
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & (KEY_B | KEY_START)) break;
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
}

std::string run_game_picker(const std::vector<GameEntry>& entries,
                            const char* model_name,
                            unsigned long long linear_free_bytes,
                            bool has_dspfirm,
                            pocketxp::input::ControlProfile& global_controls,
                            const std::string& target_3dsx_path,
                            DeviceLogger& logger) {
    consoleInit(GFX_TOP, nullptr);
    std::size_t selected = 0;
    bool dirty = true;
    std::string status_banner;
    const double linear_mib = static_cast<double>(linear_free_bytes) / (1024.0 * 1024.0);

    while (aptMainLoop()) {
        hidScanInput();
        const u32 k_down = hidKeysDown();
        if (k_down & KEY_START) {
            return {};
        }
        if (k_down & KEY_L) {
            const auto next_preset = pocketxp::input::next_control_preset(global_controls.preset);
            global_controls = pocketxp::input::ControlProfile::from_preset(next_preset);
            const bool ok = pocketxp::input::save_control_profile_file(kControlsIniPath, global_controls);
            status_banner = std::string("Controls: ") +
                            pocketxp::input::control_preset_label(global_controls.preset) +
                            (ok ? " (saved)" : " (save failed)");
            dirty = true;
        }
        if (k_down & KEY_Y) {
            run_update_checker(target_3dsx_path, logger);
            dirty = true;
        }
        if (!entries.empty()) {
            if ((k_down & KEY_DOWN) && selected + 1 < entries.size()) {
                ++selected;
                dirty = true;
            }
            if ((k_down & KEY_UP) && selected > 0) {
                --selected;
                dirty = true;
            }
            if (k_down & KEY_X) {
                const std::string slug = sanitize_game_slug(entries[selected].path);
                const std::string save_dir = std::string(kSavesDir) + "/" + slug;
                run_save_backup_manager(entries[selected].label, save_dir);
                dirty = true;
            }
            if (k_down & KEY_A) {
                return entries[selected].path;
            }
        }

        if (dirty) {
            std::printf("\x1b[2J\x1b[H");
            std::printf("==============================================\n");
            std::printf("  %s %s (%s) - %s (%.1f MiB lin)\n",
                        pocketxp::kProjectName,
                        pocketxp::kVersionString,
                        pocketxp::kMilestone,
                        model_name,
                        linear_mib);
            std::printf("  A: Launch   X: Backups   Y: Updates\n");
            std::printf("  L: Controls [%s]   START: Exit\n",
                        pocketxp::input::control_preset_label(global_controls.preset));
            std::printf("==============================================\n");
            if (!has_dspfirm) {
                std::printf("  [!] Audio OFF: missing %s\n", kDspFirmPath);
                std::printf("      Dump DSP firmware to enable 3DS sound.\n");
            }
            if (!status_banner.empty()) {
                std::printf("  [*] %s\n", status_banner.c_str());
            }
            std::printf("\n");
            if (entries.empty()) {
                std::printf("No games found in:\n  %s\n\n", kGamesDir);
                std::printf("Copy a .pxp archive or game folder there,\n");
                std::printf("or place a default archive at:\n  %s\n", kBootPxpPath);
            } else {
                const std::size_t max_rows = has_dspfirm ? 14 : 12;
                const std::size_t start = (selected >= max_rows) ? (selected - max_rows + 1) : 0;
                const std::size_t end = std::min(entries.size(), start + max_rows);
                for (std::size_t i = start; i < end; ++i) {
                    std::printf("%s %s\n", (i == selected) ? ">" : " ", entries[i].label.c_str());
                }
            }
            dirty = false;
        }

        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
    return {};
}

// ============================================================================
// Self-contained clean-room 5x7 ASCII font & 320x240 bottom-screen HUD deck
// ============================================================================

struct Glyph5x7 {
    std::array<std::uint8_t, 7> rows;
};

Glyph5x7 lookup_glyph5x7(char c) noexcept {
    const unsigned char uc = static_cast<unsigned char>(c);
    const char up = static_cast<char>(std::toupper(uc));
    switch (up) {
        case '0': return {{0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}};
        case '1': return {{0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}};
        case '2': return {{0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}};
        case '3': return {{0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}};
        case '4': return {{0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}};
        case '5': return {{0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}};
        case '6': return {{0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}};
        case '7': return {{0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}};
        case '8': return {{0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}};
        case '9': return {{0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}};
        case 'A': return {{0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}};
        case 'B': return {{0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}};
        case 'C': return {{0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}};
        case 'D': return {{0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}};
        case 'E': return {{0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}};
        case 'F': return {{0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}};
        case 'G': return {{0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}};
        case 'H': return {{0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}};
        case 'I': return {{0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}};
        case 'J': return {{0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C}};
        case 'K': return {{0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}};
        case 'L': return {{0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}};
        case 'M': return {{0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}};
        case 'N': return {{0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}};
        case 'O': return {{0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}};
        case 'P': return {{0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}};
        case 'Q': return {{0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}};
        case 'R': return {{0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}};
        case 'S': return {{0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}};
        case 'T': return {{0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}};
        case 'U': return {{0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}};
        case 'V': return {{0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}};
        case 'W': return {{0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}};
        case 'X': return {{0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}};
        case 'Y': return {{0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}};
        case 'Z': return {{0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}};
        case '.': return {{0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}};
        case ':': return {{0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00}};
        case '-': return {{0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}};
        case '_': return {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F}};
        case '/': return {{0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}};
        case '+': return {{0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}};
        case '=': return {{0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00}};
        case '|': return {{0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}};
        case '%': return {{0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03}};
        case '(': return {{0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}};
        case ')': return {{0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}};
        case '[': return {{0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E}};
        case ']': return {{0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E}};
        case '>': return {{0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08}};
        case '<': return {{0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02}};
        case '!': return {{0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}};
        case '?': return {{0x0E, 0x11, 0x01, 0x06, 0x04, 0x00, 0x04}};
        case ' ': return {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
        default:  return {{0x00, 0x00, 0x0E, 0x0E, 0x0E, 0x00, 0x00}};
    }
}

struct HudSnapshot {
    const char* model_short = "3DS";
    std::string game_slug;
    std::uint64_t frame_index = 0;
    double fps = 0.0;
    double frame_ms = 0.0;
    std::uint32_t draw_calls = 0;
    std::uint32_t virtual_w = 640;
    std::uint32_t virtual_h = 480;
    std::size_t linear_free = 0;
    std::size_t heap_used = 0;
    std::size_t vram_free = 0;
    std::uint32_t tex_count = 0;
    std::size_t tex_used = 0;
    std::size_t tex_budget = 0;
    std::uint64_t tex_evictions = 0;
    std::uint64_t vbo_overflows = 0;
    bool audio_ready = false;
    int audio_core = -1;
    std::size_t se_cache_used = 0;
    std::uint32_t se_active = 0;
    bool stream_playing = false;
    bool stretch_top = false;
    bool smooth_scaling = true;
    bool turbo_mode = false;
    pocketxp::pal::TouchMouseMode touch_mode = pocketxp::pal::TouchMouseMode::Absolute;
    bool expanded = true;
    bool autosave_badge = false;
    std::uint32_t autosave_minutes = 0;
    pocketxp::core::HudTab active_tab = pocketxp::core::HudTab::System;
    pocketxp::core::BatteryStatus battery{};
    std::string clock_time = "00:00:00";
    std::string clock_date = "2000-01-01";
    std::string session_time = "00:00:00";
    bool custom_bottom_attached = false;
    pocketxp::input::ControlProfile controls =
        pocketxp::input::ControlProfile::from_preset(pocketxp::input::ControlPreset::Standard);
    std::string ctrl_status;
};

class PtmuGuard {
public:
    PtmuGuard() : ok_(R_SUCCEEDED(ptmuInit())) {}
    ~PtmuGuard() {
        if (ok_) {
            ptmuExit();
            ok_ = false;
        }
    }

    PtmuGuard(const PtmuGuard&) = delete;
    PtmuGuard& operator=(const PtmuGuard&) = delete;

    bool ok() const noexcept { return ok_; }

    pocketxp::core::BatteryStatus poll() const noexcept {
        pocketxp::core::BatteryStatus status{};
        if (!ok_) {
            return status;
        }
        u8 level = 0;
        u8 charging = 0;
        if (R_SUCCEEDED(PTMU_GetBatteryLevel(&level))) {
            status.available = true;
            status.level = std::min<std::uint8_t>(5, level);
            if (R_SUCCEEDED(PTMU_GetBatteryChargeState(&charging))) {
                status.charging = (charging != 0);
            }
        }
        return status;
    }

private:
    bool ok_ = false;
};

std::uint64_t query_sd_free_bytes() noexcept {
    struct statvfs sv{};
    if (::statvfs("sdmc:/", &sv) != 0) {
        return 0;
    }
    return static_cast<std::uint64_t>(sv.f_bavail) * static_cast<std::uint64_t>(sv.f_frsize);
}

std::string format_clock_hhmm() {
    const std::time_t now = std::time(nullptr);
    struct tm tm_buf{};
    if (!localtime_r(&now, &tm_buf)) {
        return "00:00";
    }
    char out[16];
    std::snprintf(out, sizeof(out), "%02d:%02d",
                  std::clamp(tm_buf.tm_hour, 0, 23),
                  std::clamp(tm_buf.tm_min, 0, 59));
    return out;
}

std::string try_read_direct_boot_handoff(DeviceLogger& logger) {
    // 1. Check APT deliver-arg first (when jumped to from a Home Menu forwarder .cia).
    std::array<std::uint8_t, 0x300> deliver_buf{};
    std::array<std::uint8_t, 0x20> hmac{};
    u64 sender_tid = 0;
    bool received = false;
    const Result rc = APT_ReceiveDeliverArg(
        deliver_buf.data(), deliver_buf.size(), hmac.data(), &sender_tid, &received);
    if (R_SUCCEEDED(rc) && received) {
        const auto parsed = pocketxp::launcher::parse_deliver_arg_payload(
            deliver_buf.data(), deliver_buf.size(), true);
        if (parsed.found) {
            struct stat st{};
            if (::stat(parsed.game_path.c_str(), &st) == 0 &&
                (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))) {
                logger.logf("[handoff] apt_deliver_arg sender=0x%016llx target=%s",
                            static_cast<unsigned long long>(sender_tid),
                            parsed.game_path.c_str());
                // Also clean up any stale next_boot.txt left by the same forwarder.
                std::remove(kNextBootPath);
                return parsed.game_path;
            }
            logger.logf("[handoff] apt_deliver_arg target missing: %s", parsed.game_path.c_str());
        } else if (!parsed.error.empty()) {
            logger.logf("[handoff] apt_deliver_arg ignored: %s", parsed.error.c_str());
        }
    }

    // 2. Check one-shot sdmc:/3ds/pocketxp/next_boot.txt (always consumed/deleted immediately).
    const auto nb = pocketxp::launcher::consume_next_boot_file(kNextBootPath, true, true);
    if (nb.found) {
        logger.logf("[handoff] next_boot.txt target=%s", nb.game_path.c_str());
        return nb.game_path;
    }
    if (!nb.error.empty()) {
        logger.logf("[handoff] next_boot.txt rejected: %s", nb.error.c_str());
    }
    return {};
}

std::string run_graphical_launcher(const char* model_name,
                                   const char* model_short,
                                   unsigned long long linear_free_bytes,
                                   bool has_dspfirm,
                                   pocketxp::input::ControlProfile& global_controls,
                                   const std::string& target_3dsx_path,
                                   DeviceLogger& logger) {
    pocketxp::platform::n3ds::GraphicsCitro3DBackend gfx(kSprite2dShbin_data, kSprite2dShbin_size);
    if (!gfx.init(pocketxp::launcher::launcher_layout::kTopW,
                  pocketxp::launcher::launcher_layout::kTopH)) {
        logger.logf("[launcher] citro3d init failed; falling back to text console picker");
        const auto legacy_entries = scan_games_dir(kGamesDir);
        return run_game_picker(legacy_entries, model_name, linear_free_bytes, has_dspfirm,
                               global_controls, target_3dsx_path, logger);
    }
    gfx.set_stretch_top_screen(true);
    gfx.set_smooth_scaling(false);

    pocketxp::pal::BitmapDesc top_desc{};
    top_desc.width = pocketxp::launcher::launcher_layout::kTopW;
    top_desc.height = pocketxp::launcher::launcher_layout::kTopH;
    top_desc.format = pocketxp::pal::PixelFormat::RGBA8888;
    top_desc.mutable_cpu = true;

    pocketxp::launcher::LauncherRenderer renderer;
    pocketxp::launcher::LauncherUiState ui_state;
    ui_state.has_dspfirm = has_dspfirm;
    ui_state.model_short = model_short ? model_short : "3DS";
    ui_state.linear_free_bytes = linear_free_bytes;
    ui_state.sd_free_bytes = query_sd_free_bytes();
    ui_state.control_preset = global_controls.preset;
    ui_state.clock_time = format_clock_hhmm();

    PtmuGuard ptmu;
    ui_state.battery = ptmu.poll();

    pocketxp::launcher::LibraryScanOptions scan_opts;
    scan_opts.games_dir = kGamesDir;
    scan_opts.saves_dir = kSavesDir;
    scan_opts.covers_dir = kCoversDir;
    scan_opts.thumb_cache_dir = kThumbCacheDir;
    scan_opts.load_thumbnails = true;
    std::vector<pocketxp::launcher::LauncherEntry> entries =
        pocketxp::launcher::scan_game_library(scan_opts);
    logger.logf("[launcher] graphical dual-screen library scanned: %lu game(s)",
                static_cast<unsigned long>(entries.size()));

    renderer.render_library(entries, ui_state);
    const pocketxp::pal::TextureHandle top_tex = gfx.create_texture(
        top_desc,
        renderer.top_rgba(),
        static_cast<std::size_t>(top_desc.width) * top_desc.height * 4U);

    auto present_dual_frame = [&]() {
        if (top_tex.valid()) {
            const pocketxp::pal::ViewportRect full_top{
                0, 0, static_cast<std::int32_t>(top_desc.width),
                static_cast<std::int32_t>(top_desc.height)};
            gfx.update_texture_region(
                top_tex,
                full_top,
                renderer.top_rgba(),
                static_cast<std::size_t>(top_desc.width) * top_desc.height * 4U,
                top_desc.width * 4U);
        }
        gfx.set_bottom_hud_rgba(renderer.bottom_rgba(),
                                pocketxp::launcher::LauncherRenderer::bottom_width(),
                                pocketxp::launcher::LauncherRenderer::bottom_height());

        gfx.begin_frame();
        if (top_tex.valid()) {
            pocketxp::pal::SpriteDrawCmd cmd{};
            cmd.texture = top_tex;
            cmd.src_w = static_cast<float>(top_desc.width);
            cmd.src_h = static_cast<float>(top_desc.height);
            gfx.draw_quad(cmd);
        }
        gfx.end_frame();
        gfx.present();
    };

    auto run_graphical_backups = [&](pocketxp::launcher::LauncherEntry& game) {
        using pocketxp::vfs::SaveBackupManager;
        const std::string save_dir = std::string(kSavesDir) + "/" + game.slug;
        auto backups = SaveBackupManager::list_backups(save_dir);
        std::size_t sel = 0;
        bool confirming = false;
        std::string status_msg;
        bool sub_dirty = true;
        bool prev_touch = false;

        while (aptMainLoop()) {
            hidScanInput();
            const u32 kd = hidKeysDown();
            const u32 kh = hidKeysHeld();
            const bool touch_now = (kh & KEY_TOUCH) != 0;
            const bool touch_edge = touch_now && !prev_touch;
            prev_touch = touch_now;

            int tx = 0, ty = 0;
            if (touch_edge) {
                touchPosition tp{};
                hidTouchRead(&tp);
                tx = tp.px;
                ty = tp.py;
            }

            const bool press_a =
                (kd & KEY_A) != 0 || (touch_edge && tx >= 6 && tx < 156 && ty >= 204 && ty < 236);
            const bool press_b = (kd & (KEY_B | KEY_START)) != 0 ||
                                 (touch_edge && tx >= 164 && tx < 314 && ty >= 204 && ty < 236);

            if (confirming) {
                if (press_b) {
                    confirming = false;
                    status_msg = "RESTORE CANCELLED.";
                    sub_dirty = true;
                } else if (press_a && sel < backups.size()) {
                    std::string err;
                    const auto chosen = backups[sel];
                    if (SaveBackupManager::restore_backup(save_dir, chosen.filename, &err)) {
                        status_msg = "RESTORED " + chosen.filename + " (UNDO SAVED)";
                        backups = SaveBackupManager::list_backups(save_dir);
                        if (sel >= backups.size() && !backups.empty()) {
                            sel = backups.size() - 1;
                        }
                    } else {
                        status_msg = "RESTORE FAILED: " + err;
                    }
                    confirming = false;
                    sub_dirty = true;
                }
            } else {
                if (press_b) {
                    break;
                }
                if (!backups.empty()) {
                    if ((kd & KEY_DOWN) && sel + 1 < backups.size()) {
                        ++sel;
                        sub_dirty = true;
                    }
                    if ((kd & KEY_UP) && sel > 0) {
                        --sel;
                        sub_dirty = true;
                    }
                    if (touch_edge && ty >= 26 && ty < 194) {
                        const std::size_t max_rows = 6;
                        const std::size_t start = (sel >= max_rows) ? (sel - max_rows + 1) : 0;
                        const std::size_t row = static_cast<std::size_t>((ty - 26) / 28);
                        if (start + row < backups.size()) {
                            sel = start + row;
                            sub_dirty = true;
                        }
                    }
                    if (press_a) {
                        if (backups[sel].is_backup) {
                            confirming = true;
                            sub_dirty = true;
                        } else {
                            status_msg = "PICK A .BAK1..3 OR .PRE_RESTORE.BAK ENTRY.";
                            sub_dirty = true;
                        }
                    }
                }
            }

            if (sub_dirty) {
                renderer.render_backups(game, backups, sel, confirming, status_msg, ui_state);
                sub_dirty = false;
            }
            present_dual_frame();
        }

        // Refresh save/backup counts on the library entry.
        game.save_count = 0;
        game.backup_count = 0;
        for (const auto& b : SaveBackupManager::list_backups(save_dir)) {
            if (b.is_backup) ++game.backup_count;
            else ++game.save_count;
        }
    };

    auto run_graphical_updater = [&]() {
        using namespace pocketxp::net;
        std::vector<std::string> lines = {"CHECKING GITHUB RELEASES..."};
        renderer.render_updater(pocketxp::kVersionString, "...", target_3dsx_path, lines, false,
                                true, ui_state);
        present_dual_frame();

        const HttpGetFn transport = make_default_http_get();
        const UpdateCheckResult chk =
            check_github_release_update(pocketxp::kVersionString, transport);

        bool can_install = false;
        std::string latest_ver = "N/A";
        if (!chk.ok) {
            logger.logf("[updater] check failed: %s", chk.error_message.c_str());
            lines = {"CHECK FAILED:", chk.error_message};
        } else {
            latest_ver = chk.latest.tag_name;
            logger.logf("[updater] current=v%s latest=%s update_available=%d",
                        pocketxp::kVersionString, latest_ver.c_str(),
                        chk.update_available ? 1 : 0);
            if (!chk.update_available) {
                lines = {"POCKETXP IS ALREADY UP TO DATE!"};
            } else {
                can_install = true;
                lines = {"UPDATE READY: " + latest_ver, "SHA256SUMS.TXT + ATOMIC .3DSX SWAP"};
            }
        }

        bool done = false;
        bool prev_touch = false;
        renderer.render_updater(pocketxp::kVersionString, latest_ver, target_3dsx_path, lines,
                                can_install, false, ui_state);
        while (aptMainLoop() && !done) {
            hidScanInput();
            const u32 kd = hidKeysDown();
            const u32 kh = hidKeysHeld();
            const bool touch_now = (kh & KEY_TOUCH) != 0;
            const bool touch_edge = touch_now && !prev_touch;
            prev_touch = touch_now;
            int tx = 0, ty = 0;
            if (touch_edge) {
                touchPosition tp{};
                hidTouchRead(&tp);
                tx = tp.px;
                ty = tp.py;
            }
            const bool press_a =
                (kd & KEY_A) != 0 || (touch_edge && tx >= 6 && tx < 156 && ty >= 204 && ty < 236);
            const bool press_b = (kd & (KEY_B | KEY_START)) != 0 ||
                                 (touch_edge && tx >= 164 && tx < 314 && ty >= 204 && ty < 236);

            if (press_b) {
                break;
            }
            if (can_install && press_a) {
                can_install = false;
                lines.push_back("DOWNLOADING UPDATE...");
                renderer.render_updater(pocketxp::kVersionString, latest_ver, target_3dsx_path,
                                        lines, false, true, ui_state);
                present_dual_frame();

                const UpdateInstallResult inst = download_and_install_3dsx_update(
                    chk.latest, target_3dsx_path, transport, true,
                    [&](std::string_view stage) {
                        lines.emplace_back(stage);
                        renderer.render_updater(pocketxp::kVersionString, latest_ver,
                                                target_3dsx_path, lines, false, true, ui_state);
                        present_dual_frame();
                    });
                if (inst.ok) {
                    logger.logf("[updater] installed tag=%s sha256=%s", inst.installed_tag.c_str(),
                                inst.actual_sha256.c_str());
                    lines.push_back("OK! UPDATED TO " + inst.installed_tag);
                    lines.push_back("RESTART POCKETXP TO RUN NEW VERSION.");
                } else {
                    logger.logf("[updater] install failed: %s", inst.error_message.c_str());
                    lines.push_back("UPDATE FAILED: " + inst.error_message);
                }
                renderer.render_updater(pocketxp::kVersionString, latest_ver, target_3dsx_path,
                                        lines, false, false, ui_state);
            }
            present_dual_frame();
        }
    };

    std::string chosen_path;
    bool dirty = true;
    bool prev_touch = false;
    u64 last_telemetry_ms = osGetTime();

    while (aptMainLoop()) {
        hidScanInput();
        const u32 kd = hidKeysDown();
        const u32 kh = hidKeysHeld();

        const u64 now_ms = osGetTime();
        if (now_ms - last_telemetry_ms >= 2000ULL) {
            last_telemetry_ms = now_ms;
            ui_state.clock_time = format_clock_hhmm();
            ui_state.battery = ptmu.poll();
            ui_state.linear_free_bytes = static_cast<std::uint64_t>(linearSpaceFree());
            dirty = true;
        }

        pocketxp::launcher::LauncherAction action = pocketxp::launcher::LauncherAction::None;

        // Hardware D-Pad / face buttons.
        if (kd & KEY_START) {
            action = pocketxp::launcher::LauncherAction::Exit;
        } else if (kd & KEY_A) {
            if (!entries.empty()) action = pocketxp::launcher::LauncherAction::LaunchSelected;
        } else if (kd & KEY_X) {
            if (!entries.empty()) action = pocketxp::launcher::LauncherAction::OpenBackups;
        } else if (kd & KEY_L) {
            action = pocketxp::launcher::LauncherAction::CycleControls;
        } else if (kd & KEY_Y) {
            action = pocketxp::launcher::LauncherAction::OpenUpdates;
        } else if (kd & (KEY_DOWN | KEY_RIGHT)) {
            if (ui_state.move_selection(+1, entries.size())) dirty = true;
        } else if (kd & (KEY_UP | KEY_LEFT)) {
            if (ui_state.move_selection(-1, entries.size())) dirty = true;
        }

        // Bottom-screen touch input.
        const bool touch_now = (kh & KEY_TOUCH) != 0;
        if (touch_now && !prev_touch && action == pocketxp::launcher::LauncherAction::None) {
            touchPosition tp{};
            hidTouchRead(&tp);
            bool sel_changed = false;
            action = pocketxp::launcher::handle_launcher_touch(
                tp.px, tp.py, ui_state, entries.size(), &sel_changed);
            if (sel_changed) dirty = true;
        }
        prev_touch = touch_now;

        if (action == pocketxp::launcher::LauncherAction::Exit) {
            chosen_path.clear();
            break;
        }
        if (action == pocketxp::launcher::LauncherAction::LaunchSelected &&
            ui_state.selected < entries.size()) {
            chosen_path = entries[ui_state.selected].path;
            break;
        }
        if (action == pocketxp::launcher::LauncherAction::CycleControls) {
            const auto next_preset =
                pocketxp::input::next_control_preset(global_controls.preset);
            global_controls = pocketxp::input::ControlProfile::from_preset(next_preset);
            const bool ok =
                pocketxp::input::save_control_profile_file(kControlsIniPath, global_controls);
            ui_state.control_preset = global_controls.preset;
            ui_state.status_banner =
                std::string("CONTROLS: ") +
                pocketxp::input::control_preset_label(global_controls.preset) +
                (ok ? " (SAVED)" : " (SAVE ERR)");
            dirty = true;
        } else if (action == pocketxp::launcher::LauncherAction::OpenBackups &&
                   ui_state.selected < entries.size()) {
            run_graphical_backups(entries[ui_state.selected]);
            dirty = true;
        } else if (action == pocketxp::launcher::LauncherAction::OpenUpdates) {
            run_graphical_updater();
            dirty = true;
        }

        if (dirty) {
            ui_state.clamp_selection(entries.size());
            renderer.render_library(entries, ui_state);
            dirty = false;
        }

        present_dual_frame();
    }

    if (top_tex.valid()) {
        gfx.destroy_texture(top_tex);
    }
    gfx.shutdown();
    return chosen_path;
}

class BottomHudRenderer {
public:
    static constexpr int kW = pocketxp::core::hud_layout::kScreenW;
    static constexpr int kH = pocketxp::core::hud_layout::kScreenH;

    BottomHudRenderer() : pixels_(static_cast<std::size_t>(kW) * kH * 4U, 0) {}

    const std::uint8_t* data() const noexcept { return pixels_.data(); }

    void render_loading(const char* model_short,
                        const std::string& game_slug,
                        std::string_view stage,
                        std::size_t current,
                        std::size_t total) {
        const std::uint32_t c_bg = 0x0E1525FFU;
        const std::uint32_t c_hdr = 0x111E36FFU;
        const std::uint32_t c_card = 0x18243EFFU;
        const std::uint32_t c_border = 0x2A3D66FFU;
        const std::uint32_t c_cyan = 0x38BDF8FFU;
        const std::uint32_t c_green = 0x34D399FFU;
        const std::uint32_t c_white = 0xF8FAFCFFU;
        const std::uint32_t c_dim = 0x94A3B8FFU;

        fill_rect(0, 0, kW, kH, c_bg);
        fill_rect(0, 0, kW, 24, c_hdr);
        fill_rect(0, 22, kW, 2, c_cyan);
        char title[48];
        std::snprintf(title, sizeof(title), "POCKETXP %s", pocketxp::kVersionString);
        draw_text(8, 8, title, 1, c_white);
        draw_text(276, 8, model_short ? model_short : "3DS", 1, c_green);

        draw_box(12, 54, kW - 24, 132, c_card, c_border);
        draw_text(24, 68, "LOADING PROJECT", 2, c_cyan);

        std::string slug_disp = game_slug.substr(0, 34);
        draw_text(24, 92, slug_disp.c_str(), 1, c_white);

        std::string stage_disp(stage.substr(0, 36));
        draw_text(24, 114, stage_disp.c_str(), 1, c_dim);

        // Progress bar frame & filled indicator.
        const int bar_x = 24;
        const int bar_y = 132;
        const int bar_w = kW - 48;
        const int bar_h = 20;
        draw_box(bar_x, bar_y, bar_w, bar_h, c_bg, c_cyan);
        const std::size_t clamped_total = std::max<std::size_t>(1, total);
        const std::size_t clamped_cur = std::min(current, clamped_total);
        const int fill_w = static_cast<int>(
            (static_cast<std::uint64_t>(bar_w - 4) * clamped_cur) / clamped_total);
        if (fill_w > 0) {
            fill_rect(bar_x + 2, bar_y + 2, fill_w, bar_h - 4, c_green);
        }

        const unsigned int pct = static_cast<unsigned int>((clamped_cur * 100ULL) / clamped_total);
        char pct_buf[40];
        std::snprintf(pct_buf, sizeof(pct_buf), "%3u%%  (%lu / %lu)",
                      pct,
                      static_cast<unsigned long>(clamped_cur),
                      static_cast<unsigned long>(clamped_total));
        draw_text(24, 160, pct_buf, 1, c_white);
    }

    void render(const HudSnapshot& s) {
        namespace layout = pocketxp::core::hud_layout;
        // Palette: RGBA8888 (clean dark slate + cyan/emerald/amber/crimson accents).
        const std::uint32_t c_bg = 0x0E1525FFU;
        const std::uint32_t c_hdr = 0x111E36FFU;
        const std::uint32_t c_card = 0x18243EFFU;
        const std::uint32_t c_border = 0x2A3D66FFU;
        const std::uint32_t c_cyan = 0x38BDF8FFU;
        const std::uint32_t c_cyan_bg = 0x163A59FFU;
        const std::uint32_t c_green = 0x34D399FFU;
        const std::uint32_t c_green_bg = 0x114232FFU;
        const std::uint32_t c_amber = 0xFBBF24FFU;
        const std::uint32_t c_red = 0xEF4444FFU;
        const std::uint32_t c_red_bg = 0x5C1A24FFU;
        const std::uint32_t c_btn_bg = 0x1E2F52FFU;
        const std::uint32_t c_btn_border = 0x4A6FA5FFU;
        const std::uint32_t c_white = 0xF8FAFCFFU;
        const std::uint32_t c_dim = 0x94A3B8FFU;

        fill_rect(0, 0, kW, kH, c_bg);

        if (!s.expanded) {
            draw_box(6, 6, kW - 12, 204, c_card, c_border);
            draw_text(70, 96, "TOUCH TRACKPAD", 1, c_dim);
            draw_text(42, 112, s.touch_mode == pocketxp::pal::TouchMouseMode::Absolute
                                   ? "MODE: ABSOLUTE POINTER"
                                   : "MODE: RELATIVE POINTER",
                      1, c_cyan);
            if (s.autosave_badge) {
                draw_box(236, 12, 72, 16, c_green_bg, c_green);
                draw_text(245, 16, "AUTOSAVED", 1, c_green);
            }
            fill_rect(0, 216, kW, 24, c_hdr);
            fill_rect(0, 216, kW, 2, c_cyan);
            char bar[64];
            std::snprintf(bar, sizeof(bar), "FPS %.1f  LIN %.1fM  %s%s",
                          s.fps, static_cast<double>(s.linear_free) / (1024.0 * 1024.0),
                          s.audio_ready ? "" : "NO DSP  ",
                          s.turbo_mode ? "2X SEL:HUD" : "SEL:HUD");
            draw_text(10, 224, bar, 1, c_white);
            return;
        }

        // Shared header bar with [SYS], [WATCH], and [CTRL] tabs.
        fill_rect(0, 0, kW, 24, c_hdr);
        fill_rect(0, 22, kW, 2, c_cyan);
        char title[48];
        std::snprintf(title, sizeof(title), "PXP %s", pocketxp::kVersionString);
        draw_text(8, 8, title, 1, c_white);

        const bool is_sys = (s.active_tab == pocketxp::core::HudTab::System);
        const bool is_watch = (s.active_tab == pocketxp::core::HudTab::Watch);
        const bool is_ctrl = (s.active_tab == pocketxp::core::HudTab::Controls);
        draw_button(layout::kTabSys, "SYS",
                    is_sys ? c_cyan_bg : c_btn_bg,
                    is_sys ? c_cyan : c_border,
                    is_sys ? c_white : c_dim);
        draw_button(layout::kTabWatch, "WATCH",
                    is_watch ? c_cyan_bg : c_btn_bg,
                    is_watch ? c_cyan : c_border,
                    is_watch ? c_white : c_dim);
        draw_button(layout::kTabCtrl, "CTRL",
                    is_ctrl ? c_cyan_bg : c_btn_bg,
                    is_ctrl ? c_cyan : c_border,
                    is_ctrl ? c_white : c_dim);
        draw_text(276, 8, s.model_short, 1, c_green);

        if (is_ctrl) {
            using pocketxp::input::PhysicalInput;
            char preset_btn[40];
            std::snprintf(preset_btn, sizeof(preset_btn), "PRESET: %s",
                          pocketxp::input::control_preset_label(s.controls.preset));
            draw_button(layout::kCtrlBtnPreset, preset_btn, c_cyan_bg, c_cyan, c_white);
            draw_button(layout::kCtrlBtnReset, "RESET STD", c_btn_bg, c_btn_border, c_amber);

            auto draw_remap_tile = [&](const pocketxp::core::HudRect& r,
                                       const char* phys_lbl,
                                       PhysicalInput phys) {
                const auto act = s.controls.binding(phys);
                const bool is_sys_act =
                    (act == pocketxp::input::ControlAction::SysToggleTurbo ||
                     act == pocketxp::input::ControlAction::SysQuickSave ||
                     act == pocketxp::input::ControlAction::SysToggleStretch ||
                     act == pocketxp::input::ControlAction::SysToggleHud);
                draw_box(r.x, r.y, r.w, r.h, c_card, is_sys_act ? c_amber : c_btn_border);
                draw_text(r.x + 6, r.y + 8, phys_lbl, 1, c_dim);
                std::string act_lbl = pocketxp::input::control_action_name(act);
                if (act_lbl.size() > 10) {
                    act_lbl = act_lbl.substr(0, 10);
                }
                const int tw = static_cast<int>(act_lbl.size()) * 6 - 1;
                const int tx = r.x + std::max(4, (r.w - tw) / 2);
                draw_text(tx, r.y + 28, act_lbl.c_str(), 1, is_sys_act ? c_amber : c_cyan);
            };

            draw_remap_tile(layout::kCtrlBtnMapA, "3DS A", PhysicalInput::A);
            draw_remap_tile(layout::kCtrlBtnMapB, "3DS B", PhysicalInput::B);
            draw_remap_tile(layout::kCtrlBtnMapX, "3DS X", PhysicalInput::X);
            draw_remap_tile(layout::kCtrlBtnMapY, "3DS Y", PhysicalInput::Y);
            draw_remap_tile(layout::kCtrlBtnMapL, "3DS L", PhysicalInput::L);
            draw_remap_tile(layout::kCtrlBtnMapR, "3DS R", PhysicalInput::R);
            draw_remap_tile(layout::kCtrlBtnMapZL, "N3DS ZL", PhysicalInput::ZL);
            draw_remap_tile(layout::kCtrlBtnMapZR, "N3DS ZR", PhysicalInput::ZR);

            if (!s.ctrl_status.empty()) {
                draw_text(8, 179, s.ctrl_status.substr(0, 48).c_str(), 1, c_green);
            } else {
                draw_text(8, 179, "TAP TILE TO REMAP  C-STK:F6/F7/Y/Z", 1, c_dim);
            }

            draw_button(layout::kCtrlBtnSaveGame, "SAVE GAME", c_green_bg, c_green, c_white);
            draw_button(layout::kCtrlBtnSaveGlobal, "SAVE GLB", c_btn_bg, c_cyan, c_white);
            draw_button(layout::kCtrlBtnSys, "SYS", c_cyan_bg, c_cyan, c_white);
            draw_button(layout::kCtrlBtnExit, "EXIT", c_red_bg, c_red, c_white);
            return;
        }

        if (is_watch) {
            // Card 1: Live 3DS system clock & session timer.
            draw_box(6, 28, 308, 60, c_card, c_border);
            draw_text(12, 34, "3DS SYSTEM CLOCK", 1, c_dim);
            draw_text(12, 48, s.clock_time.c_str(), 2, c_white);
            draw_text(12, 72, s.clock_date.c_str(), 1, c_cyan);

            draw_text(182, 34, "SESSION TIMER", 1, c_dim);
            draw_text(182, 48, s.session_time.c_str(), 1, c_green);
            if (s.autosave_badge) {
                draw_box(182, 64, 72, 16, c_green_bg, c_green);
                draw_text(191, 68, "AUTOSAVED", 1, c_green);
            } else if (s.custom_bottom_attached) {
                draw_text(182, 68, "SEL: RETURN APP", 1, c_amber);
            } else {
                char fps_mini[32];
                std::snprintf(fps_mini, sizeof(fps_mini), "FPS %.1f  %s",
                              s.fps, s.turbo_mode ? "2X" : "1X");
                draw_text(182, 68, fps_mini, 1, c_dim);
            }

            // Card 2: Real 3DS battery meter (PTMU) + Autosave status.
            draw_box(6, 94, 308, 50, c_card, c_border);
            const std::string bat_label = pocketxp::core::format_battery_label(s.battery);
            const std::uint32_t bat_color =
                !s.battery.available
                    ? c_dim
                    : (s.battery.charging
                           ? c_cyan
                           : (s.battery.level >= 3 ? c_green
                                                   : (s.battery.level == 2 ? c_amber : c_red)));
            draw_text(12, 102, bat_label.c_str(), 1, bat_color);

            // 5-segment graphical battery bar.
            draw_box(12, 116, 116, 18, c_bg, s.battery.charging ? c_cyan : c_border);
            fill_rect(128, 121, 4, 8, s.battery.charging ? c_cyan : c_border);
            if (s.battery.available) {
                for (int seg = 0; seg < 5; ++seg) {
                    if (seg < static_cast<int>(s.battery.level)) {
                        fill_rect(16 + seg * 22, 120, 18, 10, bat_color);
                    } else {
                        fill_rect(16 + seg * 22, 120, 18, 10, c_hdr);
                    }
                }
            } else {
                draw_text(44, 121, "NO PTMU", 1, c_dim);
            }

            const std::string auto_lbl = pocketxp::core::format_autosave_label(s.autosave_minutes);
            char auto_line[40];
            std::snprintf(auto_line, sizeof(auto_line), "AUTOSAVE: %s", auto_lbl.c_str());
            draw_text(152, 102, auto_line, 1, s.autosave_minutes > 0 ? c_green : c_dim);
            draw_text(152, 118, s.audio_ready ? "AUDIO: NDSP OK" : "AUDIO: NO DSPFIRM", 1,
                      s.audio_ready ? c_cyan : c_amber);
            char slug_short[32];
            std::snprintf(slug_short, sizeof(slug_short), "ID: %.20s", s.game_slug.c_str());
            draw_text(152, 130, slug_short, 1, c_dim);

            // Row 1: Companion quick controls.
            char auto_btn[20];
            std::snprintf(auto_btn, sizeof(auto_btn), "AUTO:%s", auto_lbl.c_str());
            draw_button(layout::kWatchBtnAutosave, auto_btn,
                        s.autosave_minutes > 0 ? c_green_bg : c_btn_bg,
                        s.autosave_minutes > 0 ? c_green : c_btn_border,
                        c_white);
            draw_button(layout::kWatchBtnSaveNow, "SAVE NOW", c_btn_bg, c_cyan, c_white);
            draw_button(layout::kWatchBtnMenuX, "MENU (X)", c_btn_bg, c_btn_border, c_white);
            draw_button(layout::kWatchBtnQuickF5, "QUICK F5", c_btn_bg, c_btn_border, c_white);

            // Row 2: Display & system deck.
            draw_button(layout::kWatchBtnScale, s.stretch_top ? "FULL" : "FIT",
                        c_btn_bg, c_btn_border, c_white);
            draw_button(layout::kWatchBtnTurbo, s.turbo_mode ? "2X" : "1X",
                        s.turbo_mode ? c_amber : c_btn_bg,
                        s.turbo_mode ? c_cyan : c_btn_border,
                        s.turbo_mode ? c_bg : c_white);
            draw_button(layout::kWatchBtnFilter, s.smooth_scaling ? "SMOOTH" : "SHARP",
                        c_btn_bg, c_btn_border, c_white);
            draw_button(layout::kWatchBtnSys, "SYS", c_cyan_bg, c_cyan, c_white);
            draw_button(layout::kWatchBtnHide, s.custom_bottom_attached ? "APP" : "HIDE",
                        c_btn_bg, c_btn_border, c_cyan);
            draw_button(layout::kWatchBtnExit, "EXIT", c_red_bg, c_red, c_white);
            return;
        }

        // System telemetry tab.
        char slug_line[56];
        std::string slug_disp = s.game_slug.substr(0, s.autosave_badge ? 22 : 32);
        std::snprintf(slug_line, sizeof(slug_line), "GAME: %s", slug_disp.c_str());
        draw_text(8, 29, slug_line, 1, c_cyan);
        if (s.autosave_badge) {
            draw_box(240, 26, 74, 13, c_green_bg, c_green);
            draw_text(250, 29, "AUTOSAVED", 1, c_green);
        } else if (s.custom_bottom_attached) {
            draw_text(250, 29, "SEL:APP", 1, c_amber);
        }

        // Card 1: Frame timing.
        draw_box(6, 42, 150, 44, c_card, c_border);
        draw_text(12, 48, "FRAME RATE", 1, c_dim);
        char fps_buf[24];
        std::snprintf(fps_buf, sizeof(fps_buf), "%.1f", s.fps);
        draw_text(12, 62, fps_buf, 2, (s.fps >= 45.0) ? c_green : (s.fps >= 25.0 ? c_amber : c_red));
        char ms_buf[32];
        std::snprintf(ms_buf, sizeof(ms_buf), "%.1fMS", s.frame_ms);
        draw_text(98, 60, ms_buf, 1, c_white);
        char drw_buf[32];
        std::snprintf(drw_buf, sizeof(drw_buf), "DRW:%u", static_cast<unsigned int>(s.draw_calls));
        draw_text(98, 72, drw_buf, 1, c_dim);

        // Card 2: Memory.
        draw_box(164, 42, 150, 44, c_card, c_border);
        const double lin_mib = static_cast<double>(s.linear_free) / (1024.0 * 1024.0);
        const double heap_mib = static_cast<double>(s.heap_used) / (1024.0 * 1024.0);
        const double vram_mib = static_cast<double>(s.vram_free) / (1024.0 * 1024.0);
        char mem1[36];
        std::snprintf(mem1, sizeof(mem1), "LIN FREE: %5.1fM", lin_mib);
        draw_text(170, 49, mem1, 1, (lin_mib >= 12.0) ? c_green : c_amber);
        char mem2[36];
        if (heap_looks_sane(s.heap_used)) {
            std::snprintf(mem2, sizeof(mem2), "HEAP USE: %5.1fM", heap_mib);
            draw_text(170, 61, mem2, 1, c_white);
        } else {
            draw_text(170, 61, "HEAP USE: CORRUPT", 1, c_red);
        }
        char mem3[36];
        std::snprintf(mem3, sizeof(mem3), "VRAM FRE: %5.1fM", vram_mib);
        draw_text(170, 73, mem3, 1, c_cyan);

        // Card 3: Texture LRU + Audio.
        draw_box(6, 92, 308, 44, c_card, c_border);
        char tex_line[64];
        std::snprintf(tex_line, sizeof(tex_line), "TEX %u  %.1f/%.1fM  EV:%llu  OV:%llu",
                      static_cast<unsigned int>(s.tex_count),
                      static_cast<double>(s.tex_used) / (1024.0 * 1024.0),
                      static_cast<double>(s.tex_budget) / (1024.0 * 1024.0),
                      static_cast<unsigned long long>(s.tex_evictions),
                      static_cast<unsigned long long>(s.vbo_overflows));
        draw_text(12, 100, tex_line, 1, c_white);

        char aud_line[64];
        if (s.audio_ready) {
            std::snprintf(aud_line, sizeof(aud_line), "AUD OK C%d  SE:%uK(%u)  STR:%s",
                          s.audio_core,
                          static_cast<unsigned int>(s.se_cache_used / 1024U),
                          static_cast<unsigned int>(s.se_active),
                          s.stream_playing ? "ON" : "-");
        } else {
            std::snprintf(aud_line, sizeof(aud_line), "AUD OFF (NO DSPFIRM) /3DS/DSPFIRM.CDC");
        }
        draw_text(12, 118, aud_line, 1, s.audio_ready ? c_green : c_amber);

        // Card 4: Mode & shortcuts.
        draw_box(6, 142, 308, 44, c_card, c_border);
        char mode_line[64];
        std::snprintf(mode_line, sizeof(mode_line), "%s | %s | %s | %s | %ux%u",
                      s.stretch_top ? "FULL" : "FIT",
                      s.smooth_scaling ? "SMOOTH" : "SHARP",
                      s.touch_mode == pocketxp::pal::TouchMouseMode::Absolute ? "ABS" : "REL",
                      s.turbo_mode ? "2X" : "1X",
                      static_cast<unsigned int>(s.virtual_w),
                      static_cast<unsigned int>(s.virtual_h));
        draw_text(12, 150, mode_line, 1, s.turbo_mode ? c_amber : c_cyan);
        char frm_line[64];
        std::snprintf(frm_line, sizeof(frm_line), "F:%llu L+R+SEL:SCL L+R+Y:2X L+R+STA:X",
                      static_cast<unsigned long long>(s.frame_index));
        draw_text(12, 168, frm_line, 1, c_dim);

        // Bottom control deck buttons.
        draw_button(layout::kSysBtnScale, s.stretch_top ? "FULL" : "FIT", c_btn_bg, c_btn_border, c_white);
        draw_button(layout::kSysBtnFilter, s.smooth_scaling ? "SMOOTH" : "SHARP", c_btn_bg, c_btn_border, c_white);
        draw_button(layout::kSysBtnTurbo, s.turbo_mode ? "2X" : "1X",
                    s.turbo_mode ? c_amber : c_btn_bg,
                    s.turbo_mode ? c_cyan : c_btn_border,
                    s.turbo_mode ? c_bg : c_white);
        draw_button(layout::kSysBtnTouch,
                    s.touch_mode == pocketxp::pal::TouchMouseMode::Absolute ? "T:ABS" : "T:REL",
                    c_btn_bg, c_btn_border, c_white);
        draw_button(layout::kSysBtnHide, s.custom_bottom_attached ? "APP" : "HIDE",
                    c_btn_bg, c_btn_border, c_cyan);
        draw_button(layout::kSysBtnExit, "EXIT", c_red_bg, c_red, c_white);
    }

private:
    void set_px(int x, int y, std::uint32_t rgba) noexcept {
        if (x < 0 || x >= kW || y < 0 || y >= kH) return;
        const std::size_t off = (static_cast<std::size_t>(y) * kW + x) * 4U;
        pixels_[off + 0] = static_cast<std::uint8_t>((rgba >> 24U) & 0xFFU);
        pixels_[off + 1] = static_cast<std::uint8_t>((rgba >> 16U) & 0xFFU);
        pixels_[off + 2] = static_cast<std::uint8_t>((rgba >> 8U) & 0xFFU);
        pixels_[off + 3] = static_cast<std::uint8_t>(rgba & 0xFFU);
    }

    void fill_rect(int x, int y, int w, int h, std::uint32_t rgba) noexcept {
        const int x0 = std::max(0, x);
        const int y0 = std::max(0, y);
        const int x1 = std::min(kW, x + w);
        const int y1 = std::min(kH, y + h);
        for (int py = y0; py < y1; ++py) {
            for (int px = x0; px < x1; ++px) {
                set_px(px, py, rgba);
            }
        }
    }

    void draw_box(int x, int y, int w, int h, std::uint32_t fill, std::uint32_t border) noexcept {
        fill_rect(x, y, w, h, fill);
        fill_rect(x, y, w, 1, border);
        fill_rect(x, y + h - 1, w, 1, border);
        fill_rect(x, y, 1, h, border);
        fill_rect(x + w - 1, y, 1, h, border);
    }

    void draw_text(int x, int y, const char* text, int scale, std::uint32_t rgba) noexcept {
        if (!text || scale <= 0) return;
        int cx = x;
        for (const char* p = text; *p; ++p) {
            const Glyph5x7 g = lookup_glyph5x7(*p);
            for (int row = 0; row < 7; ++row) {
                const std::uint8_t bits = g.rows[row];
                for (int col = 0; col < 5; ++col) {
                    if ((bits >> (4 - col)) & 1U) {
                        fill_rect(cx + col * scale, y + row * scale, scale, scale, rgba);
                    }
                }
            }
            cx += 6 * scale;
            if (cx >= kW) break;
        }
    }

    void draw_button(const pocketxp::core::HudRect& r,
                     const char* label,
                     std::uint32_t bg,
                     std::uint32_t border,
                     std::uint32_t fg) noexcept {
        draw_box(r.x, r.y, r.w, r.h, bg, border);
        const int text_w = static_cast<int>(std::strlen(label)) * 6 - 1;
        const int tx = r.x + (r.w - text_w) / 2;
        const int ty = r.y + (r.h - 7) / 2;
        draw_text(tx, ty, label, 1, fg);
    }

    std::vector<std::uint8_t> pixels_;
};

struct AptLifecycleContext {
    pocketxp::platform3ds::AudioNdsp* audio = nullptr;
    pocketxp::ruby::EngineRuntime** engine_ptr = nullptr;
    pocketxp::core::FrameTimingSmoother* frame_smoother = nullptr;
    DeviceLogger* logger = nullptr;
    bool* hud_dirty = nullptr;
};

void on_apt_hook(APT_HookType hook, void* param) {
    auto* ctx = static_cast<AptLifecycleContext*>(param);
    if (!ctx) return;
    switch (hook) {
        case APTHOOK_ONSUSPEND:
        case APTHOOK_ONSLEEP:
            if (ctx->logger) {
                ctx->logger->logf("[apt] %s -> pausing audio",
                                  hook == APTHOOK_ONSLEEP ? "ONSLEEP" : "ONSUSPEND");
            }
            if (ctx->audio) {
                ctx->audio->pause_all();
            }
            break;
        case APTHOOK_ONRESTORE:
        case APTHOOK_ONWAKEUP:
            if (ctx->logger) {
                ctx->logger->logf("[apt] %s -> resuming audio & resetting frame clock",
                                  hook == APTHOOK_ONWAKEUP ? "ONWAKEUP" : "ONRESTORE");
            }
            if (ctx->audio) {
                ctx->audio->resume_all();
            }
            if (ctx->engine_ptr && *ctx->engine_ptr && (*ctx->engine_ptr)->is_initialized()) {
                (*ctx->engine_ptr)->graphics_context().frame_reset();
            }
            if (ctx->frame_smoother) {
                ctx->frame_smoother->reset_clock(osGetTime());
            }
            if (ctx->hud_dirty) {
                *ctx->hud_dirty = true;
            }
            break;
        default:
            break;
    }
}

class AptHookGuard {
public:
    explicit AptHookGuard(AptLifecycleContext& ctx) : active_(true) {
        aptHook(&cookie_, &on_apt_hook, &ctx);
    }
    ~AptHookGuard() { unhook(); }

    AptHookGuard(const AptHookGuard&) = delete;
    AptHookGuard& operator=(const AptHookGuard&) = delete;

    void unhook() noexcept {
        if (active_) {
            aptUnhook(&cookie_);
            active_ = false;
        }
    }

private:
    aptHookCookie cookie_{};
    bool active_ = false;
};

#endif  // POCKETXP_HAS_RUBY

}  // namespace

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    osSetSpeedupEnable(true);
    gfxInitDefault();

    DeviceLogger logger;
    logger.open(kLogPath);
    // Restore the previous handler before the stack-owned logger goes away.
    static DeviceLogger* s_term_logger = nullptr;
    s_term_logger = &logger;
    struct RestoreTerminate {
        std::terminate_handler old_handler;
        ~RestoreTerminate() {
            std::set_terminate(old_handler);
            s_term_logger = nullptr;
        }
    };
    const RestoreTerminate restore_terminate{std::set_terminate([]() {
        if (s_term_logger) {
            try {
                const auto eptr = std::current_exception();
                if (eptr) {
                    try {
                        std::rethrow_exception(eptr);
                    } catch (const std::exception& ex) {
                        s_term_logger->logf("FATAL: std::terminate exception=%s", ex.what());
                    } catch (...) {
                        s_term_logger->logf("FATAL: std::terminate unknown exception");
                    }
                } else {
                    s_term_logger->logf("FATAL: std::terminate called without active exception");
                }
#if defined(POCKETXP_HAS_RUBY) && POCKETXP_HAS_RUBY
                const struct mallinfo mi = ::mallinfo();
                std::size_t max_blk = 0;
                for (std::size_t sz = 24u * 1024u * 1024u; sz >= 4096u; sz /= 2u) {
                    void* volatile p = std::malloc(sz);
                    if (p != nullptr) {
                        max_blk = sz;
                        std::free(const_cast<void*>(p));
                        break;
                    }
                }
                s_term_logger->logf("FATAL_MEM arena=%lu used=%lu free=%lu max_contig~=%lu lin_free=%llu",
                                    static_cast<unsigned long>(static_cast<unsigned int>(mi.arena)),
                                    static_cast<unsigned long>(static_cast<unsigned int>(mi.uordblks)),
                                    static_cast<unsigned long>(static_cast<unsigned int>(mi.fordblks)),
                                    static_cast<unsigned long>(max_blk),
                                    static_cast<unsigned long long>(linearSpaceFree()));
                const char* sf = rb_sourcefile();
                s_term_logger->logf("FATAL_RUBY loc=%s:%d", sf ? sf : "(null)", rb_sourceline());
                _Unwind_Backtrace(trace_unwind_cb, s_term_logger);
#endif
            } catch (...) {
            }
        }
        std::abort();
    })};

    bool is_new_3ds = false;
    const Result model_res = APT_CheckNew3DS(&is_new_3ds);
    const char* model_name = R_SUCCEEDED(model_res)
                                 ? (is_new_3ds ? "New 3DS" : "Old 3DS")
                                 : "Unknown";
    const char* model_short = R_SUCCEEDED(model_res)
                                  ? (is_new_3ds ? "N3DS" : "O3DS")
                                  : "3DS";
    (void)model_short;

    const unsigned long long boot_lin_free =
        static_cast<unsigned long long>(linearSpaceFree());
    const unsigned long long boot_vram_free =
        static_cast<unsigned long long>(vramSpaceFree());

    logger.logf("=== PocketXP %s (%s) target=%s build=%s ===",
                pocketxp::kVersionString,
                pocketxp::kMilestone,
                pocketxp::kBuildTarget,
                pocketxp::kBuildType);
    logger.logf("model=%s linear_free=%llu (%.2f MiB) vram_free=%llu (%.2f MiB)",
                model_name,
                boot_lin_free,
                static_cast<double>(boot_lin_free) / (1024.0 * 1024.0),
                boot_vram_free,
                static_cast<double>(boot_vram_free) / (1024.0 * 1024.0));

#if defined(POCKETXP_HAS_RUBY) && POCKETXP_HAS_RUBY
    const std::size_t boot_heap_used = query_heap_used_bytes();
    const struct mallinfo boot_mi = ::mallinfo();
    logger.logf("ruby_vm=enabled stack_bytes=%u app_mem=%lu heap_cfg=%lu lin_cfg=%lu "
                "arena=%lu fordblks=%lu heap_used=%lu (0x%lx)",
                static_cast<unsigned int>(__stacksize__),
                static_cast<unsigned long>(osGetMemRegionSize(MEMREGION_APPLICATION)),
                static_cast<unsigned long>(envGetHeapSize()),
                static_cast<unsigned long>(envGetLinearHeapSize()),
                static_cast<unsigned long>(static_cast<unsigned int>(boot_mi.arena)),
                static_cast<unsigned long>(static_cast<unsigned int>(boot_mi.fordblks)),
                static_cast<unsigned long>(boot_heap_used),
                static_cast<unsigned long>(boot_heap_used));

    ensure_dir(kBaseDir);
    ensure_dir(kGamesDir);
    ensure_dir(kSavesDir);
    ensure_dir(kCoversDir);
    ensure_dir(kCacheDir);
    ensure_dir(kThumbCacheDir);
    ensure_dir(kPluginsDir);

    pocketxp::input::ControlProfile global_controls =
        pocketxp::input::load_effective_control_profile(kControlsIniPath);

    const AutorunConfig autorun = load_autorun_config();
    std::string chosen_game;
    if (autorun.enabled) {
        logger.logf("autorun=1 max_frames=%llu game=%s screenshot=%s hud=%d stretch=%d smooth=%d turbo=%d",
                    static_cast<unsigned long long>(autorun.max_frames),
                    autorun.game_path.c_str(),
                    autorun.screenshot_path.c_str(),
                    autorun.hud_expanded ? 1 : 0,
                    autorun.stretch_top_screen ? 1 : 0,
                    autorun.smooth_scaling ? 1 : 0,
                    autorun.turbo_mode ? 1 : 0);
        if (file_exists(autorun.game_path.c_str())) {
            chosen_game = autorun.game_path;
        } else if (file_exists(kBootPxpPath)) {
            chosen_game = kBootPxpPath;
        } else {
            const auto games = scan_games_dir(kGamesDir);
            if (!games.empty()) {
                chosen_game = games.front().path;
            }
        }
        if (chosen_game.empty()) {
            logger.logf("ERROR: autorun could not locate any game archive");
            logger.logf("=== POCKETXP_3DS_LIVE_DONE ok=0 frames=0 fps=0.0 linear_free=%llu heap_used=%lu vram_free=%llu tex_count=0 tex_used=0 ===",
                        static_cast<unsigned long long>(linearSpaceFree()),
                        static_cast<unsigned long>(query_heap_used_bytes()),
                        static_cast<unsigned long long>(vramSpaceFree()));
            gfxExit();
            return 1;
        }
    } else {
        // Check one-shot forwarder handoff (APT deliver-arg or next_boot.txt) first.
        chosen_game = try_read_direct_boot_handoff(logger);
        if (chosen_game.empty() && file_exists(kBootPxpPath)) {
            chosen_game = kBootPxpPath;
        }
        if (chosen_game.empty()) {
            const bool has_dspfirm = file_exists(kDspFirmPath);
            logger.logf("dspfirm=%d path=%s", has_dspfirm ? 1 : 0, kDspFirmPath);
            std::string target_3dsx_path = kDefault3dsxPath;
            if (argc > 0 && argv && argv[0] && lower_ext(argv[0]) == ".3dsx") {
                target_3dsx_path = argv[0];
            }
            chosen_game = run_graphical_launcher(model_name, model_short, boot_lin_free,
                                                 has_dspfirm, global_controls,
                                                 target_3dsx_path, logger);
            if (chosen_game.empty()) {
                logger.logf("launcher cancelled by user");
                gfxExit();
                return 0;
            }
        }
    }

    const std::string game_slug = sanitize_game_slug(chosen_game);
    const std::string game_save_dir = std::string(kSavesDir) + "/" + game_slug;
    const std::string game_controls_ini_path = game_save_dir + "/controls.ini";
    ensure_dir(game_save_dir.c_str());
    logger.logf("selected_game=%s slug=%s save_dir=%s",
                chosen_game.c_str(), game_slug.c_str(), game_save_dir.c_str());

    // Tear down console framebuffer cleanly before citro3d takes over display outputs.
    gfxExit();
    gfxInitDefault();

    pocketxp::platform::n3ds::GraphicsCitro3DBackend gfx(kSprite2dShbin_data, kSprite2dShbin_size);
    pocketxp::platform3ds::AudioNdsp audio;
    pocketxp::platform3ds::Input3ds input;

    pocketxp::input::ControlProfile active_controls =
        pocketxp::input::load_effective_control_profile(kControlsIniPath, game_controls_ini_path);
    input.set_control_profile(active_controls);
    std::string ctrl_status_msg;
    logger.logf("controls_ini preset=%s global=%s game_override=%d",
                pocketxp::input::control_preset_id(active_controls.preset),
                kControlsIniPath,
                file_exists(game_controls_ini_path.c_str()) ? 1 : 0);

    pocketxp::config::UserConfig user_cfg;
    const bool cfg_loaded = pocketxp::config::load_user_config_file(kConfigIniPath, user_cfg);
    logger.logf("config_ini loaded=%d path=%s stretch=%d smooth=%d turbo=%d touch=%s hud=%d autosave=%u plugins=%d",
                cfg_loaded ? 1 : 0, kConfigIniPath,
                user_cfg.stretch ? 1 : 0, user_cfg.smooth ? 1 : 0,
                user_cfg.turbo ? 1 : 0, user_cfg.touch_relative ? "rel" : "abs",
                user_cfg.hud_expanded ? 1 : 0,
                static_cast<unsigned int>(user_cfg.autosave_minutes),
                user_cfg.plugins_enabled ? 1 : 0);

    bool hud_expanded = (autorun.enabled && autorun.has_hud_expanded)
                            ? autorun.hud_expanded
                            : user_cfg.hud_expanded;
    pocketxp::core::HudTab hud_tab = pocketxp::core::HudTab::System;
    bool hud_dirty = true;
    bool user_exit_requested = false;
    u32 prev_held = 0;
    const u64 session_start_ms = osGetTime();
    PtmuGuard ptmu_guard;
    pocketxp::core::BatteryStatus cached_battery = ptmu_guard.poll();
    pocketxp::core::FrameTimingSmoother frame_smoother;
    frame_smoother.reset_clock(session_start_ms);
    BottomHudRenderer hud_renderer;

    gfx.set_stretch_top_screen((autorun.enabled && autorun.has_stretch)
                                   ? autorun.stretch_top_screen
                                   : user_cfg.stretch);
    gfx.set_smooth_scaling((autorun.enabled && autorun.has_smooth)
                               ? autorun.smooth_scaling
                               : user_cfg.smooth);
    const bool init_touch_rel = (autorun.enabled && autorun.has_touch_relative)
                                    ? autorun.touch_relative
                                    : user_cfg.touch_relative;
    input.set_touch_mouse_mode(init_touch_rel ? pocketxp::pal::TouchMouseMode::Relative
                                              : pocketxp::pal::TouchMouseMode::Absolute);

    pocketxp::ruby::EngineRuntime* engine_ptr = nullptr;
    AptLifecycleContext apt_ctx{};
    apt_ctx.audio = &audio;
    apt_ctx.engine_ptr = &engine_ptr;
    apt_ctx.frame_smoother = &frame_smoother;
    apt_ctx.logger = &logger;
    apt_ctx.hud_dirty = &hud_dirty;
    AptHookGuard apt_guard(apt_ctx);

    bool turbo_mode = (autorun.enabled && autorun.has_turbo)
                          ? autorun.turbo_mode
                          : user_cfg.turbo;
    std::uint32_t autosave_minutes = (autorun.enabled && autorun.has_autosave_minutes)
                                         ? autorun.autosave_minutes
                                         : user_cfg.autosave_minutes;
    bool prev_autosave_badge = false;
    bool prev_bottom_active = false;

    auto update_touch_block = [&]() {
        namespace layout = pocketxp::core::hud_layout;
        if (engine_ptr && engine_ptr->bottom_screen_active()) {
            // Custom BottomScreen canvas owns all 320x240 touches via raw_touch().
            input.set_touch_blocked_rect(true, 0, 0, layout::kScreenW, layout::kScreenH);
            return;
        }
        if (!hud_expanded) {
            input.set_touch_blocked_rect(false, 0, 0, 0, 0);
            return;
        }
        if (hud_tab == pocketxp::core::HudTab::Watch ||
            hud_tab == pocketxp::core::HudTab::Controls) {
            input.set_touch_blocked_rect(true, 0, 0, layout::kScreenW, layout::kScreenH);
        } else {
            input.set_touch_blocked_rect(true, 0, layout::kSysDeckMinY,
                                         layout::kScreenW,
                                         layout::kScreenH - layout::kSysDeckMinY);
        }
    };

    auto persist_user_config = [&]() {
        if (autorun.enabled) {
            return;
        }
        user_cfg.stretch = gfx.stretch_top_screen();
        user_cfg.smooth = gfx.smooth_scaling();
        user_cfg.turbo = turbo_mode;
        user_cfg.touch_relative =
            (input.touch_mouse_mode() == pocketxp::pal::TouchMouseMode::Relative);
        user_cfg.hud_expanded = hud_expanded;
        user_cfg.autosave_minutes = autosave_minutes;
        if (!pocketxp::config::save_user_config_file(kConfigIniPath, user_cfg)) {
            logger.logf("[config] failed to save %s", kConfigIniPath);
        }
    };

    auto apply_turbo_mode = [&](bool enabled) {
        turbo_mode = enabled;
        if (engine_ptr && engine_ptr->is_initialized()) {
            engine_ptr->graphics_context().set_turbo_mode(turbo_mode);
        }
        logger.logf("[hud] turbo=%d", turbo_mode ? 1 : 0);
        persist_user_config();
        hud_dirty = true;
    };
    auto push_hud = [&](std::uint64_t frame_idx) {
        const auto m = gfx.metrics();
        HudSnapshot snap;
        snap.model_short = model_short;
        snap.game_slug = game_slug;
        snap.frame_index = frame_idx;
        snap.fps = frame_smoother.fps();
        snap.frame_ms = frame_smoother.smoothed_frame_ms();
        snap.draw_calls = m.draw_calls;
        if (engine_ptr && engine_ptr->is_initialized()) {
            snap.virtual_w = engine_ptr->graphics_context().width();
            snap.virtual_h = engine_ptr->graphics_context().height();
            snap.autosave_badge = engine_ptr->autosave_badge_active();
            snap.autosave_minutes = engine_ptr->autosave_interval_minutes();
            snap.custom_bottom_attached = engine_ptr->has_custom_bottom_screen();
        } else {
            snap.autosave_minutes = autosave_minutes;
        }
        snap.linear_free = static_cast<std::size_t>(linearSpaceFree());
        snap.heap_used = query_heap_used_bytes();
        snap.vram_free = static_cast<std::size_t>(vramSpaceFree());
        snap.tex_count = m.texture_count;
        snap.tex_used = m.texture_bytes_used;
        snap.tex_budget = m.texture_bytes_budget;
        snap.tex_evictions = m.texture_evictions;
        snap.vbo_overflows = gfx.vbo_overflow_count();
        snap.audio_ready = audio.is_hardware_ready();
        snap.audio_core = audio.worker_core_id();
        snap.se_cache_used = audio.se_cache_bytes_used();
        snap.se_active = audio.active_se_voices();
        snap.stream_playing = audio.any_stream_playing();
        snap.stretch_top = gfx.stretch_top_screen();
        snap.smooth_scaling = gfx.smooth_scaling();
        snap.turbo_mode = turbo_mode;
        snap.touch_mode = input.touch_mouse_mode();
        snap.expanded = hud_expanded;
        snap.active_tab = hud_tab;
        snap.battery = cached_battery;
        snap.controls = active_controls;
        snap.ctrl_status = ctrl_status_msg;

        const u64 elapsed_ms = osGetTime() >= session_start_ms
                                   ? (osGetTime() - session_start_ms)
                                   : 0ULL;
        snap.session_time = pocketxp::core::format_session_duration(elapsed_ms);
        const std::time_t now_t = std::time(nullptr);
        if (const std::tm* lt = std::localtime(&now_t)) {
            snap.clock_time = pocketxp::core::format_clock_time(
                lt->tm_hour, lt->tm_min, lt->tm_sec);
            snap.clock_date = pocketxp::core::format_clock_date(
                lt->tm_year + 1900, lt->tm_mon + 1, lt->tm_mday);
        }

        hud_renderer.render(snap);
        gfx.set_bottom_hud_rgba(hud_renderer.data(),
                                BottomHudRenderer::kW,
                                BottomHudRenderer::kH);
        hud_dirty = false;
    };

    auto log_telemetry = [&](const char* tag, std::uint64_t frame_idx) {
        const auto m = gfx.metrics();
        const unsigned long long lin_free = static_cast<unsigned long long>(linearSpaceFree());
        const unsigned long long vram_free = static_cast<unsigned long long>(vramSpaceFree());
        const struct mallinfo cur_mi = ::mallinfo();
        const std::size_t heap_used = static_cast<std::size_t>(static_cast<unsigned int>(cur_mi.uordblks));
        const std::size_t heap_arena = static_cast<std::size_t>(static_cast<unsigned int>(cur_mi.arena));
        const std::size_t heap_free = static_cast<std::size_t>(static_cast<unsigned int>(cur_mi.fordblks));
        logger.logf("%s f=%llu fps=%.2f ms=%.2f draws=%u lin_free=%llu (%.2fM) "
                    "heap=%lu/%lu free=%lu (0x%lx%s) vram_free=%llu (%.2fM) "
                    "tex=%u %.2f/%.2fM ev=%llu vbo_ovf=%llu "
                    "aud=%d c=%d se=%luK(%u) str=%d",
                    tag,
                    static_cast<unsigned long long>(frame_idx),
                    frame_smoother.fps(),
                    frame_smoother.smoothed_frame_ms(),
                    static_cast<unsigned int>(m.draw_calls),
                    lin_free,
                    static_cast<double>(lin_free) / (1024.0 * 1024.0),
                    static_cast<unsigned long>(heap_used),
                    static_cast<unsigned long>(heap_arena),
                    static_cast<unsigned long>(heap_free),
                    static_cast<unsigned long>(heap_used),
                    heap_looks_sane(heap_used) ? "" : " CORRUPT!",
                    vram_free,
                    static_cast<double>(vram_free) / (1024.0 * 1024.0),
                    static_cast<unsigned int>(m.texture_count),
                    static_cast<double>(m.texture_bytes_used) / (1024.0 * 1024.0),
                    static_cast<double>(m.texture_bytes_budget) / (1024.0 * 1024.0),
                    static_cast<unsigned long long>(m.texture_evictions),
                    static_cast<unsigned long long>(gfx.vbo_overflow_count()),
                    audio.is_hardware_ready() ? 1 : 0,
                    audio.worker_core_id(),
                    static_cast<unsigned long>(audio.se_cache_bytes_used() / 1024U),
                    static_cast<unsigned int>(audio.active_se_voices()),
                    audio.any_stream_playing() ? 1 : 0);
    };

    pocketxp::ruby::EngineOptions opts;
    opts.game_path = chosen_game;
    opts.save_dir = game_save_dir;
    opts.argv0 = "pocketxp";
    opts.autosave_interval_minutes = autosave_minutes;
    opts.enable_plugins = user_cfg.plugins_enabled;
    opts.plugins_dir = kPluginsDir;
    opts.game_slug = game_slug;
    if (autorun.enabled) {
        opts.max_frames = autorun.max_frames;
    }
    bool boot_loading_active = true;
    u64 last_boot_paint_ms = 0;
    std::string last_boot_stage;
    opts.on_boot_progress = [&](std::string_view stage, std::size_t current, std::size_t total) {
        if (!boot_loading_active || !gfx.is_initialized()) {
            return;
        }
        const u64 now_ms = osGetTime();
        const bool stage_changed = (last_boot_stage != stage);
        const bool boundary = (current == 0 || (total > 0 && current >= total));
        if (!stage_changed && !boundary && (now_ms - last_boot_paint_ms) < 60ULL) {
            return;
        }
        last_boot_stage.assign(stage.data(), stage.size());
        last_boot_paint_ms = now_ms;
        hud_renderer.render_loading(model_short, game_slug, stage, current, total);
        gfx.set_bottom_hud_rgba(hud_renderer.data(),
                                BottomHudRenderer::kW,
                                BottomHudRenderer::kH);
        gfx.begin_frame();
        gfx.end_frame();
    };
    opts.on_log = [&logger](const std::string& msg) {
        logger.log_line(msg);
    };
    opts.on_frame = [&](std::uint64_t frame_idx) {
        boot_loading_active = false;
        namespace layout = pocketxp::core::hud_layout;
        const u64 now_ms = osGetTime();
        if (frame_idx > 0) {
            frame_smoother.record_tick_ms(now_ms);
        } else {
            frame_smoother.reset_clock(now_ms);
        }

        if (!aptMainLoop()) {
            user_exit_requested = true;
            if (engine_ptr) {
                engine_ptr->options().max_frames = std::max<std::uint64_t>(1, frame_idx);
            }
            return;
        }

        if ((frame_idx % 60ULL) == 0ULL) {
            cached_battery = ptmu_guard.poll();
        }

        hidScanInput();
        const u32 held = hidKeysHeld();
        const u32 down = held & ~prev_held;
        prev_held = held;

        // Hardware shortcut combos.
        if ((held & KEY_L) && (held & KEY_R) && (down & KEY_START)) {
            logger.logf("hotkey L+R+START -> clean exit requested at frame %llu",
                        static_cast<unsigned long long>(frame_idx));
            user_exit_requested = true;
            if (engine_ptr) {
                engine_ptr->options().max_frames = std::max<std::uint64_t>(1, frame_idx);
            }
            return;
        }
        if ((held & KEY_L) && (held & KEY_R) && (down & KEY_SELECT)) {
            gfx.set_stretch_top_screen(!gfx.stretch_top_screen());
            logger.logf("hotkey L+R+SELECT -> scaling=%s",
                        gfx.stretch_top_screen() ? "Full" : "Aspect-Fit");
            persist_user_config();
            hud_dirty = true;
        } else if (!(held & (KEY_L | KEY_R)) && (down & KEY_SELECT)) {
            // SELECT ALWAYS grants access to PocketXP's built-in system HUD even
            // when a game/plugin has attached a custom PocketXP::BottomScreen canvas.
            if (engine_ptr && engine_ptr->has_custom_bottom_screen()) {
                const bool show_sys_hud = !engine_ptr->bottom_screen_system_hud_override();
                engine_ptr->set_bottom_screen_system_hud_override(show_sys_hud);
                if (show_sys_hud) {
                    hud_expanded = true;
                    hud_dirty = true;
                }
                update_touch_block();
                logger.logf("hotkey SELECT -> bottom_screen=%s",
                            show_sys_hud ? "system_hud" : "custom_app");
            } else {
                hud_expanded = !hud_expanded;
                update_touch_block();
                logger.logf("hotkey SELECT -> hud=%s", hud_expanded ? "expanded" : "collapsed");
                persist_user_config();
                hud_dirty = true;
            }
        }
        if ((held & KEY_L) && (held & KEY_R) && (down & KEY_Y)) {
            apply_turbo_mode(!turbo_mode);
        }

        // Apply edge-triggered ControlProfile system actions (e.g. New 3DS ZL -> 2X Turbo).
        const auto sys_act = input.consume_pending_system_actions();
        if (sys_act.toggle_turbo) {
            apply_turbo_mode(!turbo_mode);
        }
        if (sys_act.toggle_stretch) {
            gfx.set_stretch_top_screen(!gfx.stretch_top_screen());
            persist_user_config();
            hud_dirty = true;
        }
        if (sys_act.quick_save && engine_ptr && engine_ptr->is_initialized()) {
            const bool saved = engine_ptr->trigger_autosave_now(false);
            logger.logf("[ctrl] sys_quicksave ok=%d", saved ? 1 : 0);
            hud_dirty = true;
        }

        const bool cur_bottom_active =
            (engine_ptr && engine_ptr->is_initialized() && engine_ptr->bottom_screen_active());
        if (cur_bottom_active != prev_bottom_active) {
            prev_bottom_active = cur_bottom_active;
            update_touch_block();
            if (!cur_bottom_active) {
                hud_dirty = true;
            }
        }

        // System / Watch / Controls HUD touch hit-testing (skipped while custom BottomScreen owns bottom LCD).
        if (!cur_bottom_active && hud_expanded && (down & KEY_TOUCH)) {
            touchPosition tp{};
            hidTouchRead(&tp);
            const int tx = static_cast<int>(tp.px);
            const int ty = static_cast<int>(tp.py);

            // Header tab switches work from any tab.
            if (layout::kTabSys.contains(tx, ty)) {
                if (hud_tab != pocketxp::core::HudTab::System) {
                    hud_tab = pocketxp::core::HudTab::System;
                    update_touch_block();
                    hud_dirty = true;
                }
            } else if (layout::kTabWatch.contains(tx, ty)) {
                if (hud_tab != pocketxp::core::HudTab::Watch) {
                    hud_tab = pocketxp::core::HudTab::Watch;
                    cached_battery = ptmu_guard.poll();
                    update_touch_block();
                    hud_dirty = true;
                }
            } else if (layout::kTabCtrl.contains(tx, ty)) {
                if (hud_tab != pocketxp::core::HudTab::Controls) {
                    hud_tab = pocketxp::core::HudTab::Controls;
                    ctrl_status_msg.clear();
                    update_touch_block();
                    hud_dirty = true;
                }
            } else if (hud_tab == pocketxp::core::HudTab::Controls) {
                using pocketxp::input::PhysicalInput;
                auto cycle_phys = [&](PhysicalInput phys) {
                    const auto next_act =
                        pocketxp::input::next_remappable_action(active_controls.binding(phys));
                    active_controls.set_binding(phys, next_act);
                    active_controls.preset = pocketxp::input::ControlPreset::Custom;
                    input.set_control_profile(active_controls);
                    ctrl_status_msg = std::string(pocketxp::input::physical_input_name(phys)) +
                                      " -> " + pocketxp::input::control_action_name(next_act);
                    hud_dirty = true;
                };
                if (layout::kCtrlBtnPreset.contains(tx, ty)) {
                    const auto next_p =
                        pocketxp::input::next_control_preset(active_controls.preset);
                    active_controls = pocketxp::input::ControlProfile::from_preset(next_p);
                    input.set_control_profile(active_controls);
                    ctrl_status_msg = std::string("PRESET: ") +
                                      pocketxp::input::control_preset_label(active_controls.preset);
                    hud_dirty = true;
                } else if (layout::kCtrlBtnReset.contains(tx, ty)) {
                    active_controls = pocketxp::input::ControlProfile::from_preset(
                        pocketxp::input::ControlPreset::Standard);
                    input.set_control_profile(active_controls);
                    ctrl_status_msg = "RESET TO STANDARD";
                    hud_dirty = true;
                } else if (layout::kCtrlBtnMapA.contains(tx, ty)) {
                    cycle_phys(PhysicalInput::A);
                } else if (layout::kCtrlBtnMapB.contains(tx, ty)) {
                    cycle_phys(PhysicalInput::B);
                } else if (layout::kCtrlBtnMapX.contains(tx, ty)) {
                    cycle_phys(PhysicalInput::X);
                } else if (layout::kCtrlBtnMapY.contains(tx, ty)) {
                    cycle_phys(PhysicalInput::Y);
                } else if (layout::kCtrlBtnMapL.contains(tx, ty)) {
                    cycle_phys(PhysicalInput::L);
                } else if (layout::kCtrlBtnMapR.contains(tx, ty)) {
                    cycle_phys(PhysicalInput::R);
                } else if (layout::kCtrlBtnMapZL.contains(tx, ty)) {
                    cycle_phys(PhysicalInput::ZL);
                } else if (layout::kCtrlBtnMapZR.contains(tx, ty)) {
                    cycle_phys(PhysicalInput::ZR);
                } else if (layout::kCtrlBtnSaveGame.contains(tx, ty)) {
                    const bool ok = pocketxp::input::save_control_profile_file(
                        game_controls_ini_path, active_controls);
                    ctrl_status_msg = ok ? "SAVED GAME CONTROLS.INI" : "SAVE GAME FAILED";
                    logger.logf("[ctrl] save_game ok=%d path=%s", ok ? 1 : 0, game_controls_ini_path.c_str());
                    hud_dirty = true;
                } else if (layout::kCtrlBtnSaveGlobal.contains(tx, ty)) {
                    const bool ok = pocketxp::input::save_control_profile_file(
                        kControlsIniPath, active_controls);
                    ctrl_status_msg = ok ? "SAVED GLOBAL CONTROLS.INI" : "SAVE GLOBAL FAILED";
                    logger.logf("[ctrl] save_global ok=%d path=%s", ok ? 1 : 0, kControlsIniPath);
                    hud_dirty = true;
                } else if (layout::kCtrlBtnSys.contains(tx, ty)) {
                    hud_tab = pocketxp::core::HudTab::System;
                    update_touch_block();
                    hud_dirty = true;
                } else if (layout::kCtrlBtnExit.contains(tx, ty)) {
                    logger.logf("ctrl_btn -> EXIT requested at frame %llu",
                                static_cast<unsigned long long>(frame_idx));
                    user_exit_requested = true;
                    if (engine_ptr) {
                        engine_ptr->options().max_frames = std::max<std::uint64_t>(1, frame_idx);
                    }
                    return;
                }
            } else if (hud_tab == pocketxp::core::HudTab::Watch) {
                if (layout::kWatchBtnAutosave.contains(tx, ty)) {
                    autosave_minutes = pocketxp::config::next_autosave_minutes(autosave_minutes);
                    if (engine_ptr && engine_ptr->is_initialized()) {
                        engine_ptr->set_autosave_interval_minutes(autosave_minutes);
                    }
                    logger.logf("watch_btn -> autosave=%um",
                                static_cast<unsigned int>(autosave_minutes));
                    persist_user_config();
                    hud_dirty = true;
                } else if (layout::kWatchBtnSaveNow.contains(tx, ty)) {
                    const bool saved = (engine_ptr && engine_ptr->is_initialized())
                                           ? engine_ptr->trigger_autosave_now(false)
                                           : false;
                    logger.logf("watch_btn -> save_now ok=%d", saved ? 1 : 0);
                    hud_dirty = true;
                } else if (layout::kWatchBtnMenuX.contains(tx, ty)) {
                    input.inject_button_pulse(pocketxp::pal::Button::X);
                    logger.logf("watch_btn -> pulse Menu(X)");
                } else if (layout::kWatchBtnQuickF5.contains(tx, ty)) {
                    input.inject_button_pulse(pocketxp::pal::Button::F5);
                    logger.logf("watch_btn -> pulse Quick(F5)");
                } else if (layout::kWatchBtnScale.contains(tx, ty)) {
                    gfx.set_stretch_top_screen(!gfx.stretch_top_screen());
                    persist_user_config();
                    hud_dirty = true;
                } else if (layout::kWatchBtnTurbo.contains(tx, ty)) {
                    apply_turbo_mode(!turbo_mode);
                } else if (layout::kWatchBtnFilter.contains(tx, ty)) {
                    gfx.set_smooth_scaling(!gfx.smooth_scaling());
                    persist_user_config();
                    hud_dirty = true;
                } else if (layout::kWatchBtnSys.contains(tx, ty)) {
                    hud_tab = pocketxp::core::HudTab::System;
                    update_touch_block();
                    hud_dirty = true;
                } else if (layout::kWatchBtnHide.contains(tx, ty)) {
                    if (engine_ptr && engine_ptr->has_custom_bottom_screen()) {
                        engine_ptr->set_bottom_screen_system_hud_override(false);
                        prev_bottom_active = engine_ptr->bottom_screen_active();
                    } else {
                        hud_expanded = false;
                        persist_user_config();
                        hud_dirty = true;
                    }
                    update_touch_block();
                } else if (layout::kWatchBtnExit.contains(tx, ty)) {
                    logger.logf("watch_btn -> EXIT requested at frame %llu",
                                static_cast<unsigned long long>(frame_idx));
                    user_exit_requested = true;
                    if (engine_ptr) {
                        engine_ptr->options().max_frames = std::max<std::uint64_t>(1, frame_idx);
                    }
                    return;
                }
            } else {
                // System tab bottom 6-button deck.
                if (layout::kSysBtnScale.contains(tx, ty)) {
                    gfx.set_stretch_top_screen(!gfx.stretch_top_screen());
                    logger.logf("hud_btn -> scaling=%s", gfx.stretch_top_screen() ? "Full" : "Aspect-Fit");
                    persist_user_config();
                    hud_dirty = true;
                } else if (layout::kSysBtnFilter.contains(tx, ty)) {
                    gfx.set_smooth_scaling(!gfx.smooth_scaling());
                    logger.logf("hud_btn -> filter=%s", gfx.smooth_scaling() ? "Smooth" : "Sharp");
                    persist_user_config();
                    hud_dirty = true;
                } else if (layout::kSysBtnTurbo.contains(tx, ty)) {
                    apply_turbo_mode(!turbo_mode);
                } else if (layout::kSysBtnTouch.contains(tx, ty)) {
                    const auto next_mode =
                        (input.touch_mouse_mode() == pocketxp::pal::TouchMouseMode::Absolute)
                            ? pocketxp::pal::TouchMouseMode::Relative
                            : pocketxp::pal::TouchMouseMode::Absolute;
                    input.set_touch_mouse_mode(next_mode);
                    logger.logf("hud_btn -> touch=%s",
                                next_mode == pocketxp::pal::TouchMouseMode::Absolute ? "Absolute" : "Relative");
                    persist_user_config();
                    hud_dirty = true;
                } else if (layout::kSysBtnHide.contains(tx, ty)) {
                    if (engine_ptr && engine_ptr->has_custom_bottom_screen()) {
                        engine_ptr->set_bottom_screen_system_hud_override(false);
                        prev_bottom_active = engine_ptr->bottom_screen_active();
                    } else {
                        hud_expanded = false;
                        persist_user_config();
                        hud_dirty = true;
                    }
                    update_touch_block();
                    logger.logf("hud_btn -> hud=%s", hud_expanded ? "app" : "collapsed");
                } else if (layout::kSysBtnExit.contains(tx, ty)) {
                    logger.logf("hud_btn -> EXIT requested at frame %llu",
                                static_cast<unsigned long long>(frame_idx));
                    user_exit_requested = true;
                    if (engine_ptr) {
                        engine_ptr->options().max_frames = std::max<std::uint64_t>(1, frame_idx);
                    }
                    return;
                }
            }
        }

        const bool cur_autosave_badge =
            (engine_ptr && engine_ptr->is_initialized() && engine_ptr->autosave_badge_active());
        if (cur_autosave_badge != prev_autosave_badge) {
            prev_autosave_badge = cur_autosave_badge;
            hud_dirty = true;
        }

        if (!cur_bottom_active &&
            (hud_dirty || frame_idx == 0 || (frame_idx % 15ULL) == 0ULL)) {
            push_hud(frame_idx);
        }
        if (frame_idx == 1 || frame_idx == 10 || frame_idx == 30 ||
            (frame_idx >= 60 && frame_idx <= 160 && (frame_idx % 10ULL) == 0ULL) ||
            (frame_idx > 0 && (frame_idx % 60ULL) == 0ULL)) {
            log_telemetry("telemetry", frame_idx);
        }
    };

    pocketxp::ruby::CRubyVm vm;
    pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
    engine_ptr = &engine;

    logger.logf("initializing engine (shbin=%u bytes)...", static_cast<unsigned int>(kSprite2dShbin_size));
    std::string err;
    if (!engine.init(vm, &err)) {
        logger.logf("ERROR: EngineRuntime::init failed: %s", err.c_str());
        if (autorun.enabled) {
            logger.logf("=== POCKETXP_3DS_LIVE_DONE ok=0 frames=0 fps=0.0 linear_free=%llu heap_used=%lu vram_free=%llu tex_count=0 tex_used=0 ===",
                        static_cast<unsigned long long>(linearSpaceFree()),
                        static_cast<unsigned long>(query_heap_used_bytes()),
                        static_cast<unsigned long long>(vramSpaceFree()));
            gfxExit();
            return 1;
        }
        gfxExit();
        gfxInitDefault();
        consoleInit(GFX_TOP, nullptr);
        std::printf("PocketXP init failed:\n%s\n\nPress START to exit.\n", err.c_str());
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & KEY_START) break;
            gfxFlushBuffers();
            gfxSwapBuffers();
            gspWaitForVBlank();
        }
        gfxExit();
        return 1;
    }

    update_touch_block();
    if (turbo_mode) {
        engine.graphics_context().set_turbo_mode(true);
        logger.logf("[hud] turbo=1");
    }
    logger.logf("init_ok title='%s' vres=%ux%u tex_budget=%.2fM audio_hw=%d audio_core=%d se_budget=%.2fM",
                engine.window_title().c_str(),
                static_cast<unsigned int>(engine.graphics_context().width()),
                static_cast<unsigned int>(engine.graphics_context().height()),
                static_cast<double>(gfx.texture_budget_bytes()) / (1024.0 * 1024.0),
                audio.is_hardware_ready() ? 1 : 0,
                audio.worker_core_id(),
                static_cast<double>(audio.se_cache_budget_bytes()) / (1024.0 * 1024.0));
    log_telemetry("post_init", 0);
    push_hud(0);

    const auto run = engine.boot_and_run_scripts();
    const std::uint64_t final_frames = engine.frame_index();
    const auto final_m = gfx.metrics();
    const unsigned long long final_lin = static_cast<unsigned long long>(linearSpaceFree());
    const unsigned long long final_vram = static_cast<unsigned long long>(vramSpaceFree());
    const std::size_t final_heap = query_heap_used_bytes();
    log_telemetry("post_run", final_frames);

    if (!run.ok) {
        logger.logf("RUBY_ERROR class=%s message=%s scripts_exec=%lu scripts_rw=%lu",
                    run.error_class.c_str(),
                    run.error_message.c_str(),
                    static_cast<unsigned long>(run.scripts_executed),
                    static_cast<unsigned long>(run.scripts_rewritten));
        for (std::size_t i = 0; i < run.backtrace.size() && i < 32; ++i) {
            logger.logf("  bt[%lu]: %s", static_cast<unsigned long>(i), run.backtrace[i].c_str());
        }
    } else {
        logger.logf("run_ok scripts_exec=%lu scripts_rw=%lu max_frames_reached=%d user_exit=%d",
                    static_cast<unsigned long>(run.scripts_executed),
                    static_cast<unsigned long>(run.scripts_rewritten),
                    run.max_frames_reached ? 1 : 0,
                    user_exit_requested ? 1 : 0);
    }

    if (autorun.enabled && !autorun.screenshot_path.empty()) {
        if (!run.ok && run.error_class == "NoMemoryError") {
            vm.run_gc();
        }
        std::string ss_err;
        bool saved = false;
        try {
            saved = engine.save_screenshot(autorun.screenshot_path, &ss_err);
        } catch (const std::exception& ex) {
            ss_err = ex.what();
        }
        if (saved) {
            logger.logf("screenshot_saved path=%s bytes=%llu",
                        autorun.screenshot_path.c_str(),
                        file_size_bytes(autorun.screenshot_path));
        } else {
            logger.logf("screenshot_failed path=%s err=%s",
                        autorun.screenshot_path.c_str(), ss_err.c_str());
        }
    }

    apt_guard.unhook();
    engine.shutdown();
    engine_ptr = nullptr;

    if (autorun.enabled) {
        logger.logf("=== POCKETXP_3DS_LIVE_DONE ok=%d frames=%llu fps=%.2f linear_free=%llu heap_used=%lu vram_free=%llu tex_count=%u tex_used=%lu ===",
                    run.ok ? 1 : 0,
                    static_cast<unsigned long long>(final_frames),
                    frame_smoother.fps(),
                    final_lin,
                    static_cast<unsigned long>(final_heap),
                    final_vram,
                    static_cast<unsigned int>(final_m.texture_count),
                    static_cast<unsigned long>(final_m.texture_bytes_used));
        gfxExit();
        return run.ok ? 0 : 1;
    }

    if (!run.ok) {
        gfxExit();
        gfxInitDefault();
        consoleInit(GFX_TOP, nullptr);
        std::printf("Ruby Error (%s):\n%s\n\n",
                    run.error_class.c_str(), run.error_message.c_str());
        for (std::size_t i = 0; i < run.backtrace.size() && i < 10; ++i) {
            std::printf("  %s\n", run.backtrace[i].c_str());
        }
        std::printf("\nLog saved to %s\nPress START to exit.\n", kLogPath);
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & KEY_START) break;
            gfxFlushBuffers();
            gfxSwapBuffers();
            gspWaitForVBlank();
        }
    }

    gfxExit();
    return run.ok ? 0 : 1;
#else
    consoleInit(GFX_TOP, nullptr);

    logger.logf("ruby_vm=disabled (POCKETXP_HAS_RUBY=0)");
    const double linear_free_mib =
        static_cast<double>(boot_lin_free) / (1024.0 * 1024.0);

    std::printf("========================================\n");
    std::printf("  %s %s (%s)\n",
                pocketxp::kProjectName,
                pocketxp::kVersionString,
                pocketxp::kMilestone);
    std::printf("  %s\n", pocketxp::kProjectDescription);
    std::printf("========================================\n\n");
    std::printf("Target      : %s\n", pocketxp::kBuildTarget);
    std::printf("Build Type  : %s\n", pocketxp::kBuildType);
    std::printf("Model       : %s\n", model_name);
    std::printf("Ruby VM     : Disabled (POCKETXP_HAS_RUBY=0)\n");
    std::printf("Linear Free : %llu bytes (%.2f MiB)\n",
                boot_lin_free,
                linear_free_mib);
    std::printf("\nPress START to exit.\n");

    while (aptMainLoop()) {
        hidScanInput();
        const u32 k_down = hidKeysDown();
        if ((k_down & KEY_START) != 0) {
            break;
        }

        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }

    gfxExit();
    return 0;
#endif
}
