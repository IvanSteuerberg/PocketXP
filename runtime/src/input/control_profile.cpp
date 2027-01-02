// SPDX-License-Identifier: MIT
#include "pocketxp/input/control_profile.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace pocketxp::input {
namespace {

std::string trim_ascii(std::string_view s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

std::string lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

bool parse_bool_str(std::string_view text, bool& out) noexcept {
    const std::string lv = lower_ascii(trim_ascii(text));
    if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") {
        out = true;
        return true;
    }
    if (lv == "0" || lv == "false" || lv == "no" || lv == "off") {
        out = false;
        return true;
    }
    return false;
}

bool parse_i16_clamped(std::string_view text, std::int16_t lo, std::int16_t hi, std::int16_t& out) noexcept {
    const std::string trimmed = trim_ascii(text);
    if (trimmed.empty()) return false;
    char* end = nullptr;
    const long v = std::strtol(trimmed.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    out = static_cast<std::int16_t>(std::clamp<long>(v, lo, hi));
    return true;
}

}  // namespace

ControlProfile ControlProfile::from_preset(ControlPreset preset) noexcept {
    ControlProfile p{};
    p.preset = (preset == ControlPreset::Custom) ? ControlPreset::Standard : preset;
    p.bindings.fill(ControlAction::None);
    p.circle_pad_deadzone = 40;
    p.cstick_deadzone = 32;
    p.cstick_scroll_enabled = false;
    p.right_click_mod = PhysicalInput::L;
    p.right_click_mod_enabled = true;

    // Directional pad & Circle Pad always default to RGSS1 directions.
    p.set_binding(PhysicalInput::DUp, ControlAction::RgssUp);
    p.set_binding(PhysicalInput::DDown, ControlAction::RgssDown);
    p.set_binding(PhysicalInput::DLeft, ControlAction::RgssLeft);
    p.set_binding(PhysicalInput::DRight, ControlAction::RgssRight);
    p.set_binding(PhysicalInput::CPadUp, ControlAction::RgssUp);
    p.set_binding(PhysicalInput::CPadDown, ControlAction::RgssDown);
    p.set_binding(PhysicalInput::CPadLeft, ControlAction::RgssLeft);
    p.set_binding(PhysicalInput::CPadRight, ControlAction::RgssRight);

    // New 3DS ZL / ZR / C-Stick defaults:
    // ZL -> toggle 2X Turbo, ZR -> F5 quick action, C-Stick -> directional quick keys.
    p.set_binding(PhysicalInput::ZL, ControlAction::SysToggleTurbo);
    p.set_binding(PhysicalInput::ZR, ControlAction::RgssF5);
    p.set_binding(PhysicalInput::CStickUp, ControlAction::RgssF6);
    p.set_binding(PhysicalInput::CStickDown, ControlAction::RgssF7);
    p.set_binding(PhysicalInput::CStickLeft, ControlAction::RgssY);
    p.set_binding(PhysicalInput::CStickRight, ControlAction::RgssZ);

    p.set_binding(PhysicalInput::Start, ControlAction::RgssF8);
    p.set_binding(PhysicalInput::Select, ControlAction::SysToggleHud);

    switch (p.preset) {
        case ControlPreset::Standard:
            p.set_binding(PhysicalInput::A, ControlAction::RgssC);
            p.set_binding(PhysicalInput::B, ControlAction::RgssB);
            p.set_binding(PhysicalInput::X, ControlAction::RgssA);
            p.set_binding(PhysicalInput::Y, ControlAction::RgssX);
            p.set_binding(PhysicalInput::L, ControlAction::RgssL);
            p.set_binding(PhysicalInput::R, ControlAction::RgssR);
            break;

        case ControlPreset::ActionRunOnB:
            // Classic handheld RPG layout: B = Run/Shift (RGSS1 A), Y = Cancel/Menu (RGSS1 B),
            // A = Confirm (RGSS1 C), X = Aux/Menu (RGSS1 X).
            p.set_binding(PhysicalInput::A, ControlAction::RgssC);
            p.set_binding(PhysicalInput::B, ControlAction::RgssA);
            p.set_binding(PhysicalInput::Y, ControlAction::RgssB);
            p.set_binding(PhysicalInput::X, ControlAction::RgssX);
            p.set_binding(PhysicalInput::L, ControlAction::RgssL);
            p.set_binding(PhysicalInput::R, ControlAction::RgssR);
            break;

        case ControlPreset::LeftHanded:
            // Left-handed layout: ABXY act as right-hand D-Pad, shoulders take action buttons,
            // and C-Stick provides right-thumb movement alongside D-Pad / Circle Pad.
            p.set_binding(PhysicalInput::X, ControlAction::RgssUp);
            p.set_binding(PhysicalInput::B, ControlAction::RgssDown);
            p.set_binding(PhysicalInput::Y, ControlAction::RgssLeft);
            p.set_binding(PhysicalInput::A, ControlAction::RgssRight);
            p.set_binding(PhysicalInput::L, ControlAction::RgssC);
            p.set_binding(PhysicalInput::R, ControlAction::RgssB);
            p.set_binding(PhysicalInput::ZL, ControlAction::SysToggleTurbo);
            p.set_binding(PhysicalInput::ZR, ControlAction::RgssA);
            p.set_binding(PhysicalInput::CStickUp, ControlAction::RgssUp);
            p.set_binding(PhysicalInput::CStickDown, ControlAction::RgssDown);
            p.set_binding(PhysicalInput::CStickLeft, ControlAction::RgssLeft);
            p.set_binding(PhysicalInput::CStickRight, ControlAction::RgssRight);
            p.right_click_mod = PhysicalInput::R;
            break;

        case ControlPreset::Custom:
            break;
    }

    return p;
}

ControlPreset next_control_preset(ControlPreset current) noexcept {
    switch (current) {
        case ControlPreset::Standard: return ControlPreset::ActionRunOnB;
        case ControlPreset::ActionRunOnB: return ControlPreset::LeftHanded;
        case ControlPreset::LeftHanded: return ControlPreset::Standard;
        case ControlPreset::Custom: return ControlPreset::Standard;
    }
    return ControlPreset::Standard;
}

const char* control_preset_id(ControlPreset preset) noexcept {
    switch (preset) {
        case ControlPreset::Standard: return "standard";
        case ControlPreset::ActionRunOnB: return "action_run_b";
        case ControlPreset::LeftHanded: return "left_handed";
        case ControlPreset::Custom: return "custom";
    }
    return "standard";
}

const char* control_preset_label(ControlPreset preset) noexcept {
    switch (preset) {
        case ControlPreset::Standard: return "STANDARD";
        case ControlPreset::ActionRunOnB: return "RUN-ON-B";
        case ControlPreset::LeftHanded: return "LEFT-HAND";
        case ControlPreset::Custom: return "CUSTOM";
    }
    return "STANDARD";
}

bool parse_control_preset(std::string_view text, ControlPreset& out) noexcept {
    const std::string lv = lower_ascii(trim_ascii(text));
    if (lv == "standard" || lv == "default") {
        out = ControlPreset::Standard;
        return true;
    }
    if (lv == "action_run_b" || lv == "action" || lv == "run_on_b" || lv == "run-on-b") {
        out = ControlPreset::ActionRunOnB;
        return true;
    }
    if (lv == "left_handed" || lv == "left-handed" || lv == "left_hand" || lv == "lefthanded") {
        out = ControlPreset::LeftHanded;
        return true;
    }
    if (lv == "custom") {
        out = ControlPreset::Custom;
        return true;
    }
    return false;
}

const char* physical_input_name(PhysicalInput input) noexcept {
    switch (input) {
        case PhysicalInput::A: return "a";
        case PhysicalInput::B: return "b";
        case PhysicalInput::X: return "x";
        case PhysicalInput::Y: return "y";
        case PhysicalInput::L: return "l";
        case PhysicalInput::R: return "r";
        case PhysicalInput::ZL: return "zl";
        case PhysicalInput::ZR: return "zr";
        case PhysicalInput::DUp: return "dup";
        case PhysicalInput::DDown: return "ddown";
        case PhysicalInput::DLeft: return "dleft";
        case PhysicalInput::DRight: return "dright";
        case PhysicalInput::CPadUp: return "cpad_up";
        case PhysicalInput::CPadDown: return "cpad_down";
        case PhysicalInput::CPadLeft: return "cpad_left";
        case PhysicalInput::CPadRight: return "cpad_right";
        case PhysicalInput::CStickUp: return "cstick_up";
        case PhysicalInput::CStickDown: return "cstick_down";
        case PhysicalInput::CStickLeft: return "cstick_left";
        case PhysicalInput::CStickRight: return "cstick_right";
        case PhysicalInput::Start: return "start";
        case PhysicalInput::Select: return "select";
        case PhysicalInput::Count: break;
    }
    return "unknown";
}

bool parse_physical_input(std::string_view text, PhysicalInput& out) noexcept {
    const std::string lv = lower_ascii(trim_ascii(text));
    for (std::size_t i = 0; i < kPhysicalInputCount; ++i) {
        const auto phys = static_cast<PhysicalInput>(i);
        if (lv == physical_input_name(phys)) {
            out = phys;
            return true;
        }
    }
    // Common aliases for readability in hand-edited controls.ini files.
    if (lv == "dpad_up" || lv == "d_up") { out = PhysicalInput::DUp; return true; }
    if (lv == "dpad_down" || lv == "d_down") { out = PhysicalInput::DDown; return true; }
    if (lv == "dpad_left" || lv == "d_left") { out = PhysicalInput::DLeft; return true; }
    if (lv == "dpad_right" || lv == "d_right") { out = PhysicalInput::DRight; return true; }
    if (lv == "c_up") { out = PhysicalInput::CStickUp; return true; }
    if (lv == "c_down") { out = PhysicalInput::CStickDown; return true; }
    if (lv == "c_left") { out = PhysicalInput::CStickLeft; return true; }
    if (lv == "c_right") { out = PhysicalInput::CStickRight; return true; }
    return false;
}

const char* control_action_name(ControlAction action) noexcept {
    switch (action) {
        case ControlAction::None: return "NONE";
        case ControlAction::RgssUp: return "UP";
        case ControlAction::RgssDown: return "DOWN";
        case ControlAction::RgssLeft: return "LEFT";
        case ControlAction::RgssRight: return "RIGHT";
        case ControlAction::RgssA: return "A";
        case ControlAction::RgssB: return "B";
        case ControlAction::RgssC: return "C";
        case ControlAction::RgssX: return "X";
        case ControlAction::RgssY: return "Y";
        case ControlAction::RgssZ: return "Z";
        case ControlAction::RgssL: return "L";
        case ControlAction::RgssR: return "R";
        case ControlAction::RgssF5: return "F5";
        case ControlAction::RgssF6: return "F6";
        case ControlAction::RgssF7: return "F7";
        case ControlAction::RgssF8: return "F8";
        case ControlAction::RgssF9: return "F9";
        case ControlAction::SysToggleTurbo: return "SYS_TURBO";
        case ControlAction::SysToggleHud: return "SYS_HUD";
        case ControlAction::SysToggleStretch: return "SYS_STRETCH";
        case ControlAction::SysQuickSave: return "SYS_QUICKSAVE";
        case ControlAction::SysRightClickMod: return "SYS_RMB";
        case ControlAction::SysScrollUp: return "SYS_SCROLL_UP";
        case ControlAction::SysScrollDown: return "SYS_SCROLL_DOWN";
        case ControlAction::Count: break;
    }
    return "NONE";
}

bool parse_control_action(std::string_view text, ControlAction& out) noexcept {
    const std::string lv = lower_ascii(trim_ascii(text));
    if (lv == "none" || lv == "unbound" || lv == "-") { out = ControlAction::None; return true; }
    if (lv == "up" || lv == "rgss_up") { out = ControlAction::RgssUp; return true; }
    if (lv == "down" || lv == "rgss_down") { out = ControlAction::RgssDown; return true; }
    if (lv == "left" || lv == "rgss_left") { out = ControlAction::RgssLeft; return true; }
    if (lv == "right" || lv == "rgss_right") { out = ControlAction::RgssRight; return true; }
    if (lv == "a" || lv == "rgss_a" || lv == "shift" || lv == "run") { out = ControlAction::RgssA; return true; }
    if (lv == "b" || lv == "rgss_b" || lv == "cancel" || lv == "esc") { out = ControlAction::RgssB; return true; }
    if (lv == "c" || lv == "rgss_c" || lv == "confirm" || lv == "enter") { out = ControlAction::RgssC; return true; }
    if (lv == "x" || lv == "rgss_x" || lv == "menu") { out = ControlAction::RgssX; return true; }
    if (lv == "y" || lv == "rgss_y") { out = ControlAction::RgssY; return true; }
    if (lv == "z" || lv == "rgss_z") { out = ControlAction::RgssZ; return true; }
    if (lv == "l" || lv == "rgss_l") { out = ControlAction::RgssL; return true; }
    if (lv == "r" || lv == "rgss_r") { out = ControlAction::RgssR; return true; }
    if (lv == "f5" || lv == "rgss_f5") { out = ControlAction::RgssF5; return true; }
    if (lv == "f6" || lv == "rgss_f6") { out = ControlAction::RgssF6; return true; }
    if (lv == "f7" || lv == "rgss_f7") { out = ControlAction::RgssF7; return true; }
    if (lv == "f8" || lv == "rgss_f8") { out = ControlAction::RgssF8; return true; }
    if (lv == "f9" || lv == "rgss_f9") { out = ControlAction::RgssF9; return true; }
    if (lv == "sys_turbo" || lv == "turbo" || lv == "toggle_turbo") { out = ControlAction::SysToggleTurbo; return true; }
    if (lv == "sys_hud" || lv == "hud" || lv == "toggle_hud") { out = ControlAction::SysToggleHud; return true; }
    if (lv == "sys_stretch" || lv == "stretch" || lv == "toggle_stretch") { out = ControlAction::SysToggleStretch; return true; }
    if (lv == "sys_quicksave" || lv == "quicksave" || lv == "autosave_now") { out = ControlAction::SysQuickSave; return true; }
    if (lv == "sys_rmb" || lv == "rmb" || lv == "right_click") { out = ControlAction::SysRightClickMod; return true; }
    if (lv == "sys_scroll_up" || lv == "scroll_up") { out = ControlAction::SysScrollUp; return true; }
    if (lv == "sys_scroll_down" || lv == "scroll_down") { out = ControlAction::SysScrollDown; return true; }
    return false;
}

ControlAction next_remappable_action(ControlAction current) noexcept {
    static constexpr std::array<ControlAction, 17> kCycle = {{
        ControlAction::RgssC,
        ControlAction::RgssB,
        ControlAction::RgssA,
        ControlAction::RgssX,
        ControlAction::RgssY,
        ControlAction::RgssZ,
        ControlAction::RgssL,
        ControlAction::RgssR,
        ControlAction::RgssF5,
        ControlAction::RgssF6,
        ControlAction::RgssF7,
        ControlAction::RgssF8,
        ControlAction::RgssF9,
        ControlAction::SysToggleTurbo,
        ControlAction::SysQuickSave,
        ControlAction::SysToggleStretch,
        ControlAction::None,
    }};
    for (std::size_t i = 0; i < kCycle.size(); ++i) {
        if (kCycle[i] == current) {
            return kCycle[(i + 1U) % kCycle.size()];
        }
    }
    return kCycle[0];
}

bool control_action_to_rgss_button(ControlAction action, pal::Button& out) noexcept {
    switch (action) {
        case ControlAction::RgssUp: out = pal::Button::Up; return true;
        case ControlAction::RgssDown: out = pal::Button::Down; return true;
        case ControlAction::RgssLeft: out = pal::Button::Left; return true;
        case ControlAction::RgssRight: out = pal::Button::Right; return true;
        case ControlAction::RgssA: out = pal::Button::A; return true;
        case ControlAction::RgssB: out = pal::Button::B; return true;
        case ControlAction::RgssC: out = pal::Button::C; return true;
        case ControlAction::RgssX: out = pal::Button::X; return true;
        case ControlAction::RgssY: out = pal::Button::Y; return true;
        case ControlAction::RgssZ: out = pal::Button::Z; return true;
        case ControlAction::RgssL: out = pal::Button::L; return true;
        case ControlAction::RgssR: out = pal::Button::R; return true;
        case ControlAction::RgssF5: out = pal::Button::F5; return true;
        case ControlAction::RgssF6: out = pal::Button::F6; return true;
        case ControlAction::RgssF7: out = pal::Button::F7; return true;
        case ControlAction::RgssF8: out = pal::Button::F8; return true;
        case ControlAction::RgssF9: out = pal::Button::F9; return true;
        default: return false;
    }
}

void parse_control_profile_ini(std::string_view text, ControlProfile& in_out) {
    bool saw_explicit_binding_override = false;
    ControlPreset base_preset = in_out.preset;

    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) {
            nl = text.size();
        }
        std::string line = trim_ascii(text.substr(pos, nl - pos));
        pos = nl + 1;

        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') {
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = lower_ascii(trim_ascii(line.substr(0, eq)));
        const std::string val = trim_ascii(line.substr(eq + 1));
        if (key.empty() || val.empty()) {
            continue;
        }

