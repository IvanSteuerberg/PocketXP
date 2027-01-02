// SPDX-License-Identifier: MIT
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

#include "pocketxp/core/hud_companion.hpp"

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

bool rects_overlap(const pocketxp::core::HudRect& a, const pocketxp::core::HudRect& b) noexcept {
    return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;
}

bool rect_in_bounds(const pocketxp::core::HudRect& r) noexcept {
    return r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0 &&
           r.x + r.w <= pocketxp::core::hud_layout::kScreenW &&
           r.y + r.h <= pocketxp::core::hud_layout::kScreenH;
}

void test_battery_mapping_and_formatting() {
    using namespace pocketxp::core;
    check(battery_level_to_percent(0) == 0, "ptmu level 0 -> 0%");
    check(battery_level_to_percent(1) == 10, "ptmu level 1 -> 10%");
    check(battery_level_to_percent(2) == 25, "ptmu level 2 -> 25%");
    check(battery_level_to_percent(3) == 50, "ptmu level 3 -> 50%");
    check(battery_level_to_percent(4) == 75, "ptmu level 4 -> 75%");
    check(battery_level_to_percent(5) == 100, "ptmu level 5 -> 100%");
    check(battery_level_to_percent(9) == 100, "ptmu level >5 clamped -> 100%");

    BatteryStatus unavail{};
    check(format_battery_label(unavail) == "BAT N/A", "unavailable battery label");

    BatteryStatus mid{true, 4, false};
    check(format_battery_label(mid) == "BAT 75%", "discharging battery label");

    BatteryStatus chg{true, 3, true};
    check(format_battery_label(chg) == "BAT 50% CHG", "charging battery label");
}

void test_clock_session_and_autosave_formatting() {
    using namespace pocketxp::core;
    check(format_session_duration(0) == "00:00:00", "session 0ms");
    check(format_session_duration(65000ULL) == "00:01:05", "session 65s");
    check(format_session_duration(3723999ULL) == "01:02:03", "session 1h02m03s");

    check(format_clock_time(9, 5, 3) == "09:05:03", "clock 09:05:03");
    check(format_clock_time(99, -4, 77) == "23:00:59", "clock clamped bounds");
    check(format_clock_date(2027, 1, 2) == "2027-01-02", "clock date");
    check(format_clock_date(1900, 0, 99) == "1970-01-31", "clock date clamped");

    check(format_autosave_label(0) == "OFF", "autosave 0 -> OFF");
    check(format_autosave_label(5) == "5M", "autosave 5 -> 5M");
    check(format_autosave_label(10) == "10M", "autosave 10 -> 10M");
    check(format_autosave_label(15) == "15M", "autosave 15 -> 15M");
}

void test_hud_layout_geometry() {
    using namespace pocketxp::core;
    namespace L = pocketxp::core::hud_layout;

    // Header tabs must be within header bar and non-overlapping.
    check(rect_in_bounds(L::kTabSys), "tab SYS in bounds");
    check(rect_in_bounds(L::kTabWatch), "tab WATCH in bounds");
    check(rect_in_bounds(L::kTabCtrl), "tab CTRL in bounds");
    check(!rects_overlap(L::kTabSys, L::kTabWatch), "SYS/WATCH tabs do not overlap");
    check(!rects_overlap(L::kTabSys, L::kTabCtrl), "SYS/CTRL tabs do not overlap");
    check(!rects_overlap(L::kTabWatch, L::kTabCtrl), "WATCH/CTRL tabs do not overlap");
    check(L::kTabSys.contains(L::kTabSys.x + L::kTabSys.w / 2, 10), "tab SYS contains center");
    check(L::kTabWatch.contains(L::kTabWatch.x + L::kTabWatch.w / 2, 10), "tab WATCH contains center");
    check(L::kTabCtrl.contains(L::kTabCtrl.x + L::kTabCtrl.w / 2, 10), "tab CTRL contains center");

    // System deck buttons must be in bounds and pairwise disjoint.
    const std::array<HudRect, 6> sys_btns = {{
        L::kSysBtnScale, L::kSysBtnFilter, L::kSysBtnTurbo,
        L::kSysBtnTouch, L::kSysBtnHide,   L::kSysBtnExit,
    }};
    for (std::size_t i = 0; i < sys_btns.size(); ++i) {
        check(rect_in_bounds(sys_btns[i]), "sys button in bounds");
        check(sys_btns[i].y >= L::kSysDeckMinY, "sys button inside deck band");
        for (std::size_t j = i + 1; j < sys_btns.size(); ++j) {
            check(!rects_overlap(sys_btns[i], sys_btns[j]), "sys buttons disjoint");
        }
    }

    // Watch tab controls (header tabs + 4 action buttons + 6 bottom buttons) must all be disjoint.
    const std::array<HudRect, 13> watch_btns = {{
        L::kTabSys,         L::kTabWatch,        L::kTabCtrl,
        L::kWatchBtnAutosave, L::kWatchBtnSaveNow, L::kWatchBtnMenuX, L::kWatchBtnQuickF5,
        L::kWatchBtnScale,  L::kWatchBtnTurbo,   L::kWatchBtnFilter,
        L::kWatchBtnSys,    L::kWatchBtnHide,    L::kWatchBtnExit,
    }};
    for (std::size_t i = 0; i < watch_btns.size(); ++i) {
        check(rect_in_bounds(watch_btns[i]), "watch button in bounds");
        for (std::size_t j = i + 1; j < watch_btns.size(); ++j) {
            check(!rects_overlap(watch_btns[i], watch_btns[j]), "watch buttons disjoint");
        }
    }

    // Controls quick-remapper tab controls must all be in bounds and pairwise disjoint.
    const std::array<HudRect, 17> ctrl_btns = {{
        L::kTabSys,         L::kTabWatch,        L::kTabCtrl,
        L::kCtrlBtnPreset,  L::kCtrlBtnReset,
        L::kCtrlBtnMapA,    L::kCtrlBtnMapB,     L::kCtrlBtnMapX,   L::kCtrlBtnMapY,
        L::kCtrlBtnMapL,    L::kCtrlBtnMapR,     L::kCtrlBtnMapZL,  L::kCtrlBtnMapZR,
        L::kCtrlBtnSaveGame, L::kCtrlBtnSaveGlobal, L::kCtrlBtnSys, L::kCtrlBtnExit,
    }};
    for (std::size_t i = 0; i < ctrl_btns.size(); ++i) {
        check(rect_in_bounds(ctrl_btns[i]), "ctrl button in bounds");
        for (std::size_t j = i + 1; j < ctrl_btns.size(); ++j) {
            check(!rects_overlap(ctrl_btns[i], ctrl_btns[j]), "ctrl buttons disjoint");
        }
    }
}

}  // namespace

int main() {
    test_battery_mapping_and_formatting();
    test_clock_session_and_autosave_formatting();
    test_hud_layout_geometry();

    if (g_failures > 0) {
        std::fprintf(stderr, "HUD companion tests FAILED with %d failure(s)\n", g_failures);
        return 1;
    }
    std::puts("HUD companion tests PASSED");
    return 0;
}
