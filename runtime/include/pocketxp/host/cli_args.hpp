// SPDX-License-Identifier: MIT
#pragma once

#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "pocketxp/pal/input.hpp"

namespace pocketxp::host {

struct PressEvent {
    std::uint64_t start_frame = 0;
    std::uint64_t end_frame = 0;
    pocketxp::pal::Button button = pocketxp::pal::Button::C;
    bool valid = false;
};

struct TextEvent {
    std::uint64_t frame = 0;
    std::string text;
    bool valid = false;
};

inline std::string upper_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return s;
}

inline bool parse_button_name(const std::string& name, pocketxp::pal::Button& out) {
    using pocketxp::pal::Button;
    const std::string u = upper_ascii(name);
    if (u == "DOWN") { out = Button::Down; return true; }
    if (u == "LEFT") { out = Button::Left; return true; }
    if (u == "RIGHT") { out = Button::Right; return true; }
    if (u == "UP") { out = Button::Up; return true; }
    if (u == "A") { out = Button::A; return true; }
    if (u == "B" || u == "BACK" || u == "CANCEL") { out = Button::B; return true; }
    if (u == "C" || u == "ACTION" || u == "USE") { out = Button::C; return true; }
    if (u == "X") { out = Button::X; return true; }
    if (u == "Y") { out = Button::Y; return true; }
    if (u == "Z") { out = Button::Z; return true; }
    if (u == "L") { out = Button::L; return true; }
    if (u == "R") { out = Button::R; return true; }
    if (u == "SHIFT") { out = Button::Shift; return true; }
    if (u == "CTRL") { out = Button::Ctrl; return true; }
    if (u == "ALT") { out = Button::Alt; return true; }
    if (u == "F5") { out = Button::F5; return true; }
    if (u == "F6") { out = Button::F6; return true; }
    if (u == "F7") { out = Button::F7; return true; }
    if (u == "F8") { out = Button::F8; return true; }
    if (u == "F9") { out = Button::F9; return true; }
    return false;
}

inline bool parse_u64_strict(const std::string& s, std::uint64_t& out) {
    if (s.empty()) {
        return false;
    }
    for (char ch : s) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            return false;
        }
    }
    errno = 0;
    char* endp = nullptr;
    const unsigned long long val = std::strtoull(s.c_str(), &endp, 10);
    if (errno != 0 || !endp || *endp != '\0') {
        return false;
    }
    out = static_cast<std::uint64_t>(val);
    return true;
}

// Parses either "frame:btn" (single frame) or "start-end:btn" (inclusive hold range).
inline bool parse_press_spec(const std::string& spec, PressEvent& out) {
    const std::size_t colon = spec.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= spec.size()) {
        return false;
    }
    const std::string frame_part = spec.substr(0, colon);
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    const std::size_t dash = frame_part.find('-');
    if (dash != std::string::npos) {
        if (dash == 0 || dash + 1 >= frame_part.size() ||
            frame_part.find('-', dash + 1) != std::string::npos) {
            return false;
        }
        if (!parse_u64_strict(frame_part.substr(0, dash), start) ||
            !parse_u64_strict(frame_part.substr(dash + 1), end) ||
            start > end) {
            return false;
        }
    } else {
        if (!parse_u64_strict(frame_part, start)) {
            return false;
        }
        end = start;
    }
    pocketxp::pal::Button btn = pocketxp::pal::Button::C;
    if (!parse_button_name(spec.substr(colon + 1), btn)) {
        return false;
    }
    out.start_frame = start;
    out.end_frame = end;
    out.button = btn;
    out.valid = true;
    return true;
}

// Parses "frame:text" (text may be non-empty and contain colons).
inline bool parse_text_spec(const std::string& spec, TextEvent& out) {
    const std::size_t colon = spec.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= spec.size()) {
        return false;
    }
    std::uint64_t frame = 0;
    if (!parse_u64_strict(spec.substr(0, colon), frame)) {
        return false;
    }
    out.frame = frame;
    out.text = spec.substr(colon + 1);
    out.valid = true;
    return true;
}

}  // namespace pocketxp::host
