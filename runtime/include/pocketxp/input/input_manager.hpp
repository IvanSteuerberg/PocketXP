// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>

#include "pocketxp/pal/input.hpp"

namespace pocketxp::input {

// Windows Virtual-Key (VK) constants matching RGSS1 / mkxp-z / Win32API conventions.
namespace vk {
inline constexpr std::uint32_t LButton = 0x01;
inline constexpr std::uint32_t RButton = 0x02;
inline constexpr std::uint32_t MButton = 0x04;
inline constexpr std::uint32_t Back = 0x08;
inline constexpr std::uint32_t Tab = 0x09;
inline constexpr std::uint32_t Return = 0x0D;
inline constexpr std::uint32_t Shift = 0x10;
inline constexpr std::uint32_t Control = 0x11;
inline constexpr std::uint32_t Menu = 0x12;  // Alt
inline constexpr std::uint32_t Escape = 0x1B;
inline constexpr std::uint32_t Space = 0x20;
inline constexpr std::uint32_t Prior = 0x21;  // Page Up
inline constexpr std::uint32_t Next = 0x22;   // Page Down
inline constexpr std::uint32_t End = 0x23;
inline constexpr std::uint32_t Home = 0x24;
inline constexpr std::uint32_t Left = 0x25;
inline constexpr std::uint32_t Up = 0x26;
inline constexpr std::uint32_t Right = 0x27;
inline constexpr std::uint32_t Down = 0x28;
inline constexpr std::uint32_t Insert = 0x2D;
inline constexpr std::uint32_t Delete = 0x2E;
inline constexpr std::uint32_t Key0 = 0x30;
inline constexpr std::uint32_t KeyA = 0x41;
inline constexpr std::uint32_t F1 = 0x70;
inline constexpr std::uint32_t F2 = 0x71;
inline constexpr std::uint32_t F3 = 0x72;
inline constexpr std::uint32_t F4 = 0x73;
inline constexpr std::uint32_t F5 = 0x74;
inline constexpr std::uint32_t F6 = 0x75;
inline constexpr std::uint32_t F7 = 0x76;
inline constexpr std::uint32_t F8 = 0x77;
inline constexpr std::uint32_t F9 = 0x78;
inline constexpr std::uint32_t F10 = 0x79;
inline constexpr std::uint32_t F11 = 0x7A;
inline constexpr std::uint32_t F12 = 0x7B;
inline constexpr std::uint32_t LShift = 0xA0;
inline constexpr std::uint32_t RShift = 0xA1;
inline constexpr std::uint32_t LControl = 0xA2;
inline constexpr std::uint32_t RControl = 0xA3;
inline constexpr std::uint32_t LMenu = 0xA4;
inline constexpr std::uint32_t RMenu = 0xA5;
}  // namespace vk

// USB HID Usage Page 0x07 scancodes (matching SDL scancode numbering).
namespace scancode {
inline constexpr std::uint32_t A = 4;
inline constexpr std::uint32_t Key1 = 30;
inline constexpr std::uint32_t Key0 = 39;
inline constexpr std::uint32_t Return = 40;
inline constexpr std::uint32_t Escape = 41;
inline constexpr std::uint32_t Backspace = 42;
inline constexpr std::uint32_t Tab = 43;
inline constexpr std::uint32_t Space = 44;
inline constexpr std::uint32_t F1 = 58;
inline constexpr std::uint32_t F12 = 69;
inline constexpr std::uint32_t Insert = 73;
inline constexpr std::uint32_t Home = 74;
inline constexpr std::uint32_t PageUp = 75;
inline constexpr std::uint32_t Delete = 76;
inline constexpr std::uint32_t End = 77;
inline constexpr std::uint32_t PageDown = 78;
inline constexpr std::uint32_t Right = 79;
inline constexpr std::uint32_t Left = 80;
inline constexpr std::uint32_t Down = 81;
inline constexpr std::uint32_t Up = 82;
inline constexpr std::uint32_t LCtrl = 224;
inline constexpr std::uint32_t LShift = 225;
inline constexpr std::uint32_t LAlt = 226;
inline constexpr std::uint32_t RCtrl = 228;
inline constexpr std::uint32_t RShift = 229;
inline constexpr std::uint32_t RAlt = 230;
}  // namespace scancode

// Bidirectional Windows VK <-> SDL scancode <-> symbol name mappings.
std::uint32_t vk_to_scancode(std::uint32_t vk_code) noexcept;
std::uint32_t scancode_to_vk(std::uint32_t sc) noexcept;
std::string_view vk_to_symbol(std::uint32_t vk_code) noexcept;
std::uint32_t symbol_to_vk(std::string_view symbol) noexcept;
std::string_view scancode_to_symbol(std::uint32_t sc) noexcept;
std::uint32_t symbol_to_scancode(std::string_view symbol) noexcept;
std::uint32_t button_to_default_vk(pal::Button button) noexcept;

// Authentic RGSS1 repeat cadence:
// Fires on frame 1 (trigger), waits `initial_delay_frames`, then repeats every
// `interval_frames` frames.
struct RepeatConfig {
    std::uint32_t initial_delay_frames = 20;
    std::uint32_t interval_frames = 6;
};

struct TouchMouseConfig {
    std::uint32_t bottom_width = 320;
    std::uint32_t bottom_height = 240;
    std::uint32_t virtual_width = 640;
    std::uint32_t virtual_height = 480;
    float relative_sensitivity = 2.0f;
    std::int32_t tap_move_threshold_px = 4;
    std::uint64_t tap_max_duration_us = 250000;
};

// Converts bottom-screen touch input (320x240) to unified virtual mouse coordinates.
class TouchMouseConverter {
public:
    void set_mode(pal::TouchMouseMode mode) noexcept;
    pal::TouchMouseMode mode() const noexcept { return mode_; }

