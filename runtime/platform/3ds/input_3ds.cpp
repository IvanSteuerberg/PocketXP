// SPDX-License-Identifier: MIT
#include "input_3ds.hpp"

#ifdef __3DS__

#include <3ds.h>

#include <algorithm>
#include <array>
#include <vector>

namespace pocketxp::platform3ds {

namespace {

constexpr std::array<pal::Button, 17> kAllRgssButtons = {{
    pal::Button::Up,
    pal::Button::Down,
    pal::Button::Left,
    pal::Button::Right,
    pal::Button::A,
    pal::Button::B,
    pal::Button::C,
    pal::Button::X,
    pal::Button::Y,
    pal::Button::Z,
    pal::Button::L,
    pal::Button::R,
    pal::Button::F5,
    pal::Button::F6,
    pal::Button::F7,
    pal::Button::F8,
    pal::Button::F9,
}};

std::uint32_t build_physical_mask(u32 held,
                                  const circlePosition& cpad,
                                  const circlePosition& cstick,
                                  std::int16_t cpad_dz,
                                  std::int16_t cstick_dz) noexcept {
    using input::PhysicalInput;
    using input::physical_bit;
    std::uint32_t mask = 0;
    if (held & KEY_A) mask |= physical_bit(PhysicalInput::A);
    if (held & KEY_B) mask |= physical_bit(PhysicalInput::B);
    if (held & KEY_X) mask |= physical_bit(PhysicalInput::X);
    if (held & KEY_Y) mask |= physical_bit(PhysicalInput::Y);
    if (held & KEY_L) mask |= physical_bit(PhysicalInput::L);
    if (held & KEY_R) mask |= physical_bit(PhysicalInput::R);
    if (held & KEY_ZL) mask |= physical_bit(PhysicalInput::ZL);
    if (held & KEY_ZR) mask |= physical_bit(PhysicalInput::ZR);
    if (held & KEY_DUP) mask |= physical_bit(PhysicalInput::DUp);
    if (held & KEY_DDOWN) mask |= physical_bit(PhysicalInput::DDown);
    if (held & KEY_DLEFT) mask |= physical_bit(PhysicalInput::DLeft);
    if (held & KEY_DRIGHT) mask |= physical_bit(PhysicalInput::DRight);
    if (held & KEY_START) mask |= physical_bit(PhysicalInput::Start);
    if (held & KEY_SELECT) mask |= physical_bit(PhysicalInput::Select);

    if (cpad.dy > cpad_dz) mask |= physical_bit(PhysicalInput::CPadUp);
    if (cpad.dy < -cpad_dz) mask |= physical_bit(PhysicalInput::CPadDown);
    if (cpad.dx < -cpad_dz) mask |= physical_bit(PhysicalInput::CPadLeft);
    if (cpad.dx > cpad_dz) mask |= physical_bit(PhysicalInput::CPadRight);

    if (cstick.dy > cstick_dz) mask |= physical_bit(PhysicalInput::CStickUp);
    if (cstick.dy < -cstick_dz) mask |= physical_bit(PhysicalInput::CStickDown);
    if (cstick.dx < -cstick_dz) mask |= physical_bit(PhysicalInput::CStickLeft);
    if (cstick.dx > cstick_dz) mask |= physical_bit(PhysicalInput::CStickRight);
    return mask;
}

}  // namespace

Input3ds::Input3ds()
    : control_profile_(input::ControlProfile::from_preset(input::ControlPreset::Standard)) {}

Input3ds::~Input3ds() {
    shutdown();
}

bool Input3ds::init() {
    if (initialized_) {
        return true;
    }
    core_.reset();
    raw_touch_ = {};
    pending_sys_actions_ = {};
    prev_phys_held_mask_ = 0;
    pulsed_buttons_mask_ = 0;
    cstick_scroll_accum_ = 0;
    initialized_ = true;
    return true;
}

void Input3ds::shutdown() {
    initialized_ = false;
    raw_touch_ = {};
    pending_sys_actions_ = {};
    prev_phys_held_mask_ = 0;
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

    const std::uint32_t phys_held = build_physical_mask(
        held, cpad, cstick, control_profile_.circle_pad_deadzone, control_profile_.cstick_deadzone);
    const std::uint32_t phys_down = phys_held & ~prev_phys_held_mask_;
    prev_phys_held_mask_ = phys_held;

    const input::EvaluatedControls eval =
        input::evaluate_physical_controls(control_profile_, phys_held, phys_down);

    if (eval.toggle_turbo_triggered) pending_sys_actions_.toggle_turbo = true;
    if (eval.toggle_hud_triggered) pending_sys_actions_.toggle_hud = true;
    if (eval.toggle_stretch_triggered) pending_sys_actions_.toggle_stretch = true;
    if (eval.quick_save_triggered) pending_sys_actions_.quick_save = true;

    const std::uint32_t pulsed_mask = pulsed_buttons_mask_;
    pulsed_buttons_mask_ = 0;

    for (pal::Button btn : kAllRgssButtons) {
        const auto idx = static_cast<std::uint32_t>(btn);
        const bool pulsed = (idx < input::InputCore::kMaxButtons) &&
                            ((pulsed_mask & (1u << idx)) != 0);
        const bool effective_down = eval.button_down(btn) || pulsed;
        core_.set_button_state(btn, effective_down);
        const std::uint32_t mapped_vk = input::button_to_default_vk(btn);
        if (mapped_vk != 0 && effective_down) {
            core_.set_key_state(mapped_vk, true);
        }
    }

    // Optional C-Stick / action vertical scroll (throttled cleanly to ~10 Hz steps).
    std::int32_t scroll_v = 0;
    if (eval.scroll_v_dir != 0) {
        ++cstick_scroll_accum_;
        if (cstick_scroll_accum_ % 6 == 1) {
            scroll_v = eval.scroll_v_dir;
        }
    } else {
        cstick_scroll_accum_ = 0;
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
    core_.touch_mouse().update(touching,
                               static_cast<std::int32_t>(touch.px),
                               static_cast<std::int32_t>(touch.py),
                               eval.right_click_held,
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
