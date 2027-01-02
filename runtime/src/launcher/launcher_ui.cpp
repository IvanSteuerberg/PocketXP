// SPDX-License-Identifier: MIT
#include "pocketxp/launcher/launcher_ui.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "pocketxp/version.hpp"

namespace pocketxp::launcher {
namespace {

constexpr std::uint32_t kColBg        = 0x0E1525FFU;
constexpr std::uint32_t kColHeader    = 0x111E36FFU;
constexpr std::uint32_t kColCard      = 0x18243EFFU;
constexpr std::uint32_t kColCardAlt   = 0x141F36FFU;
constexpr std::uint32_t kColBorder    = 0x2A3D66FFU;
constexpr std::uint32_t kColCyan      = 0x38BDF8FFU;
constexpr std::uint32_t kColCyanBg    = 0x163A59FFU;
constexpr std::uint32_t kColGreen     = 0x34D399FFU;
constexpr std::uint32_t kColGreenBg   = 0x114232FFU;
constexpr std::uint32_t kColViolet    = 0xA78BFAFFU;
constexpr std::uint32_t kColVioletBg  = 0x2E1F54FFU;
constexpr std::uint32_t kColAmber     = 0xFBBF24FFU;
constexpr std::uint32_t kColAmberBg   = 0x4A3310FFU;
constexpr std::uint32_t kColRed       = 0xEF4444FFU;
constexpr std::uint32_t kColRedBg     = 0x5C1A24FFU;
constexpr std::uint32_t kColBtnBg     = 0x1E2F52FFU;
constexpr std::uint32_t kColBtnBorder = 0x4A6FA5FFU;
constexpr std::uint32_t kColWhite     = 0xF8FAFCFFU;
constexpr std::uint32_t kColDim       = 0x94A3B8FFU;

std::array<std::uint8_t, 7> lookup_glyph_5x7(char c) noexcept {
    const char up = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    switch (up) {
        case '0': return {{0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}};
        case '1': return {{0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}};
        case '2': return {{0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}};
        case '3': return {{0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}};
        case '4': return {{0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}};
        case '5': return {{0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}};
        case '6': return {{0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}};
        case '7': return {{0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}};
        case '8': return {{0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}};
        case '9': return {{0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}};
        case 'A': return {{0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}};
        case 'B': return {{0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}};
        case 'C': return {{0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}};
        case 'D': return {{0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}};
        case 'E': return {{0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}};
        case 'F': return {{0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}};
        case 'G': return {{0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}};
        case 'H': return {{0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}};
        case 'I': return {{0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}};
        case 'J': return {{0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C}};
        case 'K': return {{0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}};
        case 'L': return {{0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}};
        case 'M': return {{0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}};
        case 'N': return {{0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}};
        case 'O': return {{0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}};
        case 'P': return {{0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}};
        case 'Q': return {{0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}};
        case 'R': return {{0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}};
        case 'S': return {{0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}};
        case 'T': return {{0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}};
        case 'U': return {{0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}};
        case 'V': return {{0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}};
        case 'W': return {{0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}};
        case 'X': return {{0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}};
        case 'Y': return {{0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}};
        case 'Z': return {{0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}};
        case '.': return {{0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}};
        case ',': return {{0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08}};
        case ':': return {{0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00}};
        case '-': return {{0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}};
        case '_': return {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F}};
        case '/': return {{0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}};
        case '+': return {{0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}};
        case '=': return {{0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00}};
        case '|': return {{0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}};
        case '%': return {{0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03}};
        case '(': return {{0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}};
        case ')': return {{0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}};
        case '[': return {{0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E}};
        case ']': return {{0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E}};
        case '>': return {{0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08}};
        case '<': return {{0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02}};
        case '!': return {{0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}};
        case '?': return {{0x0E, 0x11, 0x01, 0x06, 0x04, 0x00, 0x04}};
        case '\'': return {{0x04, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00}};
        case ' ': return {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
        default:  return {{0x00, 0x00, 0x0E, 0x0E, 0x0E, 0x00, 0x00}};
    }
}

void format_pill_colors(GameFormat fmt,
                        std::uint32_t& bg,
                        std::uint32_t& border,
                        std::uint32_t& fg) noexcept {
    switch (fmt) {
        case GameFormat::Pxp:
            bg = kColCyanBg;
            border = kColCyan;
            fg = kColCyan;
            break;
        case GameFormat::Rgssad:
            bg = kColVioletBg;
            border = kColViolet;
            fg = kColViolet;
            break;
        case GameFormat::Directory:
            bg = kColGreenBg;
            border = kColGreen;
            fg = kColGreen;
            break;
    }
}

std::string truncate_str(const std::string& s, std::size_t max_chars) {
    if (s.size() <= max_chars) return s;
    if (max_chars <= 3) return s.substr(0, max_chars);
    return s.substr(0, max_chars - 2) + "..";
}

}  // namespace

void LauncherUiState::clamp_selection(std::size_t entry_count) noexcept {
    if (entry_count == 0) {
        selected = 0;
        scroll_offset = 0;
        return;
    }
    if (selected >= entry_count) {
        selected = entry_count - 1;
    }
    const std::size_t vis = launcher_layout::kVisibleRows;
    if (selected < scroll_offset) {
        scroll_offset = selected;
    } else if (selected >= scroll_offset + vis) {
        scroll_offset = selected - vis + 1;
    }
    if (entry_count <= vis) {
        scroll_offset = 0;
    } else if (scroll_offset + vis > entry_count) {
        scroll_offset = entry_count - vis;
    }
}

bool LauncherUiState::move_selection(int delta, std::size_t entry_count) noexcept {
    if (entry_count == 0 || delta == 0) return false;
    const std::size_t prev = selected;
    if (delta < 0) {
        const std::size_t step = static_cast<std::size_t>(-delta);
        selected = (selected > step) ? (selected - step) : 0;
    } else {
        const std::size_t step = static_cast<std::size_t>(delta);
        selected = std::min(entry_count - 1, selected + step);
    }
    clamp_selection(entry_count);
    return selected != prev;
}

LauncherAction handle_launcher_touch(int tx,
                                     int ty,
                                     LauncherUiState& state,
                                     std::size_t entry_count,
                                     bool* selection_changed) noexcept {
    if (selection_changed) *selection_changed = false;
    state.clamp_selection(entry_count);

    // Bottom 5-button action bar.
    if (launcher_layout::kBtnLaunch.contains(tx, ty)) {
        return entry_count > 0 ? LauncherAction::LaunchSelected : LauncherAction::None;
    }
    if (launcher_layout::kBtnBackups.contains(tx, ty)) {
        return entry_count > 0 ? LauncherAction::OpenBackups : LauncherAction::None;
    }
    if (launcher_layout::kBtnControls.contains(tx, ty)) {
        return LauncherAction::CycleControls;
    }
    if (launcher_layout::kBtnUpdates.contains(tx, ty)) {
        return LauncherAction::OpenUpdates;
    }
    if (launcher_layout::kBtnExit.contains(tx, ty)) {
        return LauncherAction::Exit;
    }

    if (entry_count == 0) {
        return LauncherAction::None;
    }

    // Scroll strip buttons.
    if (launcher_layout::kScrollUp.contains(tx, ty)) {
        if (state.move_selection(-1, entry_count) && selection_changed) {
            *selection_changed = true;
        }
        return LauncherAction::None;
    }
    if (launcher_layout::kScrollDown.contains(tx, ty)) {
        if (state.move_selection(+1, entry_count) && selection_changed) {
            *selection_changed = true;
        }
        return LauncherAction::None;
    }

    // Touchable game list rows.
    const int list_bottom =
        launcher_layout::kListY +
        static_cast<int>(launcher_layout::kVisibleRows) * launcher_layout::kRowH;
    if (tx >= launcher_layout::kListX &&
        tx < (launcher_layout::kListX + launcher_layout::kListW) &&
        ty >= launcher_layout::kListY && ty < list_bottom) {
        const std::size_t row =
            static_cast<std::size_t>((ty - launcher_layout::kListY) / launcher_layout::kRowH);
        const std::size_t idx = state.scroll_offset + row;
        if (idx < entry_count) {
            if (idx == state.selected) {
                return LauncherAction::LaunchSelected;
            }
            state.selected = idx;
            state.clamp_selection(entry_count);
            if (selection_changed) *selection_changed = true;
        }
    }

    return LauncherAction::None;
}

LauncherRenderer::LauncherRenderer()
    : top_pixels_(static_cast<std::size_t>(launcher_layout::kTopW) * launcher_layout::kTopH * 4U,
                  0),
      bot_pixels_(static_cast<std::size_t>(launcher_layout::kBotW) * launcher_layout::kBotH * 4U,
                  0) {}

void LauncherRenderer::fill_rect(
    const Surface& s, int x, int y, int w, int h, std::uint32_t rgba) noexcept {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(s.w, x + w);
    const int y1 = std::min(s.h, y + h);
    if (x0 >= x1 || y0 >= y1) return;
    const std::uint8_t r = static_cast<std::uint8_t>((rgba >> 24U) & 0xFFU);
    const std::uint8_t g = static_cast<std::uint8_t>((rgba >> 16U) & 0xFFU);
    const std::uint8_t b = static_cast<std::uint8_t>((rgba >> 8U) & 0xFFU);
    const std::uint8_t a = static_cast<std::uint8_t>(rgba & 0xFFU);
    for (int py = y0; py < y1; ++py) {
        std::uint8_t* row =
            s.rgba + (static_cast<std::size_t>(py) * static_cast<std::size_t>(s.w) +
                      static_cast<std::size_t>(x0)) *
                         4U;
        for (int px = x0; px < x1; ++px) {
            row[0] = r;
            row[1] = g;
            row[2] = b;
            row[3] = a;
            row += 4;
        }
    }
}

void LauncherRenderer::draw_box(const Surface& s,
                                int x,
                                int y,
                                int w,
                                int h,
                                std::uint32_t bg,
                                std::uint32_t border) noexcept {
    fill_rect(s, x, y, w, h, bg);
    fill_rect(s, x, y, w, 1, border);
    fill_rect(s, x, y + h - 1, w, 1, border);
    fill_rect(s, x, y, 1, h, border);
    fill_rect(s, x + w - 1, y, 1, h, border);
}

void LauncherRenderer::draw_text(const Surface& s,
                                 int x,
                                 int y,
                                 const char* text,
                                 int scale,
                                 std::uint32_t rgba,
                                 int max_width) noexcept {
    if (!text || scale <= 0) return;
    int cx = x;
    const int limit_x = (max_width > 0) ? std::min(s.w, x + max_width) : s.w;
    for (const char* p = text; *p; ++p) {
        if (cx + 5 * scale > limit_x) break;
        const auto rows = lookup_glyph_5x7(*p);
        for (int row = 0; row < 7; ++row) {
            const std::uint8_t bits = rows[static_cast<std::size_t>(row)];
            for (int col = 0; col < 5; ++col) {
                if ((bits >> (4 - col)) & 1U) {
                    fill_rect(s, cx + col * scale, y + row * scale, scale, scale, rgba);
                }
            }
        }
        cx += 6 * scale;
    }
}

void LauncherRenderer::draw_button(const Surface& s,
                                   const LauncherRect& r,
                                   const char* label,
                                   std::uint32_t bg,
                                   std::uint32_t border,
                                   std::uint32_t fg) noexcept {
    draw_box(s, r.x, r.y, r.w, r.h, bg, border);
    const int text_w = static_cast<int>(std::strlen(label)) * 6 - 1;
    const int tx = r.x + std::max(2, (r.w - text_w) / 2);
    const int ty = r.y + std::max(2, (r.h - 7) / 2);
    draw_text(s, tx, ty, label, 1, fg, r.w - 4);
}

void LauncherRenderer::blit_thumbnail(
    const Surface& s, const ThumbnailImage& thumb, int dx, int dy, int dw, int dh) noexcept {
    if (!thumb.valid() || dw <= 0 || dh <= 0) return;
    for (int y = 0; y < dh; ++y) {
        const int py = dy + y;
        if (py < 0 || py >= s.h) continue;
        const std::uint32_t sy =
            static_cast<std::uint32_t>((static_cast<std::uint64_t>(y) * thumb.height) /
                                       static_cast<std::uint64_t>(dh));
        const std::uint8_t* src_row =
            thumb.rgba.data() + static_cast<std::size_t>(sy) * thumb.width * 4U;
        std::uint8_t* dst_row =
            s.rgba + static_cast<std::size_t>(py) * static_cast<std::size_t>(s.w) * 4U;
        for (int x = 0; x < dw; ++x) {
            const int px = dx + x;
            if (px < 0 || px >= s.w) continue;
            const std::uint32_t sx =
                static_cast<std::uint32_t>((static_cast<std::uint64_t>(x) * thumb.width) /
                                           static_cast<std::uint64_t>(dw));
            const std::uint8_t* src_px = src_row + static_cast<std::size_t>(sx) * 4U;
            std::uint8_t* dst_px = dst_row + static_cast<std::size_t>(px) * 4U;
            dst_px[0] = src_px[0];
            dst_px[1] = src_px[1];
            dst_px[2] = src_px[2];
            dst_px[3] = 255;
        }
    }
}

void LauncherRenderer::draw_top_header(const Surface& top, const LauncherUiState& state) noexcept {
    fill_rect(top, 0, 0, top.w, 24, kColHeader);
    fill_rect(top, 0, 22, top.w, 2, kColCyan);

    char title[48];
    std::snprintf(title, sizeof(title), "POCKETXP %s", pocketxp::kVersionString);
    draw_text(top, 10, 8, title, 1, kColWhite);

    draw_text(top, 128, 8, state.model_short ? state.model_short : "3DS", 1, kColGreen);

    // Linear / SD free summary.
    char mem_buf[40];
    if (state.sd_free_bytes > 0) {
        const double sd_gb = static_cast<double>(state.sd_free_bytes) / (1024.0 * 1024.0 * 1024.0);
        std::snprintf(mem_buf, sizeof(mem_buf), "SD %.1fG", sd_gb);
    } else {
        const double lin_mb = static_cast<double>(state.linear_free_bytes) / (1024.0 * 1024.0);
        std::snprintf(mem_buf, sizeof(mem_buf), "RAM %.0fM", lin_mb);
    }
    draw_text(top, 174, 8, mem_buf, 1, kColDim);

    // Live clock.
    draw_text(top, 266, 8, state.clock_time.c_str(), 1, kColWhite);

    // Mini 5-bar battery icon (right side of top header).
    const int bx = 336;
    const int by = 6;
    const std::uint32_t bat_col =
        !state.battery.available
            ? kColDim
            : (state.battery.charging
                   ? kColCyan
                   : (state.battery.level >= 3 ? kColGreen
                                               : (state.battery.level == 2 ? kColAmber : kColRed)));
    draw_box(top, bx, by, 32, 12, kColBg, state.battery.charging ? kColCyan : kColBorder);
    fill_rect(top, bx + 32, by + 3, 3, 6, state.battery.charging ? kColCyan : kColBorder);
    if (state.battery.available) {
        for (int seg = 0; seg < 5; ++seg) {
            if (seg < static_cast<int>(state.battery.level)) {
                fill_rect(top, bx + 3 + seg * 5, by + 3, 4, 6, bat_col);
            }
        }
        if (state.battery.charging) {
            draw_text(top, bx + 38, 8, "+", 1, kColCyan);
        }
    } else {
        draw_text(top, bx + 5, 8, "N/A", 1, kColDim);
    }
}

void LauncherRenderer::render_library(const std::vector<LauncherEntry>& entries,
                                      const LauncherUiState& state) {
    Surface top{top_pixels_.data(), launcher_layout::kTopW, launcher_layout::kTopH};
    Surface bot{bot_pixels_.data(), launcher_layout::kBotW, launcher_layout::kBotH};

    // ===================== TOP SCREEN (400x240) =====================
    fill_rect(top, 0, 0, top.w, top.h, kColBg);
    draw_top_header(top, state);

    int content_y = 30;
    if (!state.has_dspfirm) {
        draw_box(top, 12, 28, top.w - 24, 16, kColAmberBg, kColAmber);
        draw_text(top, 20, 32, "AUD OFF (NO DSPFIRM) - DUMP /3DS/DSPFIRM.CDC", 1, kColAmber);
        content_y = 48;
    }

    if (entries.empty()) {
        draw_box(top, 18, content_y + 10, top.w - 36, 136, kColCard, kColBorder);
        draw_text(top, 36, content_y + 28, "NO GAMES FOUND", 2, kColCyan);
        draw_text(top, 36, content_y + 58, "COPY .PXP / .RGSSAD / GAME FOLDERS TO:", 1, kColWhite);
        draw_text(top, 36, content_y + 74, "SDMC:/3DS/POCKETXP/GAMES/", 1, kColGreen);
        draw_text(top, 36, content_y + 98, "OPTIONAL CUSTOM COVERS (PNG):", 1, kColDim);
        draw_text(top, 36, content_y + 112, "SDMC:/3DS/POCKETXP/COVERS/<SLUG>.PNG", 1, kColCyan);
    } else {
        const std::size_t sel = std::min(state.selected, entries.size() - 1);
        const LauncherEntry& cur = entries[sel];

        // Centerpiece showcase card.
        const int card_h = state.has_dspfirm ? 136 : 122;
        draw_box(top, 12, content_y, top.w - 24, card_h, kColCard, kColCyan);

        // Cover / Icon frame on left.
        const int thumb_w = 96;
        const int thumb_h = 72;
        const int thumb_x = 24;
        const int thumb_y = content_y + (card_h - thumb_h) / 2;
        draw_box(top, thumb_x - 2, thumb_y - 2, thumb_w + 4, thumb_h + 4, kColBg, kColCyan);
        if (cur.thumbnail.valid()) {
            blit_thumbnail(top, cur.thumbnail, thumb_x, thumb_y, thumb_w, thumb_h);
        }

        // Metadata column on right.
        const int mx = thumb_x + thumb_w + 16;
        const int mw = top.w - 24 - mx;
        const std::string title_line = truncate_str(cur.display_title, 18);
        draw_text(top, mx, content_y + 14, title_line.c_str(), 2, kColWhite, mw);

        // Format pill + size + index counter.
        std::uint32_t pill_bg = kColCyanBg;
        std::uint32_t pill_bdr = kColCyan;
        std::uint32_t pill_fg = kColCyan;
        format_pill_colors(cur.format, pill_bg, pill_bdr, pill_fg);
        const char* pill_lbl = format_pill_label(cur.format);
        const int pill_w = static_cast<int>(std::strlen(pill_lbl)) * 6 + 12;
        draw_box(top, mx, content_y + 42, pill_w, 16, pill_bg, pill_bdr);
        draw_text(top, mx + 6, content_y + 46, pill_lbl, 1, pill_fg);

        const std::string sz = format_size_short(cur.size_bytes, cur.format == GameFormat::Directory);
        draw_text(top, mx + pill_w + 10, content_y + 46, sz.c_str(), 1, kColWhite);

        char idx_buf[24];
        std::snprintf(idx_buf, sizeof(idx_buf), "%u / %u",
                      static_cast<unsigned>(sel + 1),
                      static_cast<unsigned>(entries.size()));
        draw_text(top, top.w - 72, content_y + 46, idx_buf, 1, kColDim);

        char slug_buf[48];
        std::snprintf(slug_buf, sizeof(slug_buf), "ID: %.28s", cur.slug.c_str());
        draw_text(top, mx, content_y + 68, slug_buf, 1, kColDim, mw);

        char save_buf[64];
        std::snprintf(save_buf, sizeof(save_buf), "SAVES: %u   BACKUPS: %u",
                      static_cast<unsigned>(cur.save_count),
                      static_cast<unsigned>(cur.backup_count));
        draw_text(top, mx, content_y + 84, save_buf, 1,
                  cur.backup_count > 0 ? kColGreen : kColDim, mw);

        if (card_h >= 128) {
            draw_text(top, mx, content_y + 104, "A: LAUNCH   X: BACKUPS   L: CTRL", 1, kColCyan, mw);
        }

        // Bottom horizontal carousel strip (up to 5 cards).
        const int strip_y = 178;
        const int strip_h = 54;
        fill_rect(top, 0, strip_y - 4, top.w, 1, kColBorder);

        const std::size_t max_cards = 5;
        std::size_t start = 0;
        if (entries.size() > max_cards) {
            if (sel >= 2) {
                start = std::min(sel - 2, entries.size() - max_cards);
            }
        }
        const std::size_t count = std::min(max_cards, entries.size() - start);
        const int card_w = 72;
        const int gap = 6;
        const int total_w = static_cast<int>(count) * card_w + static_cast<int>(count - 1) * gap;
        const int start_x = (top.w - total_w) / 2;

        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t idx = start + i;
            const bool active = (idx == sel);
            const int cx = start_x + static_cast<int>(i) * (card_w + gap);
            draw_box(top,
                     cx,
                     strip_y,
                     card_w,
                     strip_h,
                     active ? kColCyanBg : kColCardAlt,
                     active ? kColCyan : kColBorder);
            if (entries[idx].thumbnail.valid()) {
                blit_thumbnail(top, entries[idx].thumbnail, cx + 12, strip_y + 4, 48, 34);
            }
            const std::string mini = truncate_str(entries[idx].display_title, 10);
            draw_text(top, cx + 5, strip_y + 42, mini.c_str(), 1, active ? kColWhite : kColDim,
                      card_w - 10);
        }
    }