        if (key == "preset") {
            ControlPreset parsed{};
            if (parse_control_preset(val, parsed)) {
                if (parsed != ControlPreset::Custom) {
                    in_out = ControlProfile::from_preset(parsed);
                    base_preset = parsed;
                    saw_explicit_binding_override = false;
                } else {
                    in_out.preset = ControlPreset::Custom;
                    base_preset = ControlPreset::Custom;
                }
            }
            continue;
        }
        if (key == "circle_pad_deadzone") {
            parse_i16_clamped(val, 5, 140, in_out.circle_pad_deadzone);
            continue;
        }
        if (key == "cstick_deadzone") {
            parse_i16_clamped(val, 5, 140, in_out.cstick_deadzone);
            continue;
        }
        if (key == "cstick_scroll") {
            parse_bool_str(val, in_out.cstick_scroll_enabled);
            continue;
        }
        if (key == "right_click_mod") {
            const std::string lv = lower_ascii(val);
            if (lv == "none" || lv == "off") {
                in_out.right_click_mod_enabled = false;
            } else {
                PhysicalInput phys{};
                if (parse_physical_input(lv, phys)) {
                    in_out.right_click_mod = phys;
                    in_out.right_click_mod_enabled = true;
                }
            }
            continue;
        }

        // Physical input binding key (accepts optional `bind_` prefix or bare key name).
        std::string_view phys_key = key;
        if (phys_key.size() > 5 && phys_key.substr(0, 5) == "bind_") {
            phys_key = phys_key.substr(5);
        }
        PhysicalInput phys{};
        ControlAction action{};
        if (parse_physical_input(phys_key, phys) && parse_control_action(val, action)) {
            if (in_out.binding(phys) != action) {
                saw_explicit_binding_override = true;
            }
            in_out.set_binding(phys, action);
        }
    }

    if (saw_explicit_binding_override && base_preset != ControlPreset::Custom) {
        const ControlProfile preset_ref = ControlProfile::from_preset(base_preset);
        if (in_out.bindings != preset_ref.bindings) {
            in_out.preset = ControlPreset::Custom;
        }
    }
}

