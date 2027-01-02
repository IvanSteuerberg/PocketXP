// SPDX-License-Identifier: MIT
#include "pocketxp/rgss/scene.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace pocketxp::rgss {
namespace {

constexpr double kPi = 3.14159265358979323846;

inline std::uint8_t clamp_opacity(std::int32_t v) noexcept {
    if (v <= 0) return 0;
    if (v >= 255) return 255;
    return static_cast<std::uint8_t>(v);
}

inline std::array<float, 4> color_to_norm(const Color& c) noexcept {
    return {static_cast<float>(c.red() / 255.0), static_cast<float>(c.green() / 255.0),
            static_cast<float>(c.blue() / 255.0), static_cast<float>(c.alpha() / 255.0)};
}

inline std::array<float, 4> tone_to_norm(const Tone& t) noexcept {
    return {static_cast<float>(t.red() / 255.0), static_cast<float>(t.green() / 255.0),
            static_cast<float>(t.blue() / 255.0), static_cast<float>(t.gray() / 255.0)};
}

inline std::array<float, 4> combine_colors(const std::array<float, 4>& base,
                                           const std::array<float, 4>& over) noexcept {
    const float ab = std::clamp(base[3], 0.0f, 1.0f);
    const float ao = std::clamp(over[3], 0.0f, 1.0f);
    const float out_a = ao + ab * (1.0f - ao);
    if (out_a <= 0.0001f) {
        return {0.0f, 0.0f, 0.0f, 0.0f};
    }
    const float wb = ab * (1.0f - ao);
    return {
        (base[0] * wb + over[0] * ao) / out_a,
        (base[1] * wb + over[1] * ao) / out_a,
        (base[2] * wb + over[2] * ao) / out_a,
        out_a,
    };
}

inline std::array<float, 4> combine_tones(const std::array<float, 4>& a,
                                          const std::array<float, 4>& b) noexcept {
    return {
        std::clamp(a[0] + b[0], -1.0f, 1.0f),
        std::clamp(a[1] + b[1], -1.0f, 1.0f),
        std::clamp(a[2] + b[2], -1.0f, 1.0f),
        std::clamp(1.0f - (1.0f - a[3]) * (1.0f - b[3]), 0.0f, 1.0f),
    };
}

inline float pos_mod_f(float a, float b) noexcept {
    if (b <= 0.0f) return 0.0f;
    const float m = std::fmod(a, b);
    return m < 0.0f ? (m + b) : m;
}

std::uint64_t monotonic_ns() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

// Standard 48-pattern autotile quarter-tile table (sub-tile indices inside a 6x8 grid of 16x16).
// Corner order: [0]=top-left, [1]=top-right, [2]=bottom-left, [3]=bottom-right.
// Values are encoded as (sub_x + sub_y * 6) within one 96x128 (6x8 sub-tile) autotile frame.
// Layout of a 96x128 RGSS1 autotile sheet (in 16x16 units):
//   row 0: [0..1] preview, [2..3] blank, [4]=TL-in, [5]=TR-in
//   row 1: [6..7] preview, [8..9] blank, [10]=BL-in, [11]=BR-in
//   row 2: [12]=TL-out, [13]=T-edge, [14]=T-edge2, [15]=T-edge3, [16]=T-edge4, [17]=TR-out
//   row 3: [18]=L-edge, [19]=mid, [20]=mid, [21]=mid, [22]=mid, [23]=R-edge
//   ...
//   row 7: [42]=BL-out, [43]=B-edge, ..., [47]=BR-out
constexpr std::uint8_t st(std::uint8_t x, std::uint8_t y) noexcept {
    return static_cast<std::uint8_t>(y * 6U + x);
}

// Clean-room derivation of standard 48 autotile quarter-tile corner selections.
constexpr std::array<std::array<std::uint8_t, 4>, 48> kAutotileQuads = {{
    // 0: full interior
    {st(2, 4), st(3, 4), st(2, 5), st(3, 5)},
    // 1..15: interior with combinations of inner corners (TL=1, TR=2, BR=4, BL=8)
    {st(4, 0), st(3, 4), st(2, 5), st(3, 5)},
    {st(2, 4), st(5, 0), st(2, 5), st(3, 5)},
    {st(4, 0), st(5, 0), st(2, 5), st(3, 5)},
    {st(2, 4), st(3, 4), st(2, 5), st(5, 1)},
    {st(4, 0), st(3, 4), st(2, 5), st(5, 1)},
    {st(2, 4), st(5, 0), st(2, 5), st(5, 1)},
    {st(4, 0), st(5, 0), st(2, 5), st(5, 1)},
    {st(2, 4), st(3, 4), st(4, 1), st(3, 5)},
    {st(4, 0), st(3, 4), st(4, 1), st(3, 5)},
    {st(2, 4), st(5, 0), st(4, 1), st(3, 5)},
    {st(4, 0), st(5, 0), st(4, 1), st(3, 5)},
    {st(2, 4), st(3, 4), st(4, 1), st(5, 1)},
    {st(4, 0), st(3, 4), st(4, 1), st(5, 1)},
    {st(2, 4), st(5, 0), st(4, 1), st(5, 1)},
    {st(4, 0), st(5, 0), st(4, 1), st(5, 1)},
    // 16..19: left edge
    {st(0, 4), st(3, 4), st(0, 5), st(3, 5)},
    {st(0, 4), st(5, 0), st(0, 5), st(3, 5)},
    {st(0, 4), st(3, 4), st(0, 5), st(5, 1)},
    {st(0, 4), st(5, 0), st(0, 5), st(5, 1)},
    // 20..23: top edge
    {st(2, 2), st(3, 2), st(2, 5), st(3, 5)},
    {st(2, 2), st(3, 2), st(2, 5), st(5, 1)},
    {st(2, 2), st(3, 2), st(4, 1), st(3, 5)},
    {st(2, 2), st(3, 2), st(4, 1), st(5, 1)},
    // 24..27: right edge
    {st(2, 4), st(5, 4), st(2, 5), st(5, 5)},
    {st(2, 4), st(5, 4), st(4, 1), st(5, 5)},
    {st(4, 0), st(5, 4), st(2, 5), st(5, 5)},
    {st(4, 0), st(5, 4), st(4, 1), st(5, 5)},
    // 28..31: bottom edge
    {st(2, 4), st(3, 4), st(2, 7), st(3, 7)},
    {st(4, 0), st(3, 4), st(2, 7), st(3, 7)},
    {st(2, 4), st(5, 0), st(2, 7), st(3, 7)},
    {st(4, 0), st(5, 0), st(2, 7), st(3, 7)},
    // 32..33: vertical corridor (L+R), horizontal corridor (T+B)
    {st(0, 4), st(5, 4), st(0, 5), st(5, 5)},
    {st(2, 2), st(3, 2), st(2, 7), st(3, 7)},
    // 34..35: top-left corner
    {st(0, 2), st(1, 2), st(0, 3), st(3, 5)},
    {st(0, 2), st(1, 2), st(0, 3), st(5, 1)},
    // 36..37: top-right corner
    {st(4, 2), st(5, 2), st(2, 5), st(5, 3)},
    {st(4, 2), st(5, 2), st(4, 1), st(5, 3)},
    // 38..39: bottom-right corner
    {st(2, 4), st(5, 6), st(4, 7), st(5, 7)},
    {st(4, 0), st(5, 6), st(4, 7), st(5, 7)},
    // 40..41: bottom-left corner
    {st(0, 6), st(3, 4), st(0, 7), st(1, 7)},
    {st(0, 6), st(5, 0), st(0, 7), st(1, 7)},
    // 42..45: dead-end caps (T, R, B, L)
    {st(0, 2), st(5, 2), st(0, 3), st(5, 3)},
    {st(4, 2), st(5, 2), st(4, 7), st(5, 7)},
    {st(0, 6), st(5, 6), st(0, 7), st(5, 7)},
    {st(0, 2), st(1, 2), st(0, 7), st(1, 7)},
    // 46..47: isolated single tile
    {st(0, 2), st(5, 2), st(0, 7), st(5, 7)},
    {st(0, 0), st(1, 0), st(0, 1), st(1, 1)},
}};

pal::ViewportRect intersect_clips(const pal::ViewportRect& a, const pal::ViewportRect& b) noexcept {
    const std::int32_t x0 = std::max(a.x, b.x);
    const std::int32_t y0 = std::max(a.y, b.y);
    const std::int32_t x1 = std::min(a.x + a.width, b.x + b.width);
    const std::int32_t y1 = std::min(a.y + a.height, b.y + b.height);
    if (x1 <= x0 || y1 <= y0) {
        return pal::ViewportRect{0, 0, 0, 0};
    }
    return pal::ViewportRect{x0, y0, x1 - x0, y1 - y0};
}

void push_bitmap_quad(Bitmap* bmp,
                      const Rect& src,
                      float dst_x,
                      float dst_y,
                      float dst_w,
                      float dst_h,
                      std::uint8_t opacity,
                      std::int32_t sort_z,
                      std::uint8_t sort_rank,
                      std::uint64_t order,
                      const pal::ViewportRect& clip_rect,
                      bool use_scissor,
                      const std::array<float, 4>& color,
                      const std::array<float, 4>& tone,
                      GraphicsContext& ctx,
                      std::vector<Drawable::RenderItem>& out) {
    if (!bmp || bmp->disposed() || opacity == 0 || src.is_empty() || dst_w <= 0.0f ||
        dst_h <= 0.0f) {
        return;
    }
    auto& cmds = ctx.quad_scratch();
    cmds.clear();
    bmp->emit_paged_quads(src, dst_x, dst_y, 0.0f, 0.0f, dst_w / src.width, dst_h / src.height,
                          0.0f, false, opacity, pal::BlendType::Normal, color, tone, sort_z,
                          ctx.backend(), cmds);
    for (auto& cmd : cmds) {
        Drawable::RenderItem item;
        item.sort_z = sort_z;
        item.sort_rank = sort_rank;
        item.order = order;
        item.clip_rect = clip_rect;
        item.use_scissor = use_scissor;
        item.cmd = cmd;
        out.push_back(item);
    }
}

void emit_tiled_or_stretched(Bitmap* bmp,
                             const Rect& src,
                             float dst_x,
                             float dst_y,
                             float dst_w,
                             float dst_h,
                             bool stretch,
                             std::uint8_t opacity,
                             std::int32_t sort_z,
                             std::uint64_t order,
                             const pal::ViewportRect& clip_rect,
                             bool use_scissor,
                             const std::array<float, 4>& color,
                             const std::array<float, 4>& tone,
                             GraphicsContext& ctx,
                             std::vector<Drawable::RenderItem>& out) {
    if (stretch || src.is_empty()) {
        push_bitmap_quad(bmp, src, dst_x, dst_y, dst_w, dst_h, opacity, sort_z, 1, order, clip_rect,
                         use_scissor, color, tone, ctx, out);
        return;
    }
    for (float ty = 0.0f; ty < dst_h; ty += src.height) {
        const float ch = std::min<float>(static_cast<float>(src.height), dst_h - ty);
        for (float tx = 0.0f; tx < dst_w; tx += src.width) {
            const float cw = std::min<float>(static_cast<float>(src.width), dst_w - tx);
            const Rect sub(src.x, src.y, static_cast<std::int32_t>(std::ceil(cw)),
                           static_cast<std::int32_t>(std::ceil(ch)));
            push_bitmap_quad(bmp, sub, dst_x + tx, dst_y + ty, cw, ch, opacity, sort_z, 1, order,
                             clip_rect, use_scissor, color, tone, ctx, out);
        }
    }
}

}  // namespace