    // ===================== BOTTOM SCREEN (320x240) =====================
    fill_rect(bot, 0, 0, bot.w, bot.h, kColBg);
    fill_rect(bot, 0, 0, bot.w, 20, kColHeader);
    fill_rect(bot, 0, 19, bot.w, 1, kColCyan);

    char lib_hdr[40];
    std::snprintf(lib_hdr, sizeof(lib_hdr), "LIBRARY (%u)", static_cast<unsigned>(entries.size()));
    draw_text(bot, 8, 6, lib_hdr, 1, kColWhite);

    char ctrl_hdr[36];
    std::snprintf(ctrl_hdr, sizeof(ctrl_hdr), "CTRL: %s",
                  input::control_preset_label(state.control_preset));
    draw_text(bot, 174, 6, ctrl_hdr, 1, kColAmber, 140);

    // Scrollable game list.
    if (entries.empty()) {
        draw_box(bot, 8, 28, bot.w - 16, 152, kColCard, kColBorder);
        draw_text(bot, 20, 74, "PLACE GAMES IN /3DS/POCKETXP/GAMES/", 1, kColDim);
        draw_text(bot, 20, 94, "USE BUTTONS BELOW FOR UPDATES/CTRL", 1, kColCyan);
    } else {
        const std::size_t vis_end =
            std::min(entries.size(), state.scroll_offset + launcher_layout::kVisibleRows);
        for (std::size_t i = state.scroll_offset; i < vis_end; ++i) {
            const int row = static_cast<int>(i - state.scroll_offset);
            const int ry = launcher_layout::kListY + row * launcher_layout::kRowH;
            const bool active = (i == state.selected);
            draw_box(bot,
                     launcher_layout::kListX,
                     ry,
                     launcher_layout::kListW,
                     launcher_layout::kRowH - 2,
                     active ? kColCyanBg : kColCard,
                     active ? kColCyan : kColBorder);

            // Mini 32x23 thumbnail.
            if (entries[i].thumbnail.valid()) {
                blit_thumbnail(bot, entries[i].thumbnail, launcher_layout::kListX + 4, ry + 3, 32,
                               23);
            }

            // Title & metadata.
            const std::string row_title = truncate_str(entries[i].display_title, 28);
            draw_text(bot,
                      launcher_layout::kListX + 42,
                      ry + 5,
                      row_title.c_str(),
                      1,
                      active ? kColWhite : kColDim,
                      196);

            const std::string row_sz =
                format_size_short(entries[i].size_bytes, entries[i].format == GameFormat::Directory);
            char row_sub[64];
            std::snprintf(row_sub, sizeof(row_sub), "%s  %s  BAK:%u",
                          format_pill_label(entries[i].format),
                          row_sz.c_str(),
                          static_cast<unsigned>(entries[i].backup_count));
            draw_text(bot,
                      launcher_layout::kListX + 42,
                      ry + 17,
                      row_sub,
                      1,
                      active ? kColCyan : kColDim,
                      240);
        }

        // Vertical scrollbar on right edge.
        const int sb_x = 310;
        const int sb_y = launcher_layout::kListY;
        const int sb_h = static_cast<int>(launcher_layout::kVisibleRows) * launcher_layout::kRowH - 2;
        fill_rect(bot, sb_x, sb_y, 6, sb_h, kColHeader);
        if (entries.size() > launcher_layout::kVisibleRows) {
            const int thumb_h = std::max(
                18, static_cast<int>((static_cast<std::uint64_t>(sb_h) *
                                      launcher_layout::kVisibleRows) /
                                     entries.size()));
            const std::size_t max_scroll = entries.size() - launcher_layout::kVisibleRows;
            const int thumb_y =
                sb_y + static_cast<int>((static_cast<std::uint64_t>(sb_h - thumb_h) *
                                         state.scroll_offset) /
                                        std::max<std::size_t>(1, max_scroll));
            fill_rect(bot, sb_x, thumb_y, 6, thumb_h, kColCyan);
        } else {
            fill_rect(bot, sb_x, sb_y, 6, sb_h, kColBorder);
        }
    }

