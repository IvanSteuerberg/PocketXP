// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

namespace pocketxp::core {

enum class HudTab : std::uint8_t {
    System = 0,
    Watch = 1,
};

struct HudRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    constexpr bool contains(int px, int py) const noexcept {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

struct BatteryStatus {
    bool available = false;
    std::uint8_t level = 0;  // 3DS PTMU scale: 0..5
    bool charging = false;
};

// Maps Nintendo 3DS PTMU_GetBatteryLevel (0..5) to a readable percentage.
inline std::uint8_t battery_level_to_percent(std::uint8_t level) noexcept {
    switch (level) {
        case 0: return 0;
        case 1: return 10;
        case 2: return 25;
        case 3: return 50;
        case 4: return 75;
        default: return 100;
    }
}

inline std::string format_battery_label(const BatteryStatus& status) {
    if (!status.available) {
        return "BAT N/A";
    }
    char buf[32];
    const unsigned int pct = battery_level_to_percent(status.level);
    if (status.charging) {
        std::snprintf(buf, sizeof(buf), "BAT %u%% CHG", pct);
    } else {
        std::snprintf(buf, sizeof(buf), "BAT %u%%", pct);
    }
    return buf;
}

inline std::string format_session_duration(std::uint64_t elapsed_ms) {
    const std::uint64_t total_sec = elapsed_ms / 1000ULL;
    const std::uint64_t hours = std::min<std::uint64_t>(999ULL, total_sec / 3600ULL);
    const std::uint64_t mins = (total_sec / 60ULL) % 60ULL;
    const std::uint64_t secs = total_sec % 60ULL;
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02llu:%02llu:%02llu",
                  static_cast<unsigned long long>(hours),
                  static_cast<unsigned long long>(mins),
                  static_cast<unsigned long long>(secs));
    return buf;
}

inline std::string format_clock_time(int hour, int minute, int second) {
    const int h = std::clamp(hour, 0, 23);
    const int m = std::clamp(minute, 0, 59);
    const int s = std::clamp(second, 0, 59);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", h, m, s);
    return buf;
}

inline std::string format_clock_date(int year, int month, int day) {
    const int y = std::clamp(year, 1970, 9999);
    const int mo = std::clamp(month, 1, 12);
    const int d = std::clamp(day, 1, 31);
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, mo, d);
    return buf;
}

inline std::string format_autosave_label(std::uint32_t minutes) {
    if (minutes == 0) {
        return "OFF";
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%uM", static_cast<unsigned int>(minutes));
    return buf;
}

// Shared 320x240 bottom-screen HUD touch layout constants.
namespace hud_layout {

constexpr int kScreenW = 320;
constexpr int kScreenH = 240;

// Top header tab buttons (visible on both System and Watch tabs).
constexpr HudRect kTabSys{154, 3, 44, 17};
constexpr HudRect kTabWatch{202, 3, 56, 17};
constexpr int kHeaderMaxY = 24;

// System tab bottom 6-button deck (6px margins, 4px gaps, 48x40 each).
constexpr HudRect kSysBtnScale{6, 194, 48, 40};
constexpr HudRect kSysBtnFilter{58, 194, 48, 40};
constexpr HudRect kSysBtnTurbo{110, 194, 48, 40};
constexpr HudRect kSysBtnTouch{162, 194, 48, 40};
constexpr HudRect kSysBtnHide{214, 194, 48, 40};
constexpr HudRect kSysBtnExit{266, 194, 48, 40};
constexpr int kSysDeckMinY = 192;

// Watch tab Row 1 quick actions (four 74x34 buttons, 6px margins, 4px gaps).
constexpr HudRect kWatchBtnAutosave{6, 150, 74, 36};
constexpr HudRect kWatchBtnSaveNow{84, 150, 74, 36};
constexpr HudRect kWatchBtnMenuX{162, 150, 74, 36};
constexpr HudRect kWatchBtnQuickF5{240, 150, 74, 36};

// Watch tab Row 2 display/system shortcuts (six 48x40 buttons matching deck rhythm).
constexpr HudRect kWatchBtnScale{6, 194, 48, 40};
constexpr HudRect kWatchBtnTurbo{58, 194, 48, 40};
constexpr HudRect kWatchBtnFilter{110, 194, 48, 40};
constexpr HudRect kWatchBtnSys{162, 194, 48, 40};
constexpr HudRect kWatchBtnHide{214, 194, 48, 40};
constexpr HudRect kWatchBtnExit{266, 194, 48, 40};

}  // namespace hud_layout

}  // namespace pocketxp::core