// ============================================================================
// FlashState
// ============================================================================

void FlashState::trigger(const Color* c, std::int32_t frames) noexcept {
    if (frames <= 0) {
        clear();
        return;
    }
    duration = frames;
    elapsed = 0;
    active = true;
    if (!c) {
        hide_target = true;
        color = Color(0, 0, 0, 0);
    } else {
        hide_target = false;
        color = *c;
    }
}

void FlashState::clear() noexcept {
    color = Color(0, 0, 0, 0);
    duration = 0;
    elapsed = 0;
    active = false;
    hide_target = false;
}

void FlashState::step() noexcept {
    if (!active) return;
    ++elapsed;
    if (elapsed >= duration) {
        clear();
    }
}

std::array<float, 4> FlashState::current_overlay() const noexcept {
    if (!active || hide_target || duration <= 0) {
        return {0.0f, 0.0f, 0.0f, 0.0f};
    }
    const float t = std::clamp(1.0f - static_cast<float>(elapsed) / duration, 0.0f, 1.0f);
    return {static_cast<float>(color.red() / 255.0), static_cast<float>(color.green() / 255.0),
            static_cast<float>(color.blue() / 255.0), static_cast<float>((color.alpha() / 255.0) * t)};
}

// ============================================================================
// Drawable
// ============================================================================

Drawable::Drawable(GraphicsContext* ctx, Viewport* vp) : ctx_(ctx), viewport_(vp) {
    if (ctx_) {
        ctx_->register_drawable(this);
    }
}

Drawable::~Drawable() { detach_from_context(); }

void Drawable::detach_from_context() noexcept {
    if (ctx_) {
        ctx_->unregister_drawable(this);
        ctx_ = nullptr;
    }
}

void Drawable::dispose() noexcept {
    disposed_ = true;
    visible_ = false;
    detach_from_context();
}

// ============================================================================
// Viewport
// ============================================================================

Viewport::Viewport(GraphicsContext* ctx, const Rect& rect) : ctx_(ctx), rect_(rect) {
    if (ctx_) {
        ctx_->register_viewport(this);
    }
}

Viewport::Viewport(GraphicsContext* ctx,
                   std::int32_t x,
                   std::int32_t y,
                   std::int32_t w,
                   std::int32_t h)
    : Viewport(ctx, Rect(x, y, w, h)) {}

Viewport::~Viewport() { dispose(); }

void Viewport::dispose() noexcept {
    if (!disposed_) {
        disposed_ = true;
        visible_ = false;
        if (ctx_) {
            ctx_->unregister_viewport(this);
            ctx_ = nullptr;
        }
    }
}

std::array<float, 4> Viewport::effective_color() const noexcept {
    return combine_colors(color_to_norm(color_), flash_.current_overlay());
}

std::array<float, 4> Viewport::effective_tone() const noexcept { return tone_to_norm(tone_); }

// ============================================================================
// Sprite
// ============================================================================

Sprite::Sprite(GraphicsContext* ctx, Viewport* vp) : Drawable(ctx, vp) {}

void Sprite::set_bitmap(Bitmap* bmp) noexcept {
    if (bitmap_ == bmp) {
        return;
    }
    bitmap_ = bmp;
    if (bitmap_ && !bitmap_->disposed()) {
        src_rect_ = bitmap_->rect();
    } else {
        src_rect_.empty();
    }
}

void Sprite::set_opacity(std::int32_t o) noexcept { opacity_ = clamp_opacity(o); }

void Sprite::set_pattern_opacity(std::int32_t o) noexcept { pattern_opacity_ = clamp_opacity(o); }

