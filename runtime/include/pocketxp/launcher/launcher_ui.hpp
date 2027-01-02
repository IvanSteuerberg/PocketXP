// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "pocketxp/core/hud_companion.hpp"
#include "pocketxp/input/control_profile.hpp"
#include "pocketxp/launcher/game_library.hpp"
#include "pocketxp/vfs/save_backup_manager.hpp"

namespace pocketxp::launcher {

enum class LauncherAction : std::uint8_t {
    None = 0,
    LaunchSelected = 1,
    OpenBackups = 2,
    CycleControls = 3,
    OpenUpdates = 4,
    Exit = 5,
};

struct LauncherRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    constexpr bool contains(int px, int py) const noexcept {
        return px >= x && py >= y && px < (x + w) && py < (y + h);
    }
};

namespace launcher_layout {

inline constexpr int kTopW = 400;
inline constexpr int kTopH = 240;
inline constexpr int kBotW = 320;
inline constexpr int kBotH = 240;

// Scrollable bottom-screen game list geometry (5 visible rows).
inline constexpr int kListX = 6;
inline constexpr int kListY = 24;
inline constexpr int kListW = 300;
inline constexpr int kRowH = 31;
inline constexpr std::size_t kVisibleRows = 5;

// Bottom touch action bar (5 buttons across 320px).
inline constexpr LauncherRect kBtnLaunch  {6,   204, 72, 32};
inline constexpr LauncherRect kBtnBackups {82,  204, 62, 32};
inline constexpr LauncherRect kBtnControls{148, 204, 54, 32};
inline constexpr LauncherRect kBtnUpdates {206, 204, 60, 32};
inline constexpr LauncherRect kBtnExit    {270, 204, 44, 32};

// Scroll up/down touch arrows beside scrollbar.
inline constexpr LauncherRect kScrollUp  {308, 24,  10, 77};
inline constexpr LauncherRect kScrollDown{308, 102, 10, 77};

}  // namespace launcher_layout

struct LauncherUiState {
    std::size_t selected = 0;
    std::size_t scroll_offset = 0;
    std::string status_banner;
    bool has_dspfirm = true;
    const char* model_short = "N3DS";
    std::string clock_time = "00:00";
    core::BatteryStatus battery{};
    std::uint64_t linear_free_bytes = 0;
    std::uint64_t sd_free_bytes = 0;
    input::ControlPreset control_preset = input::ControlPreset::Standard;

    void clamp_selection(std::size_t entry_count) noexcept;
    bool move_selection(int delta, std::size_t entry_count) noexcept;
};

// Pure hit-testing & navigation helpers (100% unit-testable on host).
LauncherAction handle_launcher_touch(int tx,
                                     int ty,
                                     LauncherUiState& state,
                                     std::size_t entry_count,
                                     bool* selection_changed = nullptr) noexcept;

// Clean-room RGBA8888 dual-screen software renderer for PocketXP's 3DS graphical launcher.
class LauncherRenderer {
public:
    LauncherRenderer();

    const std::uint8_t* top_rgba() const noexcept { return top_pixels_.data(); }
    const std::uint8_t* bottom_rgba() const noexcept { return bot_pixels_.data(); }
    static constexpr std::uint32_t top_width() noexcept { return launcher_layout::kTopW; }
    static constexpr std::uint32_t top_height() noexcept { return launcher_layout::kTopH; }
    static constexpr std::uint32_t bottom_width() noexcept { return launcher_layout::kBotW; }
    static constexpr std::uint32_t bottom_height() noexcept { return launcher_layout::kBotH; }

    // Renders both 400x240 top showcase and 320x240 bottom touch library.
    void render_library(const std::vector<LauncherEntry>& entries,
                        const LauncherUiState& state);

    // Renders the graphical Save Backup Manager overlay on top + bottom screens.
    void render_backups(const LauncherEntry& game,
                        const std::vector<vfs::SaveBackupEntry>& backups,
                        std::size_t selected,
                        bool confirming,
                        const std::string& status_msg,
                        const LauncherUiState& state);

    // Renders the graphical Wi-Fi Release Updater overlay on top + bottom screens.
    void render_updater(const std::string& current_ver,
                        const std::string& latest_ver,
                        const std::string& target_path,
                        const std::vector<std::string>& lines,
                        bool can_install,
                        bool busy,
                        const LauncherUiState& state);

private:
    struct Surface {
        std::uint8_t* rgba = nullptr;
        int w = 0;
        int h = 0;
    };

    static void fill_rect(const Surface& s, int x, int y, int w, int h, std::uint32_t rgba) noexcept;
    static void draw_box(const Surface& s,
                         int x,
                         int y,
                         int w,
                         int h,
                         std::uint32_t bg,
                         std::uint32_t border) noexcept;
    static void draw_text(const Surface& s,
                          int x,
                          int y,
                          const char* text,
                          int scale,
                          std::uint32_t rgba,
                          int max_width = 0) noexcept;
    static void draw_button(const Surface& s,
                            const LauncherRect& r,
                            const char* label,
                            std::uint32_t bg,
                            std::uint32_t border,
                            std::uint32_t fg) noexcept;
    static void blit_thumbnail(const Surface& s,
                               const ThumbnailImage& thumb,
                               int dx,
                               int dy,
                               int dw,
                               int dh) noexcept;
    static void draw_top_header(const Surface& top, const LauncherUiState& state) noexcept;

    std::vector<std::uint8_t> top_pixels_;
    std::vector<std::uint8_t> bot_pixels_;
};

}  // namespace pocketxp::launcher
