// SPDX-License-Identifier: MIT
#include "pocketxp/rgss/font.hpp"

#include <utility>

namespace pocketxp::rgss {

namespace {

std::vector<std::string> initial_default_names() {
    return {"Sans"};
}

constexpr std::int32_t kInitialDefaultSize = 22;
constexpr bool kInitialDefaultBold = false;
constexpr bool kInitialDefaultItalic = false;
constexpr bool kInitialDefaultShadow = false;
constexpr bool kInitialDefaultOutline = false;

Color initial_default_color() noexcept {
    return Color(255.0, 255.0, 255.0, 255.0);
}

Color initial_default_out_color() noexcept {
    return Color(0.0, 0.0, 0.0, 128.0);
}

}  // namespace

std::vector<std::string> Font::default_name = initial_default_names();
std::int32_t Font::default_size = kInitialDefaultSize;
bool Font::default_bold = kInitialDefaultBold;
bool Font::default_italic = kInitialDefaultItalic;
bool Font::default_shadow = kInitialDefaultShadow;
bool Font::default_outline = kInitialDefaultOutline;
Color Font::default_color = initial_default_color();
Color Font::default_out_color = initial_default_out_color();

Font::Font()
    : names(default_name),
      size(default_size),
      bold(default_bold),
      italic(default_italic),
      shadow(default_shadow),
      outline(default_outline),
      color(default_color),
      out_color(default_out_color) {}

Font::Font(std::vector<std::string> font_names, std::int32_t font_size)
    : names(std::move(font_names)),
      size(font_size),
      bold(default_bold),
      italic(default_italic),
      shadow(default_shadow),
      outline(default_outline),
      color(default_color),
      out_color(default_out_color) {}

void Font::reset_defaults() {
    default_name = initial_default_names();
    default_size = kInitialDefaultSize;
    default_bold = kInitialDefaultBold;
    default_italic = kInitialDefaultItalic;
    default_shadow = kInitialDefaultShadow;
    default_outline = kInitialDefaultOutline;
    default_color = initial_default_color();
    default_out_color = initial_default_out_color();
}

bool Font::operator==(const Font& other) const noexcept {
    return names == other.names &&
           size == other.size &&
           bold == other.bold &&
           italic == other.italic &&
           shadow == other.shadow &&
           outline == other.outline &&
           color == other.color &&
           out_color == other.out_color;
}

}  // namespace pocketxp::rgss