void Sprite::update() {
    flash_.step();
    if (wave_amp_ != 0.0f) {
        wave_phase_ = std::fmod(wave_phase_ + wave_speed_ / 60.0f, 360.0f);
        if (wave_phase_ < 0.0f) wave_phase_ += 360.0f;
    }
}

void Sprite::collect_draw_commands(GraphicsContext& ctx,
                                   std::int32_t vp_ox,
                                   std::int32_t vp_oy,
                                   const pal::ViewportRect& clip_rect,
                                   bool use_scissor,
                                   const std::array<float, 4>& vp_color,
                                   const std::array<float, 4>& vp_tone,
                                   std::vector<RenderItem>& out) {
    if (disposed_ || !visible_ || !bitmap_ || bitmap_->disposed() || opacity_ == 0 ||
        src_rect_.is_empty() || (flash_.active && flash_.hide_target)) {
        return;
    }

    const std::array<float, 4> combined_color =
        combine_colors(combine_colors(color_to_norm(color_), flash_.current_overlay()), vp_color);
    const std::array<float, 4> combined_tone = combine_tones(tone_to_norm(tone_), vp_tone);
    const float anchor_x = x_ - static_cast<float>(vp_ox);
    const float anchor_y = y_ - static_cast<float>(vp_oy);

    auto emit_strip = [&](const Rect& r, float local_oy_shift, float dx_shift,
                          std::uint8_t strip_opacity) {
        if (r.is_empty() || strip_opacity == 0) return;
        auto& cmds = ctx.quad_scratch();
        cmds.clear();
        bitmap_->emit_paged_quads(r, anchor_x + dx_shift, anchor_y, ox_, oy_ - local_oy_shift,
                                  zoom_x_, zoom_y_, angle_deg_, mirror_, strip_opacity, blend_type_,
                                  combined_color, combined_tone, z_, ctx.backend(), cmds);
        for (auto& cmd : cmds) {
            RenderItem item;
            item.sort_z = z_;
            item.sort_rank = 1;
            item.order = creation_order_;
            item.clip_rect = clip_rect;
            item.use_scissor = use_scissor;
            item.cmd = cmd;
            out.push_back(item);
        }
    };

    const std::int32_t bush = std::clamp<std::int32_t>(bush_depth_, 0, src_rect_.height);
    const std::int32_t top_h = src_rect_.height - bush;
    const std::uint8_t bush_op =
        static_cast<std::uint8_t>((static_cast<std::uint32_t>(opacity_) * bush_opacity_) / 255U);

    if (wave_amp_ != 0.0f && wave_length_ > 0.0f) {
        const std::int32_t strip_h = std::max<std::int32_t>(2, src_rect_.height / 48);
        const float phase_rad = wave_phase_ * static_cast<float>(kPi / 180.0);
        std::int32_t sy = 0;
        while (sy < src_rect_.height) {
            std::int32_t h = std::min(strip_h, src_rect_.height - sy);
            // Split cleanly at the bush_depth seam so bush opacity never bleeds above top_h.
            if (bush > 0 && sy < top_h && sy + h > top_h) {
                h = top_h - sy;
            }
            const float mid_y = static_cast<float>(sy) + h * 0.5f;
            const float wave_dx =
                wave_amp_ * std::sin(2.0f * static_cast<float>(kPi) * mid_y / wave_length_ + phase_rad);
            const std::uint8_t op = (sy >= top_h) ? bush_op : opacity_;
            emit_strip(Rect(src_rect_.x, src_rect_.y + sy, src_rect_.width, h),
                       static_cast<float>(sy), wave_dx, op);
            sy += h;
        }
    } else if (bush > 0) {
        if (top_h > 0) {
            emit_strip(Rect(src_rect_.x, src_rect_.y, src_rect_.width, top_h), 0.0f, 0.0f, opacity_);
        }
        emit_strip(Rect(src_rect_.x, src_rect_.y + top_h, src_rect_.width, bush),
                   static_cast<float>(top_h), 0.0f, bush_op);
    } else {
        emit_strip(src_rect_, 0.0f, 0.0f, opacity_);
    }

    // Axis-aligned scissor clipping cannot mask rotated or sine-wave sprites without
    // bleeding into corners; skip pattern overlay in those transform modes.
    if (!pattern_ || pattern_->disposed() || pattern_opacity_ == 0 || pattern_->width() <= 0 ||
        pattern_->height() <= 0 || zoom_x_ == 0.0f || zoom_y_ == 0.0f || angle_deg_ != 0.0f ||
        (wave_amp_ != 0.0f && wave_length_ > 0.0f)) {
        return;
    }

    const std::uint8_t pat_op = static_cast<std::uint8_t>(
        (static_cast<std::uint32_t>(opacity_) * pattern_opacity_) / 255U);
    if (pat_op == 0) {
        return;
    }

    const float lx0 = -ox_ * zoom_x_;
    const float ly0 = -oy_ * zoom_y_;
    const float lx1 = (static_cast<float>(src_rect_.width) - ox_) * zoom_x_;
    const float ly1 = (static_cast<float>(src_rect_.height) - oy_) * zoom_y_;
    const float dst_left = anchor_x + std::min(lx0, lx1);
    const float dst_top = anchor_y + std::min(ly0, ly1);
    const float dst_right = anchor_x + std::max(lx0, lx1);
    const float dst_bottom = anchor_y + std::max(ly0, ly1);
    const float dst_w = dst_right - dst_left;
    const float dst_h = dst_bottom - dst_top;
    if (dst_w <= 0.0f || dst_h <= 0.0f) {
        return;
    }

    const std::int32_t sx0 = static_cast<std::int32_t>(std::floor(dst_left));
    const std::int32_t sy0 = static_cast<std::int32_t>(std::floor(dst_top));
    const std::int32_t sx1 = static_cast<std::int32_t>(std::ceil(dst_right));
    const std::int32_t sy1 = static_cast<std::int32_t>(std::ceil(dst_bottom));
    const pal::ViewportRect sprite_clip =
        intersect_clips(clip_rect, pal::ViewportRect{sx0, sy0, sx1 - sx0, sy1 - sy0});
    if (sprite_clip.width <= 0 || sprite_clip.height <= 0) {
        return;
    }

    const Rect pat_src = pattern_->rect();
    auto& pat_cmds = ctx.quad_scratch();
    auto push_pat_quad = [&](float dx, float dy, float zx, float zy) {
        pat_cmds.clear();
        pattern_->emit_paged_quads(pat_src, dx, dy, 0.0f, 0.0f, zx, zy, 0.0f, false, pat_op,
                                   pattern_blend_type_, vp_color, vp_tone, z_, ctx.backend(),
                                   pat_cmds);
        for (auto& cmd : pat_cmds) {
            RenderItem item;
            // Same (sort_z, sort_rank, order) emitted right after the sprite quads so
            // stable_sort keeps the pattern immediately above this sprite without
            // bleeding over later sibling sprites at the same z.
            item.sort_z = z_;
            item.sort_rank = 1;
            item.order = creation_order_;
            item.clip_rect = sprite_clip;
            item.use_scissor = true;
            item.cmd = cmd;
            out.push_back(item);
        }
    };

    if (!pattern_tile_) {
        push_pat_quad(dst_left, dst_top, dst_w / static_cast<float>(pattern_->width()),
                      dst_h / static_cast<float>(pattern_->height()));
        return;
    }

    if (pattern_zoom_x_ <= 0.0f || pattern_zoom_y_ <= 0.0f) {
        return;
    }
    const float tile_w = static_cast<float>(pattern_->width()) * pattern_zoom_x_;
    const float tile_h = static_cast<float>(pattern_->height()) * pattern_zoom_y_;
    if (tile_w < 4.0f || tile_h < 4.0f) {
        return;
    }

    const float off_x = pos_mod_f(static_cast<float>(pattern_scroll_x_) * pattern_zoom_x_, tile_w);
    const float off_y = pos_mod_f(static_cast<float>(pattern_scroll_y_) * pattern_zoom_y_, tile_h);
    float start_x = dst_left - off_x;
    float start_y = dst_top - off_y;
    const float clip_left = static_cast<float>(sprite_clip.x);
    const float clip_top = static_cast<float>(sprite_clip.y);
    const float clip_right = static_cast<float>(sprite_clip.x + sprite_clip.width);
    const float clip_bottom = static_cast<float>(sprite_clip.y + sprite_clip.height);
    if (start_x + tile_w <= clip_left) {
        start_x += std::floor((clip_left - start_x) / tile_w) * tile_w;
    }
    if (start_y + tile_h <= clip_top) {
        start_y += std::floor((clip_top - start_y) / tile_h) * tile_h;
    }

    for (float dy = start_y; dy < clip_bottom; dy += tile_h) {
        for (float dx = start_x; dx < clip_right; dx += tile_w) {
            push_pat_quad(dx, dy, pattern_zoom_x_, pattern_zoom_y_);
        }
    }
}