    // Status / hint bar.
    fill_rect(bot, 0, 184, bot.w, 16, kColHeader);
    if (!state.status_banner.empty()) {
        draw_text(bot, 8, 188, truncate_str(state.status_banner, 50).c_str(), 1, kColGreen);
    } else {
        draw_text(bot, 8, 188, "TAP SELECTED ROW OR PRESS A TO LAUNCH", 1, kColDim);
    }

    // 5-button touch action bar.
    const bool has_games = !entries.empty();
    draw_button(bot, launcher_layout::kBtnLaunch, "LAUNCH",
                has_games ? kColGreenBg : kColCardAlt,
                has_games ? kColGreen : kColBorder,
                has_games ? kColWhite : kColDim);
    draw_button(bot, launcher_layout::kBtnBackups, "BACKUPS",
                has_games ? kColBtnBg : kColCardAlt,
                has_games ? kColBtnBorder : kColBorder,
                has_games ? kColWhite : kColDim);
    draw_button(bot, launcher_layout::kBtnControls, "CTRL",
                kColBtnBg, kColAmber, kColAmber);
    draw_button(bot, launcher_layout::kBtnUpdates, "UPDATES",
                kColBtnBg, kColCyan, kColWhite);
    draw_button(bot, launcher_layout::kBtnExit, "EXIT",
                kColRedBg, kColRed, kColWhite);
}

