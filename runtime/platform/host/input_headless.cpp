// SPDX-License-Identifier: MIT
#include "input_headless.hpp"

#include <algorithm>
#include <array>

namespace pocketxp::host {
namespace {

constexpr std::array<pal::Button, 20> kAllButtons = {{
    pal::Button::Down,  pal::Button::Left,  pal::Button::Right, pal::Button::Up,
    pal::Button::A,     pal::Button::B,     pal::Button::C,     pal::Button::X,
    pal::Button::Y,     pal::Button::Z,     pal::Button::L,     pal::Button::R,
    pal::Button::Shift, pal::Button::Ctrl,  pal::Button::Alt,   pal::Button::F5,
    pal::Button::F6,    pal::Button::F7,    pal::Button::F8,    pal::Button::F9,
}};

}  // namespace

bool InputHeadless::init() {
    core_.reset();
    clock_us_ = 0;
    pending_buttons_mask_ = 0;
    pulsed_buttons_mask_ = 0;
    held_keys_.clear();
    touching_ = false;
    touch_x_ = 0;
    touch_y_ = 0;
    touch_right_mod_ = false;
    raw_touch_ = {};
    pending_scroll_v_ = 0;
    time_advanced_manually_ = false;
    text_responses_.clear();
    initialized_ = true;
    return true;
}

void InputHeadless::shutdown() {
    initialized_ = false;
    pulsed_buttons_mask_ = 0;
    raw_touch_ = {};
    core_.reset();
}

void InputHeadless::inject_button_pulse(pal::Button button) {
    const auto idx = static_cast<std::uint32_t>(button);
    if (idx < input::InputCore::kMaxButtons) {
        pulsed_buttons_mask_ |= (1u << idx);
    }
}

void InputHeadless::update() {
    if (!initialized_) {
        return;
    }
    if (!time_advanced_manually_) {
        clock_us_ += frame_step_us_;
    }
    time_advanced_manually_ = false;

    core_.begin_frame(clock_us_);

    const std::uint32_t combined_mask = pending_buttons_mask_ | pulsed_buttons_mask_;
    pulsed_buttons_mask_ = 0;

    for (pal::Button button : kAllButtons) {
        const std::uint32_t bit = 1u << static_cast<std::uint32_t>(button);
        const bool down = (combined_mask & bit) != 0;
        core_.set_button_state(button, down);
    }

    for (std::uint32_t vk_code : held_keys_) {
        core_.set_key_state(vk_code, true);
    }

    const bool prev_raw_pressed = raw_touch_.pressed;
    raw_touch_.pressed = touching_;
    raw_touch_.triggered = touching_ && !prev_raw_pressed;
    raw_touch_.released = !touching_ && prev_raw_pressed;
    if (touching_) {
        raw_touch_.x = std::clamp<std::int32_t>(touch_x_, 0, 319);
        raw_touch_.y = std::clamp<std::int32_t>(touch_y_, 0, 239);
    }

    core_.touch_mouse().update(
        touching_, touch_x_, touch_y_, touch_right_mod_, clock_us_, pending_scroll_v_);
    pending_scroll_v_ = 0;

    // Feed unified pointer buttons into VK 0x01 / 0x02 for pressex?/Win32API compatibility.
    const pal::PointerState ptr = core_.pointer();
    core_.set_key_state(input::vk::LButton, ptr.left_down);
    core_.set_key_state(input::vk::RButton, ptr.right_down);

    core_.end_frame();
}

bool InputHeadless::press(pal::Button button) const {
    return core_.press(button);
}

bool InputHeadless::trigger(pal::Button button) const {
    return core_.trigger(button);
}

bool InputHeadless::repeat(pal::Button button) const {
    return core_.repeat(button);
}

int InputHeadless::dir4() const {
    return core_.dir4();
}

int InputHeadless::dir8() const {
    return core_.dir8();
}

bool InputHeadless::pressex(std::uint32_t key_code) const {
    return core_.pressex(key_code);
}

bool InputHeadless::triggerex(std::uint32_t key_code) const {
    return core_.triggerex(key_code);
}

bool InputHeadless::repeatex(std::uint32_t key_code) const {
    return core_.repeatex(key_code);
}

bool InputHeadless::release(pal::Button button) const {
    return core_.release(button);
}

bool InputHeadless::releaseex(std::uint32_t key_code) const {
    return core_.releaseex(key_code);
}

std::uint64_t InputHeadless::time_us(std::uint32_t key_code) const {
    return core_.time_us(key_code);
}

pal::PointerState InputHeadless::pointer() const {
    return core_.pointer();
}

void InputHeadless::set_touch_mouse_mode(pal::TouchMouseMode mode) {
    core_.touch_mouse().set_mode(mode);
}

pal::TouchMouseMode InputHeadless::touch_mouse_mode() const {
    return core_.touch_mouse().mode();
}

void InputHeadless::set_virtual_resolution(std::uint32_t width, std::uint32_t height) {
    core_.touch_mouse().set_virtual_resolution(width, height);
}

bool InputHeadless::request_text_input(const std::string& /*prompt*/,
                                       const std::string& initial_text,
                                       std::size_t max_length,
                                       std::string& out_text) {
    if (text_responses_.empty()) {
        out_text = initial_text;
        return false;
    }
    PendingTextResponse resp = std::move(text_responses_.front());
    text_responses_.pop_front();
    if (!resp.accepted) {
        return false;
    }
    if (max_length > 0 && resp.text.size() > max_length) {
        resp.text.resize(max_length);
    }
    out_text = resp.text;
    core_.push_text(out_text);
    return true;
}

void InputHeadless::set_button(pal::Button button, bool down) {
    const auto idx = static_cast<std::uint32_t>(button);
    if (idx >= input::InputCore::kMaxButtons) {
        return;
    }
    const std::uint32_t bit = 1u << idx;
    if (down) {
        pending_buttons_mask_ |= bit;
    } else {
        pending_buttons_mask_ &= ~bit;
    }
}

void InputHeadless::set_key(std::uint32_t vk_code, bool down) {
    if (vk_code == 0) {
        return;
    }
    if (down) {
        held_keys_.insert(vk_code);
    } else {
        held_keys_.erase(vk_code);
    }
}

void InputHeadless::set_scancode(std::uint32_t sc, bool down) {
    const std::uint32_t vk_code = input::scancode_to_vk(sc);
    if (vk_code != 0) {
        set_key(vk_code, down);
    }
}

void InputHeadless::set_touch(bool touching,
                              std::int32_t tx,
                              std::int32_t ty,
                              bool right_modifier) {
    touching_ = touching;
    touch_x_ = tx;
    touch_y_ = ty;
    touch_right_mod_ = right_modifier;
}

void InputHeadless::set_scroll_v(std::int32_t scroll) {
    pending_scroll_v_ = scroll;
}

void InputHeadless::advance_time_us(std::uint64_t delta_us) {
    clock_us_ += delta_us;
    time_advanced_manually_ = true;
}

void InputHeadless::queue_text_response(std::string text, bool accepted) {
    text_responses_.push_back({std::move(text), accepted});
}

void InputHeadless::clear_all() {
    pending_buttons_mask_ = 0;
    held_keys_.clear();
    touching_ = false;
    touch_right_mod_ = false;
    pending_scroll_v_ = 0;
}

}  // namespace pocketxp::host
