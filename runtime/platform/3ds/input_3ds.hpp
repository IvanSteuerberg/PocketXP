// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "pocketxp/input/control_profile.hpp"
#include "pocketxp/input/input_manager.hpp"
#include "pocketxp/pal/input.hpp"

namespace pocketxp::platform3ds {

// Latched edge-triggered PocketXP system actions produced by ControlProfile bindings.
struct PendingSystemActions {
    bool toggle_turbo = false;
    bool toggle_hud = false;
    bool toggle_stretch = false;
    bool quick_save = false;
};

// Nintendo 3DS HID + bottom touchscreen touch-to-mouse + swkbd backend.
class Input3ds final : public pal::IInputBackend {
public:
    Input3ds();
    ~Input3ds() override;

    bool init() override;
    void shutdown() override;
    void update() override;

    bool press(pal::Button button) const override;
    bool trigger(pal::Button button) const override;
    bool repeat(pal::Button button) const override;
    int dir4() const override;
    int dir8() const override;

    bool pressex(std::uint32_t key_code) const override;
    bool triggerex(std::uint32_t key_code) const override;
    bool repeatex(std::uint32_t key_code) const override;
    bool release(pal::Button button) const override;
    bool releaseex(std::uint32_t key_code) const override;
    std::uint64_t time_us(std::uint32_t key_code) const override;

    pal::PointerState pointer() const override;
    pal::RawTouchState raw_touch() const override { return raw_touch_; }
    void inject_button_pulse(pal::Button button) override;
    void set_touch_mouse_mode(pal::TouchMouseMode mode) override;
    pal::TouchMouseMode touch_mouse_mode() const override;
    void set_virtual_resolution(std::uint32_t width, std::uint32_t height) override;

    bool request_text_input(const std::string& prompt,
                            const std::string& initial_text,
                            std::size_t max_length,
                            std::string& out_text) override;

    void set_control_profile(const input::ControlProfile& profile) noexcept {
        control_profile_ = profile;
    }
    const input::ControlProfile& control_profile() const noexcept { return control_profile_; }

    PendingSystemActions consume_pending_system_actions() noexcept {
        const PendingSystemActions out = pending_sys_actions_;
        pending_sys_actions_ = {};
        return out;
    }

    // Blocks touches within a bottom-screen HUD rect from generating game mouse clicks.
    void set_touch_blocked_rect(bool enabled,
                                std::int32_t x,
                                std::int32_t y,
                                std::int32_t width,
                                std::int32_t height) noexcept;

    // mkxp-z convenience accessors.
    std::int32_t mouse_x() const noexcept { return core_.mouse_x(); }
    std::int32_t mouse_y() const noexcept { return core_.mouse_y(); }
    std::int32_t scroll_v() const noexcept { return core_.scroll_v(); }
    bool mouse_in_window() const noexcept { return core_.mouse_in_window(); }
    void set_text_input(bool enabled) noexcept { core_.set_text_input(enabled); }
    bool text_input() const noexcept { return core_.text_input(); }
    std::string gets() { return core_.gets(); }
    void set_clipboard(std::string text) { core_.set_clipboard(std::move(text)); }
    const std::string& clipboard() const noexcept { return core_.clipboard(); }

private:
    input::InputCore core_{};
    input::ControlProfile control_profile_{};
    PendingSystemActions pending_sys_actions_{};
    std::uint32_t prev_phys_held_mask_ = 0;
    pal::RawTouchState raw_touch_{};
    std::uint32_t pulsed_buttons_mask_ = 0;
    bool touch_block_enabled_ = false;
    std::int32_t touch_block_x_ = 0;
    std::int32_t touch_block_y_ = 0;
    std::int32_t touch_block_w_ = 0;
    std::int32_t touch_block_h_ = 0;
    bool initialized_ = false;
    std::uint64_t cstick_scroll_accum_ = 0;
};

}  // namespace pocketxp::platform3ds