void LauncherRenderer::render_backups(const LauncherEntry& game,
                                      const std::vector<vfs::SaveBackupEntry>& backups,
                                      std::size_t selected,
                                      bool confirming,
                                      const std::string& status_msg,
                                      const LauncherUiState& state) {
    Surface top{top_pixels_.data(), launcher_layout::kTopW, launcher_layout::kTopH};
    Surface bot{bot_pixels_.data(), launcher_layout::kBotW, launcher_layout::kBotH};

    fill_rect(top, 0, 0, top.w, top.h, kColBg);
    draw_top_header(top, state);
    draw_box(top, 14, 34, top.w - 28, 192, kColCard, kColCyan);
    draw_text(top, 26, 46, "SAVE BACKUP MANAGER", 2, kColCyan);
    draw_text(top, 26, 70, truncate_str(game.display_title, 44).c_str(), 1, kColWhite);

    if (confirming && selected < backups.size()) {
        const auto& item = backups[selected];
        draw_box(top, 24, 92, top.w - 48, 118, kColAmberBg, kColAmber);
        draw_text(top, 36, 102, "CONFIRM ATOMIC RESTORE?", 1, kColAmber);
        draw_text(top, 36, 120, ("BACKUP: " + truncate_str(item.filename, 36)).c_str(), 1, kColWhite);
        draw_text(top, 36, 134, ("TARGET: " + truncate_str(item.primary_name, 36)).c_str(), 1, kColCyan);
        draw_text(top, 36, 152, "CURRENT SAVE IS STASHED AS .PRE_RESTORE.BAK", 1, kColGreen);
        draw_text(top, 36, 178, "[A] CONFIRM RESTORE      [B] CANCEL", 1, kColWhite);
    } else if (backups.empty()) {
        draw_text(top, 26, 108, "NO SAVE FILES OR BACKUPS FOUND FOR THIS GAME.", 1, kColDim);
        draw_text(top, 26, 128, "SAVES ARE AUTOMATICALLY BACKED UP (.BAK1..3)", 1, kColWhite);
        draw_text(top, 26, 144, "WHENEVER A GAME WRITES TO ITS SAVE FOLDER.", 1, kColWhite);
    } else if (selected < backups.size()) {
        const auto& item = backups[selected];
        draw_text(top, 26, 98, ("FILE : " + truncate_str(item.filename, 44)).c_str(), 1, kColWhite);
        draw_text(top, 26, 114,
                  ("SIZE : " + vfs::SaveBackupManager::format_size(item.size_bytes)).c_str(), 1,
                  kColCyan);
        draw_text(top, 26, 130,
                  ("DATE : " + vfs::SaveBackupManager::format_timestamp(item.mtime_epoch)).c_str(),
                  1, kColDim);
        draw_text(top, 26, 156,
                  item.is_backup ? "PRESS A TO RESTORE THIS BACKUP REVERSIBLY."
                                 : "THIS IS THE LIVE SAVE. PICK A .BAK ENTRY.",
                  1, item.is_backup ? kColGreen : kColAmber);
    }
    if (!status_msg.empty()) {
        draw_text(top, 26, 204, truncate_str(status_msg, 56).c_str(), 1, kColGreen);
    }

    // Bottom screen: scrollable backup list + action buttons.
    fill_rect(bot, 0, 0, bot.w, bot.h, kColBg);
    fill_rect(bot, 0, 0, bot.w, 20, kColHeader);
    fill_rect(bot, 0, 19, bot.w, 1, kColCyan);
    draw_text(bot, 8, 6, "UP/DOWN: SELECT  A: RESTORE  B: BACK", 1, kColWhite);

    if (backups.empty()) {
        draw_box(bot, 8, 30, bot.w - 16, 160, kColCard, kColBorder);
        draw_text(bot, 22, 98, "PRESS B TO RETURN TO LAUNCHER", 1, kColDim);
    } else {
        const std::size_t max_rows = 6;
        const std::size_t start = (selected >= max_rows) ? (selected - max_rows + 1) : 0;
        const std::size_t end = std::min(backups.size(), start + max_rows);
        for (std::size_t i = start; i < end; ++i) {
            const auto& e = backups[i];
            const int ry = 26 + static_cast<int>(i - start) * 28;
            const bool active = (i == selected);
            draw_box(bot, 6, ry, bot.w - 12, 26, active ? kColCyanBg : kColCard,
                     active ? kColCyan : kColBorder);
            const char* tag = "[LIVE]";
            std::uint32_t tag_col = kColDim;
            if (e.is_pre_restore) {
                tag = "[UNDO]";
                tag_col = kColAmber;
            } else if (e.backup_slot == 1) {
                tag = "[BAK1]";
                tag_col = kColGreen;
            } else if (e.backup_slot == 2) {
                tag = "[BAK2]";
                tag_col = kColCyan;
            } else if (e.backup_slot == 3) {
                tag = "[BAK3]";
                tag_col = kColViolet;
            }
            draw_text(bot, 12, ry + 9, tag, 1, tag_col);
            draw_text(bot, 56, ry + 9, truncate_str(e.primary_name, 22).c_str(), 1, kColWhite);
            draw_text(bot, 232, ry + 9,
                      vfs::SaveBackupManager::format_size(e.size_bytes).c_str(), 1, kColDim);
        }
    }

    draw_button(bot, {6, 204, 150, 32}, confirming ? "CONFIRM (A)" : "RESTORE (A)",
                kColGreenBg, kColGreen, kColWhite);
    draw_button(bot, {164, 204, 150, 32}, confirming ? "CANCEL (B)" : "BACK (B)",
                kColBtnBg, kColBtnBorder, kColWhite);
}