std::string serialize_control_profile_ini(const ControlProfile& profile) {
    std::ostringstream oss;
    oss << "# PocketXP Nintendo 3DS / New 3DS Control Profile\n";
    oss << "# Global: sdmc:/3ds/pocketxp/controls.ini\n";
    oss << "# Per-game override: sdmc:/3ds/pocketxp/saves/<slug>/controls.ini\n";
    oss << "[controls]\n";
    oss << "preset = " << control_preset_id(profile.preset) << "\n";
    oss << "circle_pad_deadzone = " << profile.circle_pad_deadzone << "\n";
    oss << "cstick_deadzone = " << profile.cstick_deadzone << "\n";
    oss << "cstick_scroll = " << (profile.cstick_scroll_enabled ? "1" : "0") << "\n";
    oss << "right_click_mod = "
        << (profile.right_click_mod_enabled ? physical_input_name(profile.right_click_mod) : "none")
        << "\n\n";
    oss << "[bindings]\n";
    for (std::size_t i = 0; i < kPhysicalInputCount; ++i) {
        const auto phys = static_cast<PhysicalInput>(i);
        oss << physical_input_name(phys) << " = "
            << control_action_name(profile.bindings[i]) << "\n";
    }
    return oss.str();
}

bool load_control_profile_file(const std::string& path, ControlProfile& in_out) {
    if (path.empty()) return false;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (!ifs.good() && !ifs.eof()) return false;
    parse_control_profile_ini(oss.str(), in_out);
    return true;
}

