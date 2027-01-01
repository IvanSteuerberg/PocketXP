// SPDX-License-Identifier: MIT
#include "pocketxp/input/input_manager.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace pocketxp::input {
namespace {

struct KeyMapEntry {
    std::uint32_t vk_code;
    std::uint32_t sc;
    const char* symbol;
};

// Canonical bidirectional mapping between Windows VK codes, USB HID / SDL
// scancodes, and lowercase mkxp-z symbol names.
constexpr std::array<KeyMapEntry, 69> kKeyMap = {{
    {vk::LButton, 0, "mouse_left"},
    {vk::RButton, 0, "mouse_right"},
    {vk::MButton, 0, "mouse_middle"},
    {vk::Back, scancode::Backspace, "backspace"},
    {vk::Tab, scancode::Tab, "tab"},
    {vk::Return, scancode::Return, "return"},
    {vk::Shift, scancode::LShift, "shift"},
    {vk::Control, scancode::LCtrl, "ctrl"},
    {vk::Menu, scancode::LAlt, "alt"},
    {vk::Escape, scancode::Escape, "escape"},
    {vk::Space, scancode::Space, "space"},
    {vk::Prior, scancode::PageUp, "pageup"},
    {vk::Next, scancode::PageDown, "pagedown"},
    {vk::End, scancode::End, "end"},
    {vk::Home, scancode::Home, "home"},
    {vk::Left, scancode::Left, "left"},
    {vk::Up, scancode::Up, "up"},
    {vk::Right, scancode::Right, "right"},
    {vk::Down, scancode::Down, "down"},
    {vk::Insert, scancode::Insert, "insert"},
    {vk::Delete, scancode::Delete, "delete"},
    // Digits 0..9 (USB HID orders 1..9 then 0)
    {0x30, scancode::Key0, "0"},
    {0x31, scancode::Key1 + 0, "1"},
    {0x32, scancode::Key1 + 1, "2"},
    {0x33, scancode::Key1 + 2, "3"},
    {0x34, scancode::Key1 + 3, "4"},
    {0x35, scancode::Key1 + 4, "5"},
    {0x36, scancode::Key1 + 5, "6"},
    {0x37, scancode::Key1 + 6, "7"},
    {0x38, scancode::Key1 + 7, "8"},
    {0x39, scancode::Key1 + 8, "9"},
    // Letters A..Z
    {0x41, scancode::A + 0, "a"},
    {0x42, scancode::A + 1, "b"},
    {0x43, scancode::A + 2, "c"},
    {0x44, scancode::A + 3, "d"},
    {0x45, scancode::A + 4, "e"},
    {0x46, scancode::A + 5, "f"},
    {0x47, scancode::A + 6, "g"},
    {0x48, scancode::A + 7, "h"},
    {0x49, scancode::A + 8, "i"},
    {0x4A, scancode::A + 9, "j"},
    {0x4B, scancode::A + 10, "k"},
    {0x4C, scancode::A + 11, "l"},
    {0x4D, scancode::A + 12, "m"},
    {0x4E, scancode::A + 13, "n"},
    {0x4F, scancode::A + 14, "o"},
    {0x50, scancode::A + 15, "p"},
    {0x51, scancode::A + 16, "q"},
    {0x52, scancode::A + 17, "r"},
    {0x53, scancode::A + 18, "s"},
    {0x54, scancode::A + 19, "t"},
    {0x55, scancode::A + 20, "u"},
    {0x56, scancode::A + 21, "v"},
    {0x57, scancode::A + 22, "w"},
    {0x58, scancode::A + 23, "x"},
    {0x59, scancode::A + 24, "y"},
    {0x5A, scancode::A + 25, "z"},
    // Function keys F1..F12
    {vk::F1 + 0, scancode::F1 + 0, "f1"},
    {vk::F1 + 1, scancode::F1 + 1, "f2"},
    {vk::F1 + 2, scancode::F1 + 2, "f3"},
    {vk::F1 + 3, scancode::F1 + 3, "f4"},
    {vk::F1 + 4, scancode::F1 + 4, "f5"},
    {vk::F1 + 5, scancode::F1 + 5, "f6"},
    {vk::F1 + 6, scancode::F1 + 6, "f7"},
    {vk::F1 + 7, scancode::F1 + 7, "f8"},
    {vk::F1 + 8, scancode::F1 + 8, "f9"},
    {vk::F1 + 9, scancode::F1 + 9, "f10"},
    {vk::F1 + 10, scancode::F1 + 10, "f11"},
    {vk::F1 + 11, scancode::F1 + 11, "f12"},
}};

bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::uint32_t vk_to_scancode(std::uint32_t vk_code) noexcept {
    switch (vk_code) {
        case vk::LShift:
            return scancode::LShift;
        case vk::RShift:
            return scancode::RShift;
        case vk::LControl:
            return scancode::LCtrl;
        case vk::RControl:
            return scancode::RCtrl;
        case vk::LMenu:
            return scancode::LAlt;
        case vk::RMenu:
            return scancode::RAlt;
        default:
            break;
    }
    for (const auto& entry : kKeyMap) {
        if (entry.vk_code == vk_code) {
            return entry.sc;
        }
    }
    return 0;
}

std::uint32_t scancode_to_vk(std::uint32_t sc) noexcept {
    if (sc == 0) {
        return 0;
    }
    switch (sc) {
        case scancode::RShift:
            return vk::Shift;
        case scancode::RCtrl:
            return vk::Control;
        case scancode::RAlt:
            return vk::Menu;
        default:
            break;
    }
    for (const auto& entry : kKeyMap) {
        if (entry.sc == sc) {
            return entry.vk_code;
        }
    }
    return 0;
}

std::string_view vk_to_symbol(std::uint32_t vk_code) noexcept {
    switch (vk_code) {
        case vk::LShift:
            return "lshift";
        case vk::RShift:
            return "rshift";
        case vk::LControl:
            return "lctrl";
        case vk::RControl:
            return "rctrl";
        case vk::LMenu:
            return "lalt";
        case vk::RMenu:
            return "ralt";
        default:
            break;
    }
    for (const auto& entry : kKeyMap) {
        if (entry.vk_code == vk_code) {
            return entry.symbol;
        }
    }
    return {};
}

std::uint32_t symbol_to_vk(std::string_view symbol) noexcept {
    if (symbol.empty()) {
        return 0;
    }
    if (ascii_iequals(symbol, "enter")) {
        return vk::Return;
    }
    if (ascii_iequals(symbol, "esc")) {
        return vk::Escape;
    }
    if (ascii_iequals(symbol, "lshift")) {
        return vk::LShift;
    }
    if (ascii_iequals(symbol, "rshift")) {
        return vk::RShift;
    }
    if (ascii_iequals(symbol, "lctrl") || ascii_iequals(symbol, "lcontrol")) {
        return vk::LControl;
    }
    if (ascii_iequals(symbol, "rctrl") || ascii_iequals(symbol, "rcontrol")) {
        return vk::RControl;
    }
    if (ascii_iequals(symbol, "lalt")) {
        return vk::LMenu;
    }
    if (ascii_iequals(symbol, "ralt")) {
        return vk::RMenu;
    }
    if (ascii_iequals(symbol, "control")) {
        return vk::Control;
    }
    for (const auto& entry : kKeyMap) {
        if (ascii_iequals(symbol, entry.symbol)) {
            return entry.vk_code;
        }
    }
    return 0;
}

std::string_view scancode_to_symbol(std::uint32_t sc) noexcept {
    if (sc == 0) {
        return {};
    }
    switch (sc) {
        case scancode::LShift:
            return "lshift";
        case scancode::RShift:
            return "rshift";
        case scancode::LCtrl:
            return "lctrl";
        case scancode::RCtrl:
            return "rctrl";
        case scancode::LAlt:
            return "lalt";
        case scancode::RAlt:
            return "ralt";
        default:
            break;
    }
    for (const auto& entry : kKeyMap) {
        if (entry.sc == sc) {
            return entry.symbol;
        }
    }
    return {};
}

std::uint32_t symbol_to_scancode(std::string_view symbol) noexcept {
    return vk_to_scancode(symbol_to_vk(symbol));
}

std::uint32_t button_to_default_vk(pal::Button button) noexcept {
    switch (button) {
        case pal::Button::Down:
            return vk::Down;
        case pal::Button::Left:
            return vk::Left;
        case pal::Button::Right:
            return vk::Right;
        case pal::Button::Up:
            return vk::Up;
        case pal::Button::A:
            return vk::Shift;
        case pal::Button::B:
            return vk::Escape;
        case pal::Button::C:
            return vk::Return;
        case pal::Button::X:
            return 0x41;  // 'A'
        case pal::Button::Y:
            return 0x53;  // 'S'
        case pal::Button::Z:
            return 0x44;  // 'D'
        case pal::Button::L:
            return 0x51;  // 'Q'
        case pal::Button::R:
            return 0x57;  // 'W'
        case pal::Button::Shift:
            return vk::Shift;
        case pal::Button::Ctrl:
            return vk::Control;
        case pal::Button::Alt:
            return vk::Menu;
        case pal::Button::F5:
            return vk::F5;
        case pal::Button::F6:
            return vk::F6;
        case pal::Button::F7:
            return vk::F7;
        case pal::Button::F8:
            return vk::F8;
        case pal::Button::F9:
            return vk::F9;
        default:
            return 0;
    }
}

void TouchMouseConverter::set_mode(pal::TouchMouseMode mode) noexcept {
    if (mode_ == mode) {
        return;
    }
    mode_ = mode;
    rel_x_ = static_cast<float>(state_.x);
    rel_y_ = static_cast<float>(state_.y);
    was_touching_ = false;
    drag_exceeded_threshold_ = false;
    state_.left_down = false;
    state_.right_down = false;
}

void TouchMouseConverter::set_virtual_resolution(std::uint32_t width,
                                                 std::uint32_t height) noexcept {
    config_.virtual_width = (width > 0) ? width : 1;
    config_.virtual_height = (height > 0) ? height : 1;
    clamp_cursor();
}

void TouchMouseConverter::reset() noexcept {
    state_ = {};
    rel_x_ = 0.0f;
    rel_y_ = 0.0f;
    was_touching_ = false;
    anchor_x_ = 0;
    anchor_y_ = 0;
    last_tx_ = 0;
    last_ty_ = 0;
    drag_exceeded_threshold_ = false;
    tap_right_button_ = false;
    touch_start_us_ = 0;
}

void TouchMouseConverter::clamp_cursor() noexcept {
    const std::int32_t max_x = static_cast<std::int32_t>(config_.virtual_width) - 1;
    const std::int32_t max_y = static_cast<std::int32_t>(config_.virtual_height) - 1;
    state_.x = std::clamp<std::int32_t>(state_.x, 0, max_x);
    state_.y = std::clamp<std::int32_t>(state_.y, 0, max_y);
    rel_x_ = static_cast<float>(state_.x);
    rel_y_ = static_cast<float>(state_.y);
}

void TouchMouseConverter::update(bool touching,
                                 std::int32_t touch_x,
                                 std::int32_t touch_y,
                                 bool right_click_modifier,
                                 std::uint64_t now_us,
                                 std::int32_t scroll_v) {
    state_.scroll_v = scroll_v;
    state_.left_down = false;
    state_.right_down = false;

    const std::int32_t max_bx =
        (config_.bottom_width > 0) ? static_cast<std::int32_t>(config_.bottom_width - 1) : 0;
    const std::int32_t max_by =
        (config_.bottom_height > 0) ? static_cast<std::int32_t>(config_.bottom_height - 1) : 0;
    const std::int32_t clamped_tx = std::clamp<std::int32_t>(touch_x, 0, max_bx);
    const std::int32_t clamped_ty = std::clamp<std::int32_t>(touch_y, 0, max_by);

    if (mode_ == pal::TouchMouseMode::Absolute) {
        if (touching) {
            const std::int64_t bw = (config_.bottom_width > 0) ? config_.bottom_width : 1;
            const std::int64_t bh = (config_.bottom_height > 0) ? config_.bottom_height : 1;
            state_.x = static_cast<std::int32_t>(
                (static_cast<std::int64_t>(clamped_tx) * config_.virtual_width) / bw);
            state_.y = static_cast<std::int32_t>(
                (static_cast<std::int64_t>(clamped_ty) * config_.virtual_height) / bh);
            clamp_cursor();
            state_.in_window = true;
            if (right_click_modifier) {
                state_.right_down = true;
            } else {
                state_.left_down = true;
            }
        }
        was_touching_ = touching;
        return;
    }

    // Relative touchpad mode: drag moves cursor, quick tap emits a click pulse.
    if (touching) {
        state_.in_window = true;
        if (!was_touching_) {
            anchor_x_ = clamped_tx;
            anchor_y_ = clamped_ty;
            last_tx_ = clamped_tx;
            last_ty_ = clamped_ty;
            drag_exceeded_threshold_ = false;
            tap_right_button_ = right_click_modifier;
            touch_start_us_ = now_us;
        } else {
            const std::int32_t dx = clamped_tx - last_tx_;
            const std::int32_t dy = clamped_ty - last_ty_;
            last_tx_ = clamped_tx;
            last_ty_ = clamped_ty;

            rel_x_ += static_cast<float>(dx) * config_.relative_sensitivity;
            rel_y_ += static_cast<float>(dy) * config_.relative_sensitivity;
            state_.x = static_cast<std::int32_t>(std::lround(rel_x_));
            state_.y = static_cast<std::int32_t>(std::lround(rel_y_));
            clamp_cursor();

            const std::int32_t total_dx = std::abs(clamped_tx - anchor_x_);
            const std::int32_t total_dy = std::abs(clamped_ty - anchor_y_);
            if (total_dx > config_.tap_move_threshold_px ||
                total_dy > config_.tap_move_threshold_px) {
                drag_exceeded_threshold_ = true;
            }
            if (right_click_modifier) {
                tap_right_button_ = true;
            }
        }
    } else if (was_touching_) {
        const std::uint64_t elapsed_us =
            (now_us >= touch_start_us_) ? (now_us - touch_start_us_) : 0;
        if (!drag_exceeded_threshold_ && elapsed_us <= config_.tap_max_duration_us) {
            if (tap_right_button_ || right_click_modifier) {
                state_.right_down = true;
            } else {
                state_.left_down = true;
            }
        }
        drag_exceeded_threshold_ = false;
        tap_right_button_ = false;
    }

    was_touching_ = touching;
}

void InputCore::reset() {
    buttons_ = {};
    keys_.clear();
    touch_mouse_.reset();
    now_us_ = 0;
    order_counter_ = 0;
    text_input_enabled_ = false;
    text_queue_.clear();
    clipboard_.clear();
}

bool InputCore::is_valid_button(pal::Button button) noexcept {
    return static_cast<std::size_t>(button) < kMaxButtons;
}

std::size_t InputCore::button_index(pal::Button button) noexcept {
    return static_cast<std::size_t>(button);
}

void InputCore::begin_frame(std::uint64_t now_us) {
    now_us_ = now_us;
    for (auto& state : buttons_) {
        state.next_held = false;
    }
    for (auto& [code, state] : keys_) {
        (void)code;
        state.next_held = false;
    }
}

void InputCore::set_button_state(pal::Button button, bool down) {
    if (!is_valid_button(button)) {
        return;
    }
    buttons_[button_index(button)].next_held = down;
}

void InputCore::set_key_state(std::uint32_t vk_code, bool down) {
    if (vk_code == 0) {
        return;
    }
    if (down) {
        keys_[vk_code].next_held = true;
    } else {
        auto it = keys_.find(vk_code);
        if (it != keys_.end()) {
            it->second.next_held = false;
        }
    }
}

void InputCore::advance_key(KeyState& state) {
    state.prev_held = state.held;
    state.held = state.next_held;
    if (state.held) {
        if (!state.prev_held) {
            state.frames_held = 1;
            state.press_start_us = now_us_;
            state.press_order = ++order_counter_;
        } else {
            ++state.frames_held;
        }
    } else {
        state.frames_held = 0;
        state.press_start_us = 0;
        state.press_order = 0;
    }
}

void InputCore::end_frame() {
    for (auto& state : buttons_) {
        advance_key(state);
    }
    for (auto& [code, state] : keys_) {
        (void)code;
        advance_key(state);
    }
}

bool InputCore::is_repeat_frame(const KeyState& state) const noexcept {
    if (!state.held) {
        return false;
    }
    if (state.frames_held == 1) {
        return true;
    }
    if (repeat_config_.interval_frames == 0) {
        return false;
    }
    if (state.frames_held <= repeat_config_.initial_delay_frames) {
        return false;
    }
    return ((state.frames_held - repeat_config_.initial_delay_frames - 1) %
            repeat_config_.interval_frames) == 0;
}

bool InputCore::press(pal::Button button) const noexcept {
    return is_valid_button(button) && buttons_[button_index(button)].held;
}

bool InputCore::trigger(pal::Button button) const noexcept {
    if (!is_valid_button(button)) {
        return false;
    }
    const auto& s = buttons_[button_index(button)];
    return s.held && !s.prev_held;
}

bool InputCore::repeat(pal::Button button) const noexcept {
    if (!is_valid_button(button)) {
        return false;
    }
    return is_repeat_frame(buttons_[button_index(button)]);
}

bool InputCore::release(pal::Button button) const noexcept {
    if (!is_valid_button(button)) {
        return false;
    }
    const auto& s = buttons_[button_index(button)];
    return !s.held && s.prev_held;
}

int InputCore::dir4() const noexcept {
    struct DirEntry {
        pal::Button button;
        int code;
    };
    constexpr std::array<DirEntry, 4> dirs = {{
        {pal::Button::Down, 2},
        {pal::Button::Left, 4},
        {pal::Button::Right, 6},
        {pal::Button::Up, 8},
    }};

    int best_code = 0;
    std::uint64_t best_order = 0;
    for (const auto& d : dirs) {
        const auto& s = buttons_[button_index(d.button)];
        if (s.held && s.press_order >= best_order) {
            best_order = s.press_order;
            best_code = d.code;
        }
    }
    return best_code;
}

int InputCore::dir8() const noexcept {
    const bool down = press(pal::Button::Down);
    const bool up = press(pal::Button::Up);
    const bool left = press(pal::Button::Left);
    const bool right = press(pal::Button::Right);

    int dx = 0;
    if (left && !right) {
        dx = -1;
    } else if (right && !left) {
        dx = 1;
    }

    int dy = 0;
    if (down && !up) {
        dy = -1;
    } else if (up && !down) {
        dy = 1;
    }

    if (dx == 0 && dy == 0) {
        return 0;
    }
    // Numpad layout: 5 + dx + dy * 3
    return 5 + dx + dy * 3;
}

bool InputCore::pressex(std::uint32_t key_code) const noexcept {
    auto is_exact = [&](std::uint32_t code) -> bool {
        auto it = keys_.find(code);
        return it != keys_.end() && it->second.held;
    };
    if (is_exact(key_code)) {
        return true;
    }
    if (key_code == vk::Shift) {
        return is_exact(vk::LShift) || is_exact(vk::RShift);
    }
    if (key_code == vk::Control) {
        return is_exact(vk::LControl) || is_exact(vk::RControl);
    }
    if (key_code == vk::Menu) {
        return is_exact(vk::LMenu) || is_exact(vk::RMenu);
    }
    return false;
}

bool InputCore::triggerex(std::uint32_t key_code) const noexcept {
    auto it = keys_.find(key_code);
    if (it != keys_.end() && it->second.held && !it->second.prev_held) {
        return true;
    }
    return false;
}

bool InputCore::repeatex(std::uint32_t key_code) const noexcept {
    auto it = keys_.find(key_code);
    if (it != keys_.end()) {
        return is_repeat_frame(it->second);
    }
    return false;
}

bool InputCore::releaseex(std::uint32_t key_code) const noexcept {
    auto it = keys_.find(key_code);
    if (it != keys_.end()) {
        return !it->second.held && it->second.prev_held;
    }
    return false;
}

std::uint64_t InputCore::time_us(std::uint32_t key_code) const noexcept {
    auto it = keys_.find(key_code);
    if (it == keys_.end() || !it->second.held) {
        return 0;
    }
    return (now_us_ >= it->second.press_start_us) ? (now_us_ - it->second.press_start_us) : 0;
}

void InputCore::push_text(const std::string& utf8_text) {
    if (!utf8_text.empty()) {
        text_queue_.push_back(utf8_text);
    }
}

std::string InputCore::gets() {
    if (text_queue_.empty()) {
        return {};
    }
    std::string combined;
    while (!text_queue_.empty()) {
        combined += text_queue_.front();
        text_queue_.pop_front();
    }
    return combined;
}

}  // namespace pocketxp::input