// ============================================================================
// Plane
// ============================================================================

Plane::Plane(GraphicsContext* ctx, Viewport* vp) : Drawable(ctx, vp) {}

void Plane::set_opacity(std::int32_t o) noexcept { opacity_ = clamp_opacity(o); }

void Plane::collect_draw_commands(GraphicsContext& ctx,
                                  std::int32_t vp_ox,
                                  std::int32_t vp_oy,
                                  const pal::ViewportRect& clip_rect,
                                  bool use_scissor,
                                  const std::array<float, 4>& vp_color,
                                  const std::array<float, 4>& vp_tone,
                                  std::vector<RenderItem>& out) {
    if (disposed_ || !visible_ || !bitmap_ || bitmap_->disposed() || opacity_ == 0 ||
        zoom_x_ <= 0.0f || zoom_y_ <= 0.0f) {
        return;
    }
    const float tile_w = static_cast<float>(bitmap_->width()) * zoom_x_;
    const float tile_h = static_cast<float>(bitmap_->height()) * zoom_y_;
    if (tile_w <= 0.5f || tile_h <= 0.5f) return;

    // Screen-space origin of tile (0,0) is (-(vp_ox + ox_), -(vp_oy + oy_)) since
    // vp_ox already includes `-viewport.rect.x`. Align the first tile <= clip_rect.
    const float start_x = static_cast<float>(clip_rect.x) -
                          pos_mod_f(static_cast<float>(clip_rect.x + ox_ + vp_ox), tile_w);
    const float start_y = static_cast<float>(clip_rect.y) -
                          pos_mod_f(static_cast<float>(clip_rect.y + oy_ + vp_oy), tile_h);
    const float clip_right = static_cast<float>(clip_rect.x + clip_rect.width);
    const float clip_bottom = static_cast<float>(clip_rect.y + clip_rect.height);

    const std::array<float, 4> combined_color = combine_colors(color_to_norm(color_), vp_color);
    const std::array<float, 4> combined_tone = combine_tones(tone_to_norm(tone_), vp_tone);
    const Rect full_src = bitmap_->rect();

    auto& cmds = ctx.quad_scratch();
    for (float dy = start_y; dy < clip_bottom; dy += tile_h) {
        for (float dx = start_x; dx < clip_right; dx += tile_w) {
            cmds.clear();
            bitmap_->emit_paged_quads(full_src, dx, dy,
                                      0.0f, 0.0f, zoom_x_, zoom_y_, 0.0f, false, opacity_,
                                      blend_type_, combined_color, combined_tone, z_, ctx.backend(),
                                      cmds);
            for (auto& cmd : cmds) {
                RenderItem item;
                item.sort_z = z_;
                item.sort_rank = 1;
                item.order = creation_order_;
                item.clip_rect = clip_rect;
                item.use_scissor = use_scissor;
                item.cmd = cmd;
                out.push_back(item);
            }
        }
    }
}

// ============================================================================
// Tilemap
// ============================================================================

Tilemap::Tilemap(GraphicsContext* ctx, Viewport* vp) : Drawable(ctx, vp) {}

void Tilemap::update() {
    ++anim_ticks_;
    if (anim_ticks_ >= 16U) {
        anim_ticks_ = 0;
        // LCM(1, 2, 3, 4) = 12 so 2-, 3-, and 4-frame autotile sheets all loop
        // without double-frame stutter at wraparound.
        autotile_frame_ = (autotile_frame_ + 1U) % 12U;
    }
    flash_frame_ = (flash_frame_ + 1U) & 31U;
}

