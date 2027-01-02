// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "pocketxp/pal/input.hpp"

namespace pocketxp::input {

// Physical Nintendo 3DS / New 3DS hardware inputs.
enum class PhysicalInput : std::uint8_t {
    A = 0,
    B,
    X,
    Y,
    L,
    R,
    ZL,
    ZR,
    DUp,
    DDown,
    DLeft,
    DRight,
    CPadUp,
    CPadDown,
    CPadLeft,
    CPadRight,
    CStickUp,
    CStickDown,
    CStickLeft,
    CStickRight,
    Start,
    Select,
    Count
};

constexpr std::size_t kPhysicalInputCount = static_cast<std::size_t>(PhysicalInput::Count);

constexpr std::uint32_t physical_bit(PhysicalInput input) noexcept {
    return (static_cast<std::size_t>(input) < kPhysicalInputCount)
               ? (1U << static_cast<std::uint32_t>(input))
               : 0U;
}

// Target action bound to a physical 3DS button or stick direction.
enum class ControlAction : std::uint8_t {
    None = 0,
    // RGSS1 logical inputs
    RgssUp,
    RgssDown,
    RgssLeft,
    RgssRight,
    RgssA,
    RgssB,
    RgssC,
    RgssX,
    RgssY,
    RgssZ,
    RgssL,
    RgssR,
    RgssF5,
    RgssF6,
    RgssF7,
    RgssF8,
    RgssF9,
    // PocketXP system actions
    SysToggleTurbo,
    SysToggleHud,
    SysToggleStretch,
    SysQuickSave,
    SysRightClickMod,
    SysScrollUp,
    SysScrollDown,
    Count
};

// Built-in switchable 3DS control presets.
enum class ControlPreset : std::uint8_t {
    Standard = 0,
    ActionRunOnB = 1,
    LeftHanded = 2,
    Custom = 3,
};

struct ControlProfile {
    ControlPreset preset = ControlPreset::Standard;
    std::array<ControlAction, kPhysicalInputCount> bindings{};
    std::int16_t circle_pad_deadzone = 40;
    std::int16_t cstick_deadzone = 32;
    bool cstick_scroll_enabled = false;
    PhysicalInput right_click_mod = PhysicalInput::L;
    bool right_click_mod_enabled = true;

    static ControlProfile from_preset(ControlPreset preset) noexcept;

    ControlAction binding(PhysicalInput input) const noexcept {
        const std::size_t idx = static_cast<std::size_t>(input);
        return (idx < kPhysicalInputCount) ? bindings[idx] : ControlAction::None;
    }

    void set_binding(PhysicalInput input, ControlAction action) noexcept {
        const std::size_t idx = static_cast<std::size_t>(input);
        if (idx < kPhysicalInputCount) {
            bindings[idx] = action;
        }
    }
};

struct EvaluatedControls {
    // Bitmask indexed by static_cast<std::uint32_t>(pal::Button).
    std::uint32_t rgss_buttons_mask = 0;
    bool toggle_turbo_triggered = false;
    bool toggle_hud_triggered = false;
    bool toggle_stretch_triggered = false;
    bool quick_save_triggered = false;
    bool right_click_held = false;
    std::int32_t scroll_v_dir = 0;  // -1, 0, or +1

    bool button_down(pal::Button btn) const noexcept {
        const std::uint32_t idx = static_cast<std::uint32_t>(btn);
        return idx < 32U && ((rgss_buttons_mask & (1U << idx)) != 0U);
    }
};

// Cycles between the 3 built-in user-selectable presets (Standard -> Action/Run-on-B -> Left-Handed).
ControlPreset next_control_preset(ControlPreset current) noexcept;
const char* control_preset_id(ControlPreset preset) noexcept;
const char* control_preset_label(ControlPreset preset) noexcept;
bool parse_control_preset(std::string_view text, ControlPreset& out) noexcept;

const char* physical_input_name(PhysicalInput input) noexcept;
bool parse_physical_input(std::string_view text, PhysicalInput& out) noexcept;

const char* control_action_name(ControlAction action) noexcept;
bool parse_control_action(std::string_view text, ControlAction& out) noexcept;

// Cycles a single action forward through common remappable actions for quick on-device remapping.
ControlAction next_remappable_action(ControlAction current) noexcept;

bool control_action_to_rgss_button(ControlAction action, pal::Button& out) noexcept;

// Parses INI text and overlays onto `in_out`. Unknown keys/values are safely ignored.
// If `preset = <name>` appears, resets `in_out` to that preset before applying subsequent overrides.
void parse_control_profile_ini(std::string_view text, ControlProfile& in_out);

// Serializes the full control profile to deterministic human-readable INI text.
std::string serialize_control_profile_ini(const ControlProfile& profile);

bool load_control_profile_file(const std::string& path, ControlProfile& in_out);
bool save_control_profile_file(const std::string& path, const ControlProfile& profile);

// Loads Standard -> overlays global_ini_path (if present) -> overlays game_override_ini_path (if present).
ControlProfile load_effective_control_profile(const std::string& global_ini_path,
                                              const std::string& game_override_ini_path = {});

// Pure deterministic evaluator translating physical held/down bitmasks into RGSS1 + system actions.
EvaluatedControls evaluate_physical_controls(const ControlProfile& profile,
                                             std::uint32_t phys_held_mask,
                                             std::uint32_t phys_down_mask) noexcept;

}  // namespace pocketxp::input
