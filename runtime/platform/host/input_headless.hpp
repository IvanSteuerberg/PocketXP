// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_set>

#include "pocketxp/input/input_manager.hpp"
#include "pocketxp/pal/input.hpp"

namespace pocketxp::host {

// Deterministic scriptable headless IInputBackend for host builds and CI tests.
class InputHeadless final : public pal::IInputBackend {
public:
    InputHeadless() = default;
    ~InputHeadless() override = default;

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

    // Scriptable injection API for deterministic testing.
    void set_button(pal::Button button, bool down);
    void set_key(std::uint32_t vk_code, bool down);
    void set_scancode(std::uint32_t sc, bool down);
    void set_touch(bool touching, std::int32_t tx, std::int32_t ty, bool right_modifier = false);
    void set_scroll_v(std::int32_t scroll);
    void advance_time_us(std::uint64_t delta_us);
    void queue_text_response(std::string text, bool accepted = true);
    void clear_all();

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
    void set_repeat_config(const input::RepeatConfig& cfg) noexcept {
        core_.set_repeat_config(cfg);
    }
    input::InputCore& core() noexcept { return core_; }

private:
    struct PendingTextResponse {
        std::string text;
        bool accepted = true;
    };

    input::InputCore core_{};
    bool initialized_ = false;
    std::uint64_t clock_us_ = 0;
    std::uint64_t frame_step_us_ = 16667;  // ~60 Hz default step when clock not manually advanced

    std::uint32_t pending_buttons_mask_ = 0;
    std::uint32_t pulsed_buttons_mask_ = 0;
    std::unordered_set<std::uint32_t> held_keys_;
    bool touching_ = false;
    std::int32_t touch_x_ = 0;
    std::int32_t touch_y_ = 0;
    bool touch_right_mod_ = false;
    pal::RawTouchState raw_touch_{};
    std::int32_t pending_scroll_v_ = 0;
    bool time_advanced_manually_ = false;
    std::deque<PendingTextResponse> text_responses_;
};

}  // namespace pocketxp::host