void Tilemap::collect_draw_commands(GraphicsContext& ctx,
                                    std::int32_t vp_ox,
                                    std::int32_t vp_oy,
                                    const pal::ViewportRect& clip_rect,
                                    bool use_scissor,
                                    const std::array<float, 4>& vp_color,
                                    const std::array<float, 4>& vp_tone,
                                    std::vector<RenderItem>& out) {
    if (disposed_ || !visible_) {
        return;
    }
    const bool has_map = map_data_ && map_data_->xsize() > 0 && map_data_->ysize() > 0;
    const bool has_flash = flash_data_ && flash_data_->xsize() > 0 && flash_data_->ysize() > 0;
    if (!has_map && !has_flash) {
        return;
    }
    const std::int32_t total_ox = ox_ + vp_ox;
    const std::int32_t total_oy = oy_ + vp_oy;

    if (has_map) {
        const std::int32_t first_col =
            std::max<std::int32_t>(0, (total_ox + clip_rect.x) / kTileSize - 1);
        const std::int32_t first_row =
            std::max<std::int32_t>(0, (total_oy + clip_rect.y) / kTileSize - 1);
        const std::int32_t last_col =
            std::min<std::int32_t>(map_data_->xsize() - 1,
                                   (total_ox + clip_rect.x + clip_rect.width) / kTileSize + 1);
        const std::int32_t last_row =
            std::min<std::int32_t>(map_data_->ysize() - 1,
                                   (total_oy + clip_rect.y + clip_rect.height) / kTileSize + 1);
        const std::int32_t layers = std::min<std::int32_t>(3, map_data_->zsize());

        for (std::int32_t row = first_row; row <= last_row; ++row) {
            const float screen_y = static_cast<float>(row * kTileSize - total_oy);
            for (std::int32_t col = first_col; col <= last_col; ++col) {
                const float screen_x = static_cast<float>(col * kTileSize - total_ox);
                for (std::int32_t layer = 0; layer < layers; ++layer) {
                    const std::int16_t tile_id = map_data_->get(col, row, layer);
                    if (tile_id < 48) continue;

                    std::int32_t priority = 0;
                    if (priorities_ && priorities_->in_bounds(tile_id)) {
                        priority = std::max<std::int32_t>(0, priorities_->get(tile_id));
                    }

                    // RGSS1 priority sorting:
                    // priority 0 => ground (sort_z=0, sort_rank=0, behind sprites at z>=0)
                    // priority p>=1 => screen_y + p * 32, sort_rank=2
                    const std::int32_t sort_z =
                        (priority == 0) ? 0
                                        : static_cast<std::int32_t>(row * kTileSize - total_oy +
                                                                    priority * kTileSize);
                    const std::uint8_t sort_rank = (priority == 0) ? 0 : 2;
                    const std::uint64_t sub_order =
                        creation_order_ + static_cast<std::uint64_t>(layer);

                    if (tile_id < 384) {
                        const std::size_t at_idx = static_cast<std::size_t>(tile_id / 48) - 1U;
                        const std::size_t pattern = static_cast<std::size_t>(tile_id % 48);
                        Bitmap* at = (at_idx < kAutotileCount) ? autotiles_[at_idx] : nullptr;
                        if (!at || at->disposed()) continue;

                        if (at->height() >= 128 && at->width() >= 96) {
                            const std::uint32_t max_frames = std::max<std::uint32_t>(
                                1U, static_cast<std::uint32_t>(at->width() / 96));
                            const std::int32_t frame_x =
                                static_cast<std::int32_t>((autotile_frame_ % max_frames) * 96U);
                            const auto& quads = kAutotileQuads[pattern];
                            for (int q = 0; q < 4; ++q) {
                                const std::uint8_t sub = quads[q];
                                const std::int32_t sx = frame_x + (sub % 6U) * 16;
                                const std::int32_t sy = (sub / 6U) * 16;
                                const float dx = screen_x + ((q & 1) ? 16.0f : 0.0f);
                                const float dy = screen_y + ((q & 2) ? 16.0f : 0.0f);
                                push_bitmap_quad(at, Rect(sx, sy, 16, 16), dx, dy, 16.0f, 16.0f,
                                                 255, sort_z, sort_rank, sub_order, clip_rect,
                                                 use_scissor, vp_color, vp_tone, ctx, out);
                            }
                        } else {
                            // Single-tile (32x32) or 4-frame horizontal strip (128x32) autotile.
                            const std::uint32_t max_frames = std::max<std::uint32_t>(
                                1U, static_cast<std::uint32_t>(at->width() / kTileSize));
                            const std::int32_t frame_x = static_cast<std::int32_t>(
                                (autotile_frame_ % max_frames) * kTileSize);
                            push_bitmap_quad(at, Rect(frame_x, 0, kTileSize, kTileSize), screen_x,
                                             screen_y, static_cast<float>(kTileSize),
                                             static_cast<float>(kTileSize), 255, sort_z, sort_rank,
                                             sub_order, clip_rect, use_scissor, vp_color, vp_tone,
                                             ctx, out);
                        }
                    } else {
                        if (!tileset_ || tileset_->disposed()) continue;
                        const std::int32_t idx = tile_id - 384;
                        const std::int32_t sx = (idx % 8) * kTileSize;
                        const std::int32_t sy = (idx / 8) * kTileSize;
                        push_bitmap_quad(tileset_, Rect(sx, sy, kTileSize, kTileSize), screen_x,
                                         screen_y, static_cast<float>(kTileSize),
                                         static_cast<float>(kTileSize), 255, sort_z, sort_rank,
                                         sub_order, clip_rect, use_scissor, vp_color, vp_tone,
                                         ctx, out);
                    }
                }
            }
        }
    }

    if (has_flash && flash_data_->zsize() >= 1) {
        const pal::TextureHandle white_tex = ctx.solid_white_texture();
        if (!white_tex) {
            return;
        }
        const std::uint32_t phase = flash_frame_ & 31U;
        const std::uint32_t dist = (phase <= 16U) ? (16U - phase) : (phase - 16U);
        const std::uint8_t flash_alpha = static_cast<std::uint8_t>(32U + (dist * 96U) / 16U);

        const std::int32_t f_first_col =
            std::max<std::int32_t>(0, (total_ox + clip_rect.x) / kTileSize - 1);
        const std::int32_t f_first_row =
            std::max<std::int32_t>(0, (total_oy + clip_rect.y) / kTileSize - 1);
        const std::int32_t f_last_col =
            std::min<std::int32_t>(flash_data_->xsize() - 1,
                                   (total_ox + clip_rect.x + clip_rect.width) / kTileSize + 1);
        const std::int32_t f_last_row =
            std::min<std::int32_t>(flash_data_->ysize() - 1,
                                   (total_oy + clip_rect.y + clip_rect.height) / kTileSize + 1);
        constexpr float kTileScale = static_cast<float>(kTileSize) / 8.0f;

        for (std::int32_t row = f_first_row; row <= f_last_row; ++row) {
            const std::int32_t sy = row * kTileSize - total_oy;
            if (sy + kTileSize <= clip_rect.y || sy >= clip_rect.y + clip_rect.height) {
                continue;
            }
            for (std::int32_t col = f_first_col; col <= f_last_col; ++col) {
                const std::int32_t sx = col * kTileSize - total_ox;
                if (sx + kTileSize <= clip_rect.x || sx >= clip_rect.x + clip_rect.width) {
                    continue;
                }
                const std::uint16_t fv =
                    static_cast<std::uint16_t>(flash_data_->get(col, row, 0)) & 0x0FFFu;
                if (fv == 0) continue;

                float r = static_cast<float>(((fv >> 8U) & 0xFU) * 17U) / 255.0f;
                float g = static_cast<float>(((fv >> 4U) & 0xFU) * 17U) / 255.0f;
                float b = static_cast<float>((fv & 0xFU) * 17U) / 255.0f;
                if (vp_tone[3] > 0.0f) {
                    const float gray = 0.299f * r + 0.587f * g + 0.114f * b;
                    r += (gray - r) * vp_tone[3];
                    g += (gray - g) * vp_tone[3];
                    b += (gray - b) * vp_tone[3];
                }
                r = std::clamp(r + vp_tone[0], 0.0f, 1.0f);
                g = std::clamp(g + vp_tone[1], 0.0f, 1.0f);
                b = std::clamp(b + vp_tone[2], 0.0f, 1.0f);
                if (vp_color[3] > 0.0f) {
                    const float ca = vp_color[3];
                    r += (vp_color[0] - r) * ca;
                    g += (vp_color[1] - g) * ca;
                    b += (vp_color[2] - b) * ca;
                }

                RenderItem item;
                // Ground tile Z-layer, pushed after tile layers 0..2 so stable_sort draws
                // flash overlays above ground tiles while staying beneath sprites and
                // priority canopies.
                item.sort_z = 0;
                item.sort_rank = 0;
                item.order = creation_order_ + 2U;
                item.clip_rect = clip_rect;
                item.use_scissor = use_scissor;
                item.cmd.texture = white_tex;
                item.cmd.src_x = 0.0f;
                item.cmd.src_y = 0.0f;
                item.cmd.src_w = 8.0f;
                item.cmd.src_h = 8.0f;
                item.cmd.dst_x = static_cast<float>(sx);
                item.cmd.dst_y = static_cast<float>(sy);
                item.cmd.zoom_x = kTileScale;
                item.cmd.zoom_y = kTileScale;
                item.cmd.opacity = flash_alpha;
                item.cmd.blend_type = pal::BlendType::Normal;
                item.cmd.color = {r, g, b, 1.0f};
                item.cmd.tone = {0.0f, 0.0f, 0.0f, 0.0f};
                item.cmd.z = 0;
                out.push_back(item);
            }
        }
    }
}

// ============================================================================
// Window
// ============================================================================

Window::Window(GraphicsContext* ctx, Viewport* vp) : Drawable(ctx, vp) {}

void Window::set_opacity(std::int32_t o) noexcept { opacity_ = clamp_opacity(o); }
void Window::set_back_opacity(std::int32_t o) noexcept { back_opacity_ = clamp_opacity(o); }
void Window::set_contents_opacity(std::int32_t o) noexcept { contents_opacity_ = clamp_opacity(o); }
void Window::set_openness(std::int32_t o) noexcept { openness_ = clamp_opacity(o); }

