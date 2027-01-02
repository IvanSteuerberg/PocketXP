// SPDX-License-Identifier: MIT
#include "input_3ds.hpp"

#ifdef __3DS__

#include <3ds.h>

#include <algorithm>
#include <array>
#include <vector>

namespace pocketxp::platform3ds {

Input3dsProfile Input3dsProfile::default_profile() {
    Input3dsProfile p{};
    p.up = KEY_DUP;
    p.down = KEY_DDOWN;
    p.left = KEY_DLEFT;
    p.right = KEY_DRIGHT;
    p.btn_a = KEY_X;
    p.btn_b = KEY_B;
    p.btn_c = KEY_A;
    p.btn_x = KEY_Y;
    p.btn_y = KEY_ZL;
    p.btn_z = KEY_ZR;
    p.btn_l = KEY_L;
    p.btn_r = KEY_R;
    p.btn_f5 = KEY_SELECT;
    p.btn_f8 = KEY_START;
    p.right_click_mask = KEY_ZL;
    p.circle_pad_deadzone = 40;
    p.cstick_deadzone = 32;
    p.cstick_scroll_enabled = true;
    return p;
}

Input3dsProfile Input3dsProfile::left_shoulder_right_click_profile() {
    Input3dsProfile p = default_profile();
    p.right_click_mask = KEY_L | KEY_ZL;
    return p;
}

Input3ds::Input3ds() : profile_(Input3dsProfile::default_profile()) {}

Input3ds::~Input3ds() {
    shutdown();
}

bool Input3ds::init() {
    if (initialized_) {
        return true;
    }
    core_.reset();
    raw_touch_ = {};
    pulsed_buttons_mask_ = 0;
    cstick_scroll_accum_ = 0;
    initialized_ = true;
    return true;
}

void Input3ds::shutdown() {
    initialized_ = false;
    raw_touch_ = {};
    pulsed_buttons_mask_ = 0;
    core_.reset();
}

void Input3ds::inject_button_pulse(pal::Button button) {
    const auto idx = static_cast<std::uint32_t>(button);
    if (idx < input::InputCore::kMaxButtons) {
        pulsed_buttons_mask_ |= (1u << idx);
    }
}

void Input3ds::update() {
    if (!initialized_) {
        return;
    }

    hidScanInput();
    const u32 held = hidKeysHeld();

    circlePosition cpad{};
    hidCircleRead(&cpad);

    circlePosition cstick{};
    hidCstickRead(&cstick);

    touchPosition touch{};
    hidTouchRead(&touch);

    const std::uint64_t now_us = static_cast<std::uint64_t>(osGetTime()) * 1000ULL;
    core_.begin_frame(now_us);

    const bool dir_up = ((held & profile_.up) != 0) || (cpad.dy > profile_.circle_pad_deadzone);
    const bool dir_down =
        ((held & profile_.down) != 0) || (cpad.dy < -profile_.circle_pad_deadzone);
    const bool dir_left =
        ((held & profile_.left) != 0) || (cpad.dx < -profile_.circle_pad_deadzone);
    const bool dir_right =
        ((held & profile_.right) != 0) || (cpad.dx > profile_.circle_pad_deadzone);

    struct Mapping {
        pal::Button button;
        bool down;
    };
    const std::array<Mapping, 14> mappings = {{
        {pal::Button::Up, dir_up},
        {pal::Button::Down, dir_down},
        {pal::Button::Left, dir_left},
        {pal::Button::Right, dir_right},
        {pal::Button::A, (held & profile_.btn_a) != 0},
        {pal::Button::B, (held & profile_.btn_b) != 0},
        {pal::Button::C, (held & profile_.btn_c) != 0},
        {pal::Button::X, (held & profile_.btn_x) != 0},
        {pal::Button::Y, (held & profile_.btn_y) != 0},
        {pal::Button::Z, (held & profile_.btn_z) != 0},
        {pal::Button::L, (held & profile_.btn_l) != 0},
        {pal::Button::R, (held & profile_.btn_r) != 0},
        {pal::Button::F5, (held & profile_.btn_f5) != 0},
        {pal::Button::F8, (held & profile_.btn_f8) != 0},
    }};

    const std::uint32_t pulsed_mask = pulsed_buttons_mask_;
    pulsed_buttons_mask_ = 0;

    for (const auto& m : mappings) {
        const auto idx = static_cast<std::uint32_t>(m.button);
        const bool pulsed = (idx < input::InputCore::kMaxButtons) &&
                            ((pulsed_mask & (1u << idx)) != 0);
        const bool effective_down = m.down || pulsed;
        core_.set_button_state(m.button, effective_down);
        const std::uint32_t mapped_vk = input::button_to_default_vk(m.button);
        if (mapped_vk != 0 && effective_down) {
            core_.set_key_state(mapped_vk, true);
        }
    }

    // Optional C-Stick vertical scroll (throttled cleanly to ~10 Hz steps).
    std::int32_t scroll_v = 0;
    if (profile_.cstick_scroll_enabled) {
        if (cstick.dy > profile_.cstick_deadzone) {
            ++cstick_scroll_accum_;
            if (cstick_scroll_accum_ % 6 == 1) {
                scroll_v = 1;
            }
        } else if (cstick.dy < -profile_.cstick_deadzone) {
            ++cstick_scroll_accum_;
            if (cstick_scroll_accum_ % 6 == 1) {
                scroll_v = -1;
            }
        } else {
            cstick_scroll_accum_ = 0;
        }
    }

    const bool raw_touching = (held & KEY_TOUCH) != 0;
    const bool prev_raw_pressed = raw_touch_.pressed;
    raw_touch_.pressed = raw_touching;
    raw_touch_.triggered = raw_touching && !prev_raw_pressed;
    raw_touch_.released = !raw_touching && prev_raw_pressed;
    if (raw_touching) {
        raw_touch_.x = std::clamp<std::int32_t>(static_cast<std::int32_t>(touch.px), 0, 319);
        raw_touch_.y = std::clamp<std::int32_t>(static_cast<std::int32_t>(touch.py), 0, 239);
    }

    const bool in_blocked_hud =
        touch_block_enabled_ &&
        static_cast<std::int32_t>(touch.px) >= touch_block_x_ &&
        static_cast<std::int32_t>(touch.px) < touch_block_x_ + touch_block_w_ &&
        static_cast<std::int32_t>(touch.py) >= touch_block_y_ &&
        static_cast<std::int32_t>(touch.py) < touch_block_y_ + touch_block_h_;
    const bool touching = raw_touching && !in_blocked_hud;
    const bool right_mod = (held & profile_.right_click_mask) != 0;
    core_.touch_mouse().update(touching,
                               static_cast<std::int32_t>(touch.px),
                               static_cast<std::int32_t>(touch.py),
                               right_mod,
                               now_us,
                               scroll_v);

    const pal::PointerState ptr = core_.pointer();
    core_.set_key_state(input::vk::LButton, ptr.left_down);
    core_.set_key_state(input::vk::RButton, ptr.right_down);

    core_.end_frame();
}

bool Input3ds::press(pal::Button button) const {
    return core_.press(button);
}

bool Input3ds::trigger(pal::Button button) const {
    return core_.trigger(button);
}

bool Input3ds::repeat(pal::Button button) const {
    return core_.repeat(button);
}

int Input3ds::dir4() const {
    return core_.dir4();
}

int Input3ds::dir8() const {
    return core_.dir8();
}

bool Input3ds::pressex(std::uint32_t key_code) const {
    return core_.pressex(key_code);
}

bool Input3ds::triggerex(std::uint32_t key_code) const {
    return core_.triggerex(key_code);
}

bool Input3ds::repeatex(std::uint32_t key_code) const {
    return core_.repeatex(key_code);
}

bool Input3ds::release(pal::Button button) const {
    return core_.release(button);
}

bool Input3ds::releaseex(std::uint32_t key_code) const {
    return core_.releaseex(key_code);
}

std::uint64_t Input3ds::time_us(std::uint32_t key_code) const {
    return core_.time_us(key_code);
}

pal::PointerState Input3ds::pointer() const {
    return core_.pointer();
}

void Input3ds::set_touch_mouse_mode(pal::TouchMouseMode mode) {
    core_.touch_mouse().set_mode(mode);
}

pal::TouchMouseMode Input3ds::touch_mouse_mode() const {
    return core_.touch_mouse().mode();
}

void Input3ds::set_touch_blocked_rect(bool enabled,
                                      std::int32_t x,
                                      std::int32_t y,
                                      std::int32_t width,
                                      std::int32_t height) noexcept {
    touch_block_enabled_ = enabled;
    touch_block_x_ = x;
    touch_block_y_ = y;
    touch_block_w_ = width;
    touch_block_h_ = height;
}

void Input3ds::set_virtual_resolution(std::uint32_t width, std::uint32_t height) {
    core_.touch_mouse().set_virtual_resolution(width, height);
}

bool Input3ds::request_text_input(const std::string& prompt,
                                  const std::string& initial_text,
                                  std::size_t max_length,
                                  std::string& out_text) {
    const int clamped_len = static_cast<int>(
        std::clamp<std::size_t>((max_length > 0) ? max_length : 64, 1, 256));

    SwkbdState swkbd{};
    swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, clamped_len);
    swkbdSetFeatures(&swkbd, SWKBD_DEFAULT_QWERTY | SWKBD_ALLOW_HOME);
    swkbdSetButton(&swkbd, SWKBD_BUTTON_LEFT, "Cancel", false);
    swkbdSetButton(&swkbd, SWKBD_BUTTON_RIGHT, "OK", true);
    if (!prompt.empty()) {
        swkbdSetHintText(&swkbd, prompt.c_str());
    }
    if (!initial_text.empty()) {
        swkbdSetInitialText(&swkbd, initial_text.c_str());
    }

    // Reserve up to 4 UTF-8 bytes per code unit plus null terminator.
    std::vector<char> buf(static_cast<std::size_t>(clamped_len) * 4 + 1, '\0');
    const SwkbdButton pressed = swkbdInputText(&swkbd, buf.data(), buf.size());
    if (pressed != SWKBD_BUTTON_CONFIRM) {
        return false;
    }

    out_text.assign(buf.data());
    core_.push_text(out_text);
    return true;
}

}  // namespace pocketxp::platform3ds

#endif  // __3DS__
