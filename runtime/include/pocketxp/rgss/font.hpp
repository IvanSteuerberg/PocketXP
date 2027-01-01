// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "pocketxp/rgss/color.hpp"

namespace pocketxp::rgss {

// RGSS1 Font descriptor with extended shadow/outline properties and global defaults.
struct Font {
    std::vector<std::string> names;
    std::int32_t size;
    bool bold;
    bool italic;
    bool shadow;
    bool outline;
    Color color;
    Color out_color;

    static std::vector<std::string> default_name;
    static std::int32_t default_size;
    static bool default_bold;
    static bool default_italic;
    static bool default_shadow;
    static bool default_outline;
    static Color default_color;
    static Color default_out_color;

    Font();
    Font(std::vector<std::string> font_names, std::int32_t font_size);

    static void reset_defaults();

    bool operator==(const Font& other) const noexcept;
    bool operator!=(const Font& other) const noexcept { return !(*this == other); }
};

}  // namespace pocketxp::rgss