void Window::update() {
    cursor_tick_ = (cursor_tick_ + 1U) % 32U;
    pause_tick_ = (pause_tick_ + 1U) % 32U;
}

void Window::collect_draw_commands(GraphicsContext& ctx,
                                   std::int32_t vp_ox,
                                   std::int32_t vp_oy,
                                   const pal::ViewportRect& clip_rect,
                                   bool use_scissor,
                                   const std::array<float, 4>& vp_color,
                                   const std::array<float, 4>& vp_tone,
                                   std::vector<RenderItem>& out) {
    if (disposed_ || !visible_ || width_ <= 0 || height_ <= 0 || openness_ == 0) {
        return;
    }

    const float open_scale = static_cast<float>(openness_) / 255.0f;
    const float draw_h = std::max(2.0f, static_cast<float>(height_) * open_scale);
    const float wx = static_cast<float>(x_ - vp_ox);
    const float wy = static_cast<float>(y_ - vp_oy) + (static_cast<float>(height_) - draw_h) * 0.5f;
    const float ww = static_cast<float>(width_);
    const float wh = draw_h;

    if (windowskin_ && !windowskin_->disposed() && opacity_ > 0) {
        const std::uint8_t bg_op =
            static_cast<std::uint8_t>((static_cast<std::uint32_t>(opacity_) * back_opacity_) / 255U);
        if (bg_op > 0 && ww > 4.0f && wh > 4.0f) {
            emit_tiled_or_stretched(windowskin_, Rect(0, 0, 128, 128), wx + 2.0f, wy + 2.0f,
                                    ww - 4.0f, wh - 4.0f, stretch_, bg_op, z_, creation_order_,
                                    clip_rect, use_scissor, vp_color, vp_tone, ctx, out);
        }

        // 9-slice frame from (128, 0, 64, 64): 16px corners, 32px edges.
        const float cw = std::min(16.0f, ww * 0.5f);
        const float ch = std::min(16.0f, wh * 0.5f);
        const float mw = ww - cw * 2.0f;
        const float mh = wh - ch * 2.0f;

        push_bitmap_quad(windowskin_, Rect(128, 0, 16, 16), wx, wy, cw, ch, opacity_, z_, 1,
                         creation_order_, clip_rect, use_scissor, vp_color, vp_tone, ctx, out);
        push_bitmap_quad(windowskin_, Rect(176, 0, 16, 16), wx + ww - cw, wy, cw, ch, opacity_, z_,
                         1, creation_order_, clip_rect, use_scissor, vp_color, vp_tone, ctx, out);
        push_bitmap_quad(windowskin_, Rect(128, 48, 16, 16), wx, wy + wh - ch, cw, ch, opacity_, z_,
                         1, creation_order_, clip_rect, use_scissor, vp_color, vp_tone, ctx, out);
        push_bitmap_quad(windowskin_, Rect(176, 48, 16, 16), wx + ww - cw, wy + wh - ch, cw, ch,
                         opacity_, z_, 1, creation_order_, clip_rect, use_scissor, vp_color,
                         vp_tone, ctx, out);
        if (mw > 0.0f) {
            emit_tiled_or_stretched(windowskin_, Rect(144, 0, 32, 16), wx + cw, wy, mw, ch,
                                    stretch_, opacity_, z_, creation_order_, clip_rect, use_scissor,
                                    vp_color, vp_tone, ctx, out);
            emit_tiled_or_stretched(windowskin_, Rect(144, 48, 32, 16), wx + cw, wy + wh - ch, mw,
                                    ch, stretch_, opacity_, z_, creation_order_, clip_rect,
                                    use_scissor, vp_color, vp_tone, ctx, out);
        }
        if (mh > 0.0f) {
            emit_tiled_or_stretched(windowskin_, Rect(128, 16, 16, 32), wx, wy + ch, cw, mh,
                                    stretch_, opacity_, z_, creation_order_, clip_rect, use_scissor,
                                    vp_color, vp_tone, ctx, out);
            emit_tiled_or_stretched(windowskin_, Rect(176, 16, 16, 32), wx + ww - cw, wy + ch, cw,
                                    mh, stretch_, opacity_, z_, creation_order_, clip_rect,
                                    use_scissor, vp_color, vp_tone, ctx, out);
        }
    }

    // Only draw contents, cursor, scroll arrows, and pause indicator when fully open.
    if (openness_ < 255) {
        return;
    }

    const std::int32_t inner_x = x_ - vp_ox + 16;
    const std::int32_t inner_y = y_ - vp_oy + 16;
    const std::int32_t inner_w = width_ - 32;
    const std::int32_t inner_h = height_ - 32;

    if (contents_ && !contents_->disposed() && contents_opacity_ > 0 && inner_w > 0 && inner_h > 0) {
        const pal::ViewportRect inner_clip =
            intersect_clips(clip_rect, pal::ViewportRect{inner_x, inner_y, inner_w, inner_h});
        if (inner_clip.width > 0 && inner_clip.height > 0) {
            push_bitmap_quad(contents_, contents_->rect(),
                             static_cast<float>(inner_x - ox_), static_cast<float>(inner_y - oy_),
                             static_cast<float>(contents_->width()),
                             static_cast<float>(contents_->height()), contents_opacity_, z_, 1,
                             creation_order_, inner_clip, true, vp_color, vp_tone, ctx, out);
        }

        // Scroll arrows if contents extend beyond the inner client area.
        if (windowskin_ && !windowskin_->disposed() && opacity_ > 0) {
            if (oy_ > 0) {
                push_bitmap_quad(windowskin_, Rect(152, 16, 16, 8), wx + ww * 0.5f - 8.0f,
                                 wy + 4.0f, 16.0f, 8.0f, opacity_, z_, 1, creation_order_,
                                 clip_rect, use_scissor, vp_color, vp_tone, ctx, out);
            }
            if (oy_ + inner_h < contents_->height()) {
                push_bitmap_quad(windowskin_, Rect(152, 40, 16, 8), wx + ww * 0.5f - 8.0f,
                                 wy + wh - 12.0f, 16.0f, 8.0f, opacity_, z_, 1, creation_order_,
                                 clip_rect, use_scissor, vp_color, vp_tone, ctx, out);
            }
            if (ox_ > 0) {
                push_bitmap_quad(windowskin_, Rect(144, 24, 8, 16), wx + 4.0f,
                                 wy + wh * 0.5f - 8.0f, 8.0f, 16.0f, opacity_, z_, 1,
                                 creation_order_, clip_rect, use_scissor, vp_color, vp_tone, ctx,
                                 out);
            }
            if (ox_ + inner_w < contents_->width()) {
                push_bitmap_quad(windowskin_, Rect(168, 24, 8, 16), wx + ww - 12.0f,
                                 wy + wh * 0.5f - 8.0f, 8.0f, 16.0f, opacity_, z_, 1,
                                 creation_order_, clip_rect, use_scissor, vp_color, vp_tone, ctx,
                                 out);
            }
        }
    }

    // Animated cursor rect from (128, 64, 32, 32).
    if (windowskin_ && !windowskin_->disposed() && !cursor_rect_.is_empty()) {
        std::uint8_t cur_op = 128;
        if (active_) {
            const float tri = (cursor_tick_ < 16U) ? (static_cast<float>(cursor_tick_) / 15.0f)
                                                   : (static_cast<float>(31U - cursor_tick_) / 15.0f);
            cur_op = static_cast<std::uint8_t>(128.0f + 127.0f * tri);
        }
        cur_op = static_cast<std::uint8_t>((static_cast<std::uint32_t>(cur_op) * opacity_) / 255U);
        if (cur_op > 0) {
            const float cx = static_cast<float>(inner_x + cursor_rect_.x);
            const float cy = static_cast<float>(inner_y + cursor_rect_.y);
            const float cw_tot = static_cast<float>(cursor_rect_.width);
            const float ch_tot = static_cast<float>(cursor_rect_.height);
            const float edge = std::min({8.0f, cw_tot * 0.5f, ch_tot * 0.5f});
            const float cur_mw = cw_tot - edge * 2.0f;
            const float cur_mh = ch_tot - edge * 2.0f;
            if (cur_mw > 0.0f && cur_mh > 0.0f) {
                push_bitmap_quad(windowskin_, Rect(136, 72, 16, 16), cx + edge, cy + edge, cur_mw,
                                 cur_mh, cur_op, z_, 1, creation_order_, clip_rect, use_scissor,
                                 vp_color, vp_tone, ctx, out);
            }
            if (cur_mw > 0.0f) {
                push_bitmap_quad(windowskin_, Rect(136, 64, 16, 8), cx + edge, cy, cur_mw, edge,
                                 cur_op, z_, 1, creation_order_, clip_rect, use_scissor, vp_color,
                                 vp_tone, ctx, out);
                push_bitmap_quad(windowskin_, Rect(136, 88, 16, 8), cx + edge, cy + ch_tot - edge,
                                 cur_mw, edge, cur_op, z_, 1, creation_order_, clip_rect,
                                 use_scissor, vp_color, vp_tone, ctx, out);
            }
            if (cur_mh > 0.0f) {
                push_bitmap_quad(windowskin_, Rect(128, 72, 8, 16), cx, cy + edge, edge, cur_mh,
                                 cur_op, z_, 1, creation_order_, clip_rect, use_scissor, vp_color,
                                 vp_tone, ctx, out);
                push_bitmap_quad(windowskin_, Rect(152, 72, 8, 16), cx + cw_tot - edge, cy + edge,
                                 edge, cur_mh, cur_op, z_, 1, creation_order_, clip_rect,
                                 use_scissor, vp_color, vp_tone, ctx, out);
            }
            push_bitmap_quad(windowskin_, Rect(128, 64, 8, 8), cx, cy, edge, edge, cur_op, z_, 1,
                             creation_order_, clip_rect, use_scissor, vp_color, vp_tone, ctx, out);
            push_bitmap_quad(windowskin_, Rect(152, 64, 8, 8), cx + cw_tot - edge, cy, edge, edge,
                             cur_op, z_, 1, creation_order_, clip_rect, use_scissor, vp_color,
                             vp_tone, ctx, out);
            push_bitmap_quad(windowskin_, Rect(128, 88, 8, 8), cx, cy + ch_tot - edge, edge, edge,
                             cur_op, z_, 1, creation_order_, clip_rect, use_scissor, vp_color,
                             vp_tone, ctx, out);
            push_bitmap_quad(windowskin_, Rect(152, 88, 8, 8), cx + cw_tot - edge,
                             cy + ch_tot - edge, edge, edge, cur_op, z_, 1, creation_order_,
                             clip_rect, use_scissor, vp_color, vp_tone, ctx, out);
        }
    }

    // Animated pause indicator from (160, 64, 32, 32) => 4 frames of 16x16.
    if (pause_ && windowskin_ && !windowskin_->disposed() && opacity_ > 0) {
        const std::uint32_t pf = (pause_tick_ / 8U) & 3U;
        const std::int32_t sx = 160 + static_cast<std::int32_t>(pf & 1U) * 16;
        const std::int32_t sy = 64 + static_cast<std::int32_t>(pf >> 1U) * 16;
        push_bitmap_quad(windowskin_, Rect(sx, sy, 16, 16), wx + ww * 0.5f - 8.0f, wy + wh - 16.0f,
                         16.0f, 16.0f, opacity_, z_, 1, creation_order_, clip_rect, use_scissor,
                         vp_color, vp_tone, ctx, out);
    }
}