void LauncherRenderer::render_updater(const std::string& current_ver,
                                      const std::string& latest_ver,
                                      const std::string& target_path,
                                      const std::vector<std::string>& lines,
                                      bool can_install,
                                      bool busy,
                                      const LauncherUiState& state) {
    Surface top{top_pixels_.data(), launcher_layout::kTopW, launcher_layout::kTopH};
    Surface bot{bot_pixels_.data(), launcher_layout::kBotW, launcher_layout::kBotH};

    fill_rect(top, 0, 0, top.w, top.h, kColBg);
    draw_top_header(top, state);
    draw_box(top, 14, 34, top.w - 28, 192, kColCard, kColCyan);
    draw_text(top, 26, 46, "WI-FI RELEASE UPDATER", 2, kColCyan);
    draw_text(top, 26, 74, ("CURRENT : V" + current_ver).c_str(), 1, kColWhite);
    draw_text(top, 26, 88, ("LATEST  : " + latest_ver).c_str(), 1,
              can_install ? kColGreen : kColCyan);
    draw_text(top, 26, 104, ("TARGET  : " + truncate_str(target_path, 42)).c_str(), 1, kColDim);

    int ly = 126;
    const std::size_t start = (lines.size() > 6) ? (lines.size() - 6) : 0;
    for (std::size_t i = start; i < lines.size(); ++i) {
        draw_text(top, 26, ly, truncate_str(lines[i], 56).c_str(), 1, kColWhite);
        ly += 14;
    }

    fill_rect(bot, 0, 0, bot.w, bot.h, kColBg);
    fill_rect(bot, 0, 0, bot.w, 20, kColHeader);
    fill_rect(bot, 0, 19, bot.w, 1, kColCyan);
    draw_text(bot, 8, 6, "GITHUB RELEASES + SHA-256 VERIFICATION", 1, kColWhite);

    draw_box(bot, 8, 30, bot.w - 16, 158, kColCard, kColBorder);
    if (busy) {
        draw_text(bot, 22, 92, "CONTACTING GITHUB RELEASES...", 1, kColCyan);
        draw_text(bot, 22, 110, "PLEASE WAIT", 1, kColDim);
    } else if (can_install) {
        draw_text(bot, 22, 74, "NEW POCKETXP RELEASE AVAILABLE!", 1, kColGreen);
        draw_text(bot, 22, 94, "VERIFIES SHA256SUMS.TXT BEFORE", 1, kColWhite);
        draw_text(bot, 22, 108, "ATOMICALLY SWAPPING POCKETXP.3DSX.", 1, kColWhite);
        draw_text(bot, 22, 134, "PRESS A TO INSTALL OR B TO CANCEL.", 1, kColCyan);
    } else {
        draw_text(bot, 22, 86, "TIP: YOU CAN ALSO UPDATE VIA", 1, kColDim);
        draw_text(bot, 22, 102, "UNIVERSAL-UPDATER (POCKETXP.UNISTORE).", 1, kColCyan);
        draw_text(bot, 22, 128, "PRESS B TO RETURN TO LAUNCHER.", 1, kColWhite);
    }

    draw_button(bot, {6, 204, 150, 32}, "INSTALL (A)",
                (can_install && !busy) ? kColGreenBg : kColCardAlt,
                (can_install && !busy) ? kColGreen : kColBorder,
                (can_install && !busy) ? kColWhite : kColDim);
    draw_button(bot, {164, 204, 150, 32}, "BACK (B)",
                kColBtnBg, kColBtnBorder, kColWhite);
}

}  // namespace pocketxp::launcher
