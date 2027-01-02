// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace pocketxp::pal {

// Standard RGSS1 logical buttons.
enum class Button : std::uint16_t {
    Down = 2,
    Left = 4,
    Right = 6,
    Up = 8,
    A = 11,
    B = 12,
    C = 13,
    X = 14,
    Y = 15,
    Z = 16,
    L = 17,
    R = 18,
    Shift = 21,
    Ctrl = 22,
    Alt = 23,
    F5 = 25,
    F6 = 26,
    F7 = 27,
    F8 = 28,
    F9 = 29,
};

enum class TouchMouseMode : std::uint8_t {
    Absolute = 0,
    Relative = 1,
};

struct PointerState {
    std::int32_t x = 0;
    std::int32_t y = 0;
    bool left_down = false;
    bool right_down = false;
    std::int32_t scroll_v = 0;
    bool in_window = false;
};

// Raw bottom-screen hardware touch coordinates (320x240 on 3DS) prior to mouse scaling.
struct RawTouchState {
    bool pressed = false;
    bool triggered = false;
    bool released = false;
    std::int32_t x = 0;
    std::int32_t y = 0;
};

class IInputBackend {
public:
    virtual ~IInputBackend() = default;

    virtual bool init() = 0;
    virtual void shutdown() = 0;
    virtual void update() = 0;

    // Standard RGSS1 polling.
    virtual bool press(Button button) const = 0;
    virtual bool trigger(Button button) const = 0;
    virtual bool repeat(Button button) const = 0;
    virtual int dir4() const = 0;
    virtual int dir8() const = 0;

    // Extended polling (mkxp-z style virtual/platform key codes).
    virtual bool pressex(std::uint32_t key_code) const = 0;
    virtual bool triggerex(std::uint32_t key_code) const = 0;
    virtual bool repeatex(std::uint32_t key_code) const = 0;
    virtual bool release(Button button) const = 0;
    virtual bool releaseex(std::uint32_t key_code) const = 0;
    virtual std::uint64_t time_us(std::uint32_t key_code) const = 0;

    // Unified pointer / bottom-screen touch-mouse interface.
    virtual PointerState pointer() const = 0;
    virtual RawTouchState raw_touch() const { return {}; }
    virtual void inject_button_pulse(Button button) { (void)button; }
    virtual void set_touch_mouse_mode(TouchMouseMode mode) = 0;
    virtual TouchMouseMode touch_mouse_mode() const = 0;
    virtual void set_virtual_resolution(std::uint32_t width, std::uint32_t height) = 0;

    // On-device text entry (bridges to swkbd on 3DS).
    virtual bool request_text_input(const std::string& prompt,
                                    const std::string& initial_text,
                                    std::size_t max_length,
                                    std::string& out_text) = 0;
};

}  // namespace pocketxp::pal