// ============================================================================
// GraphicsContext
// ============================================================================

GraphicsContext::GraphicsContext(pal::IGraphicsBackend& backend,
                                 std::uint32_t virtual_width,
                                 std::uint32_t virtual_height)
    : backend_(backend),
      width_(virtual_width),
      height_(virtual_height),
      last_tick_ns_(monotonic_ns()) {}

GraphicsContext::~GraphicsContext() {
    if (overlay_tex_) {
        backend_.destroy_texture(overlay_tex_);
        overlay_tex_ = {};
    }
    for (auto* vp : viewports_) {
        if (vp) vp->ctx_ = nullptr;
    }
    for (auto* d : drawables_) {
        if (d) d->ctx_ = nullptr;
    }
}

void GraphicsContext::resize_screen(std::uint32_t w, std::uint32_t h) {
    if (w == 0 || h == 0) return;
    width_ = w;
    height_ = h;
    backend_.set_virtual_resolution(w, h);
}

void GraphicsContext::set_frame_rate(std::uint32_t fps) noexcept {
    frame_rate_ = std::clamp<std::uint32_t>(fps, 10, 120);
}

void GraphicsContext::frame_reset() noexcept { last_tick_ns_ = monotonic_ns(); }

void GraphicsContext::register_drawable(Drawable* d) {
    if (!d) return;
    if (std::find(drawables_.begin(), drawables_.end(), d) == drawables_.end()) {
        d->creation_order_ = next_order_++;
        drawables_.push_back(d);
    }
}

void GraphicsContext::unregister_drawable(Drawable* d) noexcept {
    auto it = std::find(drawables_.begin(), drawables_.end(), d);
    if (it != drawables_.end()) {
        drawables_.erase(it);
    }
}

void GraphicsContext::register_viewport(Viewport* vp) {
    if (!vp) return;
    if (std::find(viewports_.begin(), viewports_.end(), vp) == viewports_.end()) {
        vp->creation_order_ = next_order_++;
        viewports_.push_back(vp);
    }
}

void GraphicsContext::unregister_viewport(Viewport* vp) noexcept {
    auto it = std::find(viewports_.begin(), viewports_.end(), vp);
    if (it != viewports_.end()) {
        viewports_.erase(it);
    }
}

pal::TextureHandle GraphicsContext::solid_white_texture() {
    if (!overlay_tex_ || !backend_.texture_alive(overlay_tex_)) {
        constexpr std::uint16_t kWhiteDim = 8;
        const std::vector<std::uint8_t> white(
            static_cast<std::size_t>(kWhiteDim) * kWhiteDim * 4U, 255);
        pal::BitmapDesc desc;
        desc.width = kWhiteDim;
        desc.height = kWhiteDim;
        desc.format = pal::PixelFormat::RGBA8888;
        desc.pre_swizzled = false;
        desc.mutable_cpu = false;
        overlay_tex_ = backend_.create_texture(desc, white.data(), white.size());
    }
    return overlay_tex_;
}