    void set_virtual_resolution(std::uint32_t width, std::uint32_t height) noexcept;
    std::uint32_t virtual_width() const noexcept { return config_.virtual_width; }
    std::uint32_t virtual_height() const noexcept { return config_.virtual_height; }

    void set_config(const TouchMouseConfig& config) noexcept { config_ = config; }
    const TouchMouseConfig& config() const noexcept { return config_; }

    void reset() noexcept;

    // Updates pointer state for the current frame.
    // `right_click_modifier`: when true, touch/tap acts as right-click (0x02).
    void update(bool touching,
                std::int32_t touch_x,
                std::int32_t touch_y,
                bool right_click_modifier,
                std::uint64_t now_us,
                std::int32_t scroll_v);

    const pal::PointerState& state() const noexcept { return state_; }

private:
    void clamp_cursor() noexcept;

    pal::TouchMouseMode mode_ = pal::TouchMouseMode::Absolute;
    TouchMouseConfig config_{};
    pal::PointerState state_{};

    float rel_x_ = 0.0f;
    float rel_y_ = 0.0f;
    bool was_touching_ = false;
    std::int32_t anchor_x_ = 0;
    std::int32_t anchor_y_ = 0;
    std::int32_t last_tx_ = 0;
    std::int32_t last_ty_ = 0;
    bool drag_exceeded_threshold_ = false;
    bool tap_right_button_ = false;
    std::uint64_t touch_start_us_ = 0;
};

// Shared RGSS1 + mkxp-z input state tracker used by both 3DS and host backends.
class InputCore {
public:
    static constexpr std::size_t kMaxButtons = 32;

    void reset();
    void set_repeat_config(const RepeatConfig& config) noexcept { repeat_config_ = config; }
    const RepeatConfig& repeat_config() const noexcept { return repeat_config_; }

    // Begins a new frame tick with raw pressed state for buttons and VK codes.
    void begin_frame(std::uint64_t now_us);
    void set_button_state(pal::Button button, bool down);
    void set_key_state(std::uint32_t vk_code, bool down);
    void end_frame();

    // Standard RGSS1 polling.
    bool press(pal::Button button) const noexcept;
    bool trigger(pal::Button button) const noexcept;
    bool repeat(pal::Button button) const noexcept;
    bool release(pal::Button button) const noexcept;
    int dir4() const noexcept;
    int dir8() const noexcept;

    // Extended mkxp-z polling (Windows VK codes).
    bool pressex(std::uint32_t key_code) const noexcept;
    bool triggerex(std::uint32_t key_code) const noexcept;
    bool repeatex(std::uint32_t key_code) const noexcept;
    bool releaseex(std::uint32_t key_code) const noexcept;
    std::uint64_t time_us(std::uint32_t key_code) const noexcept;

    // Unified touch-to-mouse pointer state.
    TouchMouseConverter& touch_mouse() noexcept { return touch_mouse_; }
    const TouchMouseConverter& touch_mouse() const noexcept { return touch_mouse_; }
    pal::PointerState pointer() const noexcept { return touch_mouse_.state(); }
    std::int32_t mouse_x() const noexcept { return touch_mouse_.state().x; }
    std::int32_t mouse_y() const noexcept { return touch_mouse_.state().y; }
    std::int32_t scroll_v() const noexcept { return touch_mouse_.state().scroll_v; }
    bool mouse_in_window() const noexcept { return touch_mouse_.state().in_window; }

    // mkxp-z text input & clipboard extensions.
    void set_text_input(bool enabled) noexcept { text_input_enabled_ = enabled; }
    bool text_input() const noexcept { return text_input_enabled_; }
    void push_text(const std::string& utf8_text);
    std::string gets();

    void set_clipboard(std::string text) { clipboard_ = std::move(text); }
    const std::string& clipboard() const noexcept { return clipboard_; }

private:
    struct KeyState {
        bool held = false;
        bool prev_held = false;
        bool next_held = false;
        std::uint32_t frames_held = 0;
        std::uint64_t press_start_us = 0;
        std::uint64_t press_order = 0;
    };

    bool is_repeat_frame(const KeyState& state) const noexcept;
    void advance_key(KeyState& state);
    static bool is_valid_button(pal::Button button) noexcept;
    static std::size_t button_index(pal::Button button) noexcept;

    RepeatConfig repeat_config_{};
    TouchMouseConverter touch_mouse_{};
    std::array<KeyState, kMaxButtons> buttons_{};
    std::unordered_map<std::uint32_t, KeyState> keys_;
    std::uint64_t now_us_ = 0;
    std::uint64_t order_counter_ = 0;

    bool text_input_enabled_ = false;
    std::deque<std::string> text_queue_;
    std::string clipboard_;
};

}  // namespace pocketxp::input