bool save_control_profile_file(const std::string& path, const ControlProfile& profile) {
    if (path.empty()) return false;
    const std::string data = serialize_control_profile_ini(profile);
    const std::string tmp_path = path + ".tmp";
    std::FILE* fp = std::fopen(tmp_path.c_str(), "wb");
    if (!fp) return false;
    const std::size_t written = std::fwrite(data.data(), 1, data.size(), fp);
    const bool flush_ok = (std::fflush(fp) == 0);
    const bool close_ok = (std::fclose(fp) == 0);
    if (written != data.size() || !flush_ok || !close_ok) {
        std::remove(tmp_path.c_str());
        return false;
    }
    std::remove(path.c_str());
    if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
        std::remove(tmp_path.c_str());
        return false;
    }
    return true;
}

ControlProfile load_effective_control_profile(const std::string& global_ini_path,
                                              const std::string& game_override_ini_path) {
    ControlProfile effective = ControlProfile::from_preset(ControlPreset::Standard);
    if (!global_ini_path.empty()) {
        (void)load_control_profile_file(global_ini_path, effective);
    }
    if (!game_override_ini_path.empty()) {
        (void)load_control_profile_file(game_override_ini_path, effective);
    }
    return effective;
}

EvaluatedControls evaluate_physical_controls(const ControlProfile& profile,
                                             std::uint32_t phys_held_mask,
                                             std::uint32_t phys_down_mask) noexcept {
    EvaluatedControls out{};

    if (profile.right_click_mod_enabled &&
        (phys_held_mask & physical_bit(profile.right_click_mod)) != 0U) {
        out.right_click_held = true;
    }

    for (std::size_t i = 0; i < kPhysicalInputCount; ++i) {
        const auto phys = static_cast<PhysicalInput>(i);
        const std::uint32_t bit = physical_bit(phys);
        const bool is_held = (phys_held_mask & bit) != 0U;
        const bool is_down = (phys_down_mask & bit) != 0U;
        if (!is_held && !is_down) {
            continue;
        }

        const ControlAction action = profile.bindings[i];
        pal::Button rgss_btn{};
        if (control_action_to_rgss_button(action, rgss_btn)) {
            if (is_held) {
                const std::uint32_t idx = static_cast<std::uint32_t>(rgss_btn);
                if (idx < 32U) {
                    out.rgss_buttons_mask |= (1U << idx);
                }
            }
            continue;
        }

        switch (action) {
            case ControlAction::SysToggleTurbo:
                if (is_down) out.toggle_turbo_triggered = true;
                break;
            case ControlAction::SysToggleHud:
                if (is_down) out.toggle_hud_triggered = true;
                break;
            case ControlAction::SysToggleStretch:
                if (is_down) out.toggle_stretch_triggered = true;
                break;
            case ControlAction::SysQuickSave:
                if (is_down) out.quick_save_triggered = true;
                break;
            case ControlAction::SysRightClickMod:
                if (is_held) out.right_click_held = true;
                break;
            case ControlAction::SysScrollUp:
                if (is_held) out.scroll_v_dir = 1;
                break;
            case ControlAction::SysScrollDown:
                if (is_held) out.scroll_v_dir = -1;
                break;
            default:
                break;
        }
    }

    if (profile.cstick_scroll_enabled) {
        if ((phys_held_mask & physical_bit(PhysicalInput::CStickUp)) != 0U) {
            out.scroll_v_dir = 1;
        } else if ((phys_held_mask & physical_bit(PhysicalInput::CStickDown)) != 0U) {
            out.scroll_v_dir = -1;
        }
    }

    return out;
}

}  // namespace pocketxp::input