void GraphicsContext::render_scene() {
    const pal::ViewportRect screen_rect{0, 0, static_cast<std::int32_t>(width_),
                                        static_cast<std::int32_t>(height_)};
    backend_.set_viewport(screen_rect);

    const std::array<float, 4> zero_rgba = {0.0f, 0.0f, 0.0f, 0.0f};
    root_items_scratch_.clear();
    for (auto* d : drawables_) {
        if (!d || d->disposed() || d->viewport() != nullptr) continue;
        d->collect_draw_commands(*this, 0, 0, screen_rect, false, zero_rgba, zero_rgba,
                                 root_items_scratch_);
    }

    // RGSS1 interleaves viewports and viewport-less drawables in a single Z list
    // (tie-broken by rank then creation order) so a root Window/Sprite with high z
    // always renders above lower-z viewports.
    slots_scratch_.clear();
    slots_scratch_.reserve(viewports_.size() + root_items_scratch_.size());
    for (auto* vp : viewports_) {
        if (vp && !vp->disposed() && vp->visible() && !vp->flash_hidden()) {
            slots_scratch_.push_back(SceneSlot{vp, 0, vp->z(), 1, vp->creation_order_});
        }
    }
    for (std::size_t i = 0; i < root_items_scratch_.size(); ++i) {
        const auto& item = root_items_scratch_[i];
        slots_scratch_.push_back(SceneSlot{nullptr, i, item.sort_z, item.sort_rank, item.order});
    }
    std::stable_sort(slots_scratch_.begin(), slots_scratch_.end(),
                     [](const SceneSlot& a, const SceneSlot& b) {
                         if (a.sort_z != b.sort_z) return a.sort_z < b.sort_z;
                         if (a.sort_rank != b.sort_rank) return a.sort_rank < b.sort_rank;
                         return a.order < b.order;
                     });

    for (const auto& slot : slots_scratch_) {
        if (!slot.vp) {
            const auto& item = root_items_scratch_[slot.item_index];
            if (item.use_scissor) {
                backend_.set_scissor(true, item.clip_rect);
            } else {
                backend_.set_scissor(false, screen_rect);
            }
            backend_.draw_quad(item.cmd);
            continue;
        }

        Viewport* vp = slot.vp;
        const Rect r = vp->rect();
        const pal::ViewportRect clip =
            intersect_clips(screen_rect, pal::ViewportRect{r.x, r.y, r.width, r.height});
        if (clip.width <= 0 || clip.height <= 0) {
            continue;
        }
        const std::int32_t vp_ox = vp->ox() - r.x;
        const std::int32_t vp_oy = vp->oy() - r.y;
        const std::array<float, 4> vp_color = vp->effective_color();
        const std::array<float, 4> vp_tone = vp->effective_tone();

        vp_items_scratch_.clear();
        for (auto* d : drawables_) {
            if (!d || d->disposed() || d->viewport() != vp) continue;
            // Viewport#color is applied as a screen-space overlay over the whole
            // viewport rect below so empty fade viewports also tint properly.
            d->collect_draw_commands(*this, vp_ox, vp_oy, clip, true, zero_rgba, vp_tone,
                                     vp_items_scratch_);
        }

        std::stable_sort(vp_items_scratch_.begin(), vp_items_scratch_.end(),
                         [](const Drawable::RenderItem& a, const Drawable::RenderItem& b) {
                             if (a.sort_z != b.sort_z) return a.sort_z < b.sort_z;
                             if (a.sort_rank != b.sort_rank) return a.sort_rank < b.sort_rank;
                             return a.order < b.order;
                         });

        for (const auto& item : vp_items_scratch_) {
            backend_.set_scissor(true, item.clip_rect);
            backend_.draw_quad(item.cmd);
        }

        if (vp_color[3] > 0.0f) {
            const pal::TextureHandle white_tex = solid_white_texture();
            if (white_tex) {
                pal::SpriteDrawCmd ov;
                ov.texture = white_tex;
                ov.src_x = 0.0f;
                ov.src_y = 0.0f;
                ov.src_w = 8.0f;
                ov.src_h = 8.0f;
                ov.dst_x = static_cast<float>(clip.x);
                ov.dst_y = static_cast<float>(clip.y);
                ov.zoom_x = static_cast<float>(clip.width) / 8.0f;
                ov.zoom_y = static_cast<float>(clip.height) / 8.0f;
                ov.opacity = clamp_opacity(static_cast<std::int32_t>(std::lround(vp_color[3] * 255.0f)));
                ov.blend_type = pal::BlendType::Normal;
                ov.color = {vp_color[0], vp_color[1], vp_color[2], 1.0f};
                ov.tone = zero_rgba;
                ov.z = vp->z();
                backend_.set_scissor(true, clip);
                backend_.draw_quad(ov);
            }
        }
    }
    backend_.set_scissor(false, screen_rect);
}

void GraphicsContext::freeze() {
    backend_.begin_frame();
    render_scene();
    backend_.end_frame();
    backend_.freeze_screen();
    frozen_ = true;
    transitioning_ = false;
}

void GraphicsContext::transition(std::uint32_t duration,
                                 Bitmap* mask_bitmap,
                                 std::uint32_t vague) {
    if (duration == 0) {
        frozen_ = false;
        transitioning_ = false;
        trans_mask_ = nullptr;
        backend_.begin_frame();
        render_scene();
        backend_.end_frame();
        backend_.present();
        return;
    }
    if (!frozen_) {
        freeze();
    }
    trans_duration_ = duration;
    trans_elapsed_ = 0;
    trans_vague_ = std::clamp<std::uint32_t>(vague, 1U, 255U);
    trans_mask_ = (mask_bitmap && !mask_bitmap->disposed()) ? mask_bitmap : nullptr;
    transitioning_ = true;
}

std::unique_ptr<Bitmap> GraphicsContext::snap_to_bitmap() {
    std::vector<std::uint8_t> rgba;
    std::uint32_t out_w = 0;
    std::uint32_t out_h = 0;
    if (!backend_.snap_to_rgba(rgba, out_w, out_h) || out_w == 0 || out_h == 0) {
        return nullptr;
    }
    return Bitmap::from_rgba(rgba.data(), out_w, out_h, &backend_);
}

void GraphicsContext::update() {
    const std::uint64_t now_ns = monotonic_ns();
    if (last_tick_ns_ > 0 && now_ns >= last_tick_ns_) {
        delta_ = static_cast<double>(now_ns - last_tick_ns_) / 1e9;
        if (delta_ > 0.00001) {
            const double inst_fps = 1.0 / delta_;
            average_frame_rate_ =
                (average_frame_rate_ <= 0.0) ? inst_fps : (average_frame_rate_ * 0.9 + inst_fps * 0.1);
        }
    }
    last_tick_ns_ = now_ns;

    for (auto* vp : viewports_) {
        if (vp && !vp->disposed()) vp->update();
    }
    for (auto* d : drawables_) {
        if (d && !d->disposed()) d->update();
    }
    ++frame_count_;

    // Turbo mode advances game logic every VSync (2x speed at 60 Hz) while
    // rendering only even frames. Never skip while frozen or mid-transition
    // so screen captures and transitions stay complete.
    if (turbo_mode_ && !frozen_ && !transitioning_ && ((frame_count_ & 1ULL) == 1ULL)) {
        return;
    }

    backend_.begin_frame();
    if (transitioning_) {
        render_scene();
        ++trans_elapsed_;
        const float progress =
            std::clamp(static_cast<float>(trans_elapsed_) / trans_duration_, 0.0f, 1.0f);
        pal::TextureHandle mask_handle{};
        if (trans_mask_ && !trans_mask_->disposed()) {
            trans_mask_->sync_to_backend(backend_);
            const BitmapPage* p0 = trans_mask_->page_at(0, 0);
            if (p0) mask_handle = p0->handle;
        }
        backend_.draw_transition(mask_handle, progress, trans_vague_);
        if (trans_elapsed_ >= trans_duration_) {
            transitioning_ = false;
            frozen_ = false;
            trans_mask_ = nullptr;
        }
    } else if (frozen_) {
        backend_.draw_transition({}, 0.0f, 1);
    } else {
        render_scene();
    }
    backend_.end_frame();
    backend_.present();
    ++rendered_frame_count_;
}

}  // namespace pocketxp::rgss
