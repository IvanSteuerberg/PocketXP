// SPDX-License-Identifier: MIT
#include "graphics_headless.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "pocketxp/rgss/pica_swizzle.hpp"

namespace pocketxp::platform::host {
namespace {

constexpr double kPi = 3.14159265358979323846;

inline std::uint8_t float_to_u8(float v) noexcept {
    if (v <= 0.0f) return 0;
    if (v >= 1.0f) return 255;
    return static_cast<std::uint8_t>(std::lround(v * 255.0f));
}

inline void apply_tone_and_color(float& r,
                                 float& g,
                                 float& b,
                                 const std::array<float, 4>& tone,
                                 const std::array<float, 4>& color) noexcept {
    const float gray = std::clamp(tone[3], 0.0f, 1.0f);
    if (gray > 0.0f) {
        const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
        r += (luma - r) * gray;
        g += (luma - g) * gray;
        b += (luma - b) * gray;
    }
    r = std::clamp(r + tone[0], 0.0f, 1.0f);
    g = std::clamp(g + tone[1], 0.0f, 1.0f);
    b = std::clamp(b + tone[2], 0.0f, 1.0f);

    const float ca = std::clamp(color[3], 0.0f, 1.0f);
    if (ca > 0.0f) {
        r = r * (1.0f - ca) + std::clamp(color[0], 0.0f, 1.0f) * ca;
        g = g * (1.0f - ca) + std::clamp(color[1], 0.0f, 1.0f) * ca;
        b = b * (1.0f - ca) + std::clamp(color[2], 0.0f, 1.0f) * ca;
    }
}

}  // namespace

GraphicsHeadlessBackend::GraphicsHeadlessBackend(std::size_t texture_budget_bytes)
    : budget_bytes_(texture_budget_bytes) {
    metrics_.texture_bytes_budget = budget_bytes_;
}

GraphicsHeadlessBackend::~GraphicsHeadlessBackend() { shutdown(); }

bool GraphicsHeadlessBackend::init(std::uint32_t virtual_width, std::uint32_t virtual_height) {
    if (virtual_width == 0 || virtual_height == 0) {
        return false;
    }
    width_ = virtual_width;
    height_ = virtual_height;
    framebuffer_.assign(static_cast<std::size_t>(width_) * height_ * 4U, 0);
    freeze_buffer_.clear();
    has_freeze_ = false;
    viewport_ = pal::ViewportRect{0, 0, static_cast<std::int32_t>(width_),
                                  static_cast<std::int32_t>(height_)};
    scissor_enabled_ = false;
    scissor_rect_ = viewport_;
    metrics_.texture_bytes_budget = budget_bytes_;
    initialized_ = true;
    return true;
}

void GraphicsHeadlessBackend::shutdown() {
    textures_.clear();
    lru_.clear();
    framebuffer_.clear();
    freeze_buffer_.clear();
    has_freeze_ = false;
    bottom_screen_rgba_.clear();
    bottom_screen_w_ = 0;
    bottom_screen_h_ = 0;
    bottom_screen_uploads_ = 0;
    metrics_.texture_count = 0;
    metrics_.texture_bytes_used = 0;
    initialized_ = false;
}

void GraphicsHeadlessBackend::set_virtual_resolution(std::uint32_t width, std::uint32_t height) {
    if (width == 0 || height == 0) return;
    width_ = width;
    height_ = height;
    framebuffer_.assign(static_cast<std::size_t>(width_) * height_ * 4U, 0);
    freeze_buffer_.clear();
    has_freeze_ = false;
    viewport_ = pal::ViewportRect{0, 0, static_cast<std::int32_t>(width_),
                                  static_cast<std::int32_t>(height_)};
    scissor_rect_ = viewport_;
}

void GraphicsHeadlessBackend::set_clear_color(std::uint8_t r,
                                              std::uint8_t g,
                                              std::uint8_t b,
                                              std::uint8_t a) {
    clear_r_ = r;
    clear_g_ = g;
    clear_b_ = b;
    clear_a_ = a;
}

bool GraphicsHeadlessBackend::present_bottom_screen_rgba(const std::uint8_t* rgba,
                                                         std::uint32_t width,
                                                         std::uint32_t height) {
    if (!initialized_ || !bottom_screen_available_ || !rgba || width == 0 || height == 0) {
        return false;
    }
    const std::size_t bytes = static_cast<std::size_t>(width) * height * 4U;
    bottom_screen_rgba_.assign(rgba, rgba + bytes);
    bottom_screen_w_ = width;
    bottom_screen_h_ = height;
    ++bottom_screen_uploads_;
    return true;
}

void GraphicsHeadlessBackend::begin_frame() {
    if (!initialized_) return;
    metrics_.draw_calls = 0;
    const std::size_t count = static_cast<std::size_t>(width_) * height_;
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t off = i * 4U;
        framebuffer_[off] = clear_r_;
        framebuffer_[off + 1] = clear_g_;
        framebuffer_[off + 2] = clear_b_;
        framebuffer_[off + 3] = clear_a_;
    }
}

void GraphicsHeadlessBackend::end_frame() {}

void GraphicsHeadlessBackend::present() {
    if (!initialized_) return;
    ++metrics_.frame_count;
}

void GraphicsHeadlessBackend::touch_lru(std::uint64_t id, TextureEntry& entry) {
    lru_.erase(entry.lru_it);
    lru_.push_front(id);
    entry.lru_it = lru_.begin();
}

void GraphicsHeadlessBackend::evict_for_bytes(std::size_t incoming_bytes) {
    if (budget_bytes_ == 0) return;
    while (!lru_.empty() && metrics_.texture_bytes_used + incoming_bytes > budget_bytes_) {
        const std::uint64_t oldest_id = lru_.back();
        lru_.pop_back();
        auto it = textures_.find(oldest_id);
        if (it != textures_.end()) {
            metrics_.texture_bytes_used -= it->second.accounted_bytes;
            textures_.erase(it);
            ++metrics_.texture_evictions;
        }
    }
    metrics_.texture_count = static_cast<std::uint32_t>(textures_.size());
}

pal::TextureHandle GraphicsHeadlessBackend::create_texture(const pal::BitmapDesc& desc,
                                                           const void* initial_data,
                                                           std::size_t data_size) {
    if (!initialized_ || desc.width == 0 || desc.height == 0) {
        return {};
    }
    const std::uint16_t w_pot = rgss::pica::next_pica_pot(desc.width);
    const std::uint16_t h_pot = rgss::pica::next_pica_pot(desc.height);
    const std::size_t accounted =
        rgss::pica::calc_texture_bytes(w_pot, h_pot, desc.format);

    evict_for_bytes(accounted);

    TextureEntry entry;
    entry.width = desc.width;
    entry.height = desc.height;
    entry.accounted_bytes = accounted;
    entry.rgba.assign(static_cast<std::size_t>(desc.width) * desc.height * 4U, 0);

    if (initial_data && data_size > 0) {
        if (desc.pre_swizzled) {
            rgss::pica::unswizzle_pica_to_rgba(
                static_cast<const std::uint8_t*>(initial_data), data_size, w_pot, h_pot,
                desc.width, desc.height, desc.format, entry.rgba.data());
        } else {
            const std::size_t copy_bytes = std::min(entry.rgba.size(), data_size);
            std::memcpy(entry.rgba.data(), initial_data, copy_bytes);
        }
    }

    const std::uint64_t id = next_handle_id_++;
    lru_.push_front(id);
    entry.lru_it = lru_.begin();
    textures_.emplace(id, std::move(entry));
    metrics_.texture_bytes_used += accounted;
    metrics_.texture_count = static_cast<std::uint32_t>(textures_.size());
    return pal::TextureHandle{id};
}

bool GraphicsHeadlessBackend::update_texture_region(pal::TextureHandle handle,
                                                    const pal::ViewportRect& region,
                                                    const void* data,
                                                    std::size_t data_size,
                                                    std::uint32_t row_stride_bytes) {
    if (!handle.valid() || !data || region.width <= 0 || region.height <= 0) {
        return false;
    }
    auto it = textures_.find(handle.id);
    if (it == textures_.end()) {
        return false;
    }
    TextureEntry& entry = it->second;
    touch_lru(handle.id, entry);

    const std::int32_t x0 = std::max<std::int32_t>(0, region.x);
    const std::int32_t y0 = std::max<std::int32_t>(0, region.y);
    const std::int32_t x1 = std::min<std::int32_t>(static_cast<std::int32_t>(entry.width),
                                                   region.x + region.width);
    const std::int32_t y1 = std::min<std::int32_t>(static_cast<std::int32_t>(entry.height),
                                                   region.y + region.height);
    if (x1 <= x0 || y1 <= y0) return true;

    const std::size_t copy_bytes = static_cast<std::size_t>(x1 - x0) * 4U;
    const std::uint32_t stride = row_stride_bytes ? row_stride_bytes
                                                  : static_cast<std::uint32_t>(region.width) * 4U;
    const auto* src_bytes = static_cast<const std::uint8_t*>(data);

    for (std::int32_t y = y0; y < y1; ++y) {
        const std::size_t src_off = static_cast<std::size_t>(y - region.y) * stride +
                                    static_cast<std::size_t>(x0 - region.x) * 4U;
        if (src_off + copy_bytes > data_size) {
            return false;
        }
        const std::size_t dst_off =
            (static_cast<std::size_t>(y) * entry.width + static_cast<std::size_t>(x0)) * 4U;
        std::memcpy(entry.rgba.data() + dst_off, src_bytes + src_off, copy_bytes);
    }
    return true;
}

void GraphicsHeadlessBackend::destroy_texture(pal::TextureHandle handle) {
    if (!handle.valid()) return;
    auto it = textures_.find(handle.id);
    if (it != textures_.end()) {
        lru_.erase(it->second.lru_it);
        metrics_.texture_bytes_used -= it->second.accounted_bytes;
        textures_.erase(it);
        metrics_.texture_count = static_cast<std::uint32_t>(textures_.size());
    }
}

bool GraphicsHeadlessBackend::texture_alive(pal::TextureHandle handle) const {
    return handle.valid() && textures_.find(handle.id) != textures_.end();
}

void GraphicsHeadlessBackend::set_viewport(const pal::ViewportRect& viewport) {
    viewport_ = viewport;
}

void GraphicsHeadlessBackend::set_scissor(bool enabled, const pal::ViewportRect& rect) {
    scissor_enabled_ = enabled;
    scissor_rect_ = rect;
}

void GraphicsHeadlessBackend::draw_quad(const pal::SpriteDrawCmd& cmd) {
    if (!initialized_ || !cmd.texture.valid() || cmd.opacity == 0 || cmd.src_w <= 0.0f ||
        cmd.src_h <= 0.0f || cmd.zoom_x == 0.0f || cmd.zoom_y == 0.0f) {
        return;
    }
    auto it = textures_.find(cmd.texture.id);
    if (it == textures_.end()) {
        return;
    }
    TextureEntry& tex = it->second;
    touch_lru(cmd.texture.id, tex);
    ++metrics_.draw_calls;

    const double rad = static_cast<double>(cmd.angle_deg) * (kPi / 180.0);
    const double cos_a = std::cos(rad);
    const double sin_a = std::sin(rad);

    // Local corners relative to pivot (ox, oy), scaled by zoom.
    const double lx0 = -static_cast<double>(cmd.ox) * cmd.zoom_x;
    const double ly0 = -static_cast<double>(cmd.oy) * cmd.zoom_y;
    const double lx1 = (static_cast<double>(cmd.src_w) - cmd.ox) * cmd.zoom_x;
    const double ly1 = (static_cast<double>(cmd.src_h) - cmd.oy) * cmd.zoom_y;

    auto transform_corner = [&](double lx, double ly) -> std::pair<double, double> {
        return {cmd.dst_x + lx * cos_a + ly * sin_a, cmd.dst_y - lx * sin_a + ly * cos_a};
    };
    const auto c0 = transform_corner(lx0, ly0);
    const auto c1 = transform_corner(lx1, ly0);
    const auto c2 = transform_corner(lx0, ly1);
    const auto c3 = transform_corner(lx1, ly1);

    const std::int32_t min_x = std::max<std::int32_t>(
        0, static_cast<std::int32_t>(std::floor(std::min({c0.first, c1.first, c2.first, c3.first}))));
    const std::int32_t max_x = std::min<std::int32_t>(
        static_cast<std::int32_t>(width_),
        static_cast<std::int32_t>(std::ceil(std::max({c0.first, c1.first, c2.first, c3.first}))));
    const std::int32_t min_y = std::max<std::int32_t>(
        0, static_cast<std::int32_t>(std::floor(std::min({c0.second, c1.second, c2.second, c3.second}))));
    const std::int32_t max_y = std::min<std::int32_t>(
        static_cast<std::int32_t>(height_),
        static_cast<std::int32_t>(std::ceil(std::max({c0.second, c1.second, c2.second, c3.second}))));

    std::int32_t clip_x0 = std::max<std::int32_t>(0, viewport_.x);
    std::int32_t clip_y0 = std::max<std::int32_t>(0, viewport_.y);
    std::int32_t clip_x1 =
        std::min<std::int32_t>(static_cast<std::int32_t>(width_), viewport_.x + viewport_.width);
    std::int32_t clip_y1 =
        std::min<std::int32_t>(static_cast<std::int32_t>(height_), viewport_.y + viewport_.height);
    if (scissor_enabled_) {
        clip_x0 = std::max(clip_x0, scissor_rect_.x);
        clip_y0 = std::max(clip_y0, scissor_rect_.y);
        clip_x1 = std::min(clip_x1, scissor_rect_.x + scissor_rect_.width);
        clip_y1 = std::min(clip_y1, scissor_rect_.y + scissor_rect_.height);
    }

    const std::int32_t x0 = std::max(min_x, clip_x0);
    const std::int32_t y0 = std::max(min_y, clip_y0);
    const std::int32_t x1 = std::min(max_x, clip_x1);
    const std::int32_t y1 = std::min(max_y, clip_y1);
    if (x1 <= x0 || y1 <= y0) return;

    const float opacity_f = static_cast<float>(cmd.opacity) / 255.0f;
    for (std::int32_t py = y0; py < y1; ++py) {
        const double ry = (py + 0.5) - cmd.dst_y;
        for (std::int32_t px = x0; px < x1; ++px) {
            const double rx = (px + 0.5) - cmd.dst_x;
            // Inverse CCW rotation in Y-down screen coordinates.
            const double slx = rx * cos_a - ry * sin_a;
            const double sly = rx * sin_a + ry * cos_a;
            double lx = slx / cmd.zoom_x + cmd.ox;
            const double ly = sly / cmd.zoom_y + cmd.oy;
            if (lx < 0.0 || ly < 0.0 || lx >= cmd.src_w || ly >= cmd.src_h) {
                continue;
            }
            if (cmd.mirror) {
                lx = cmd.src_w - lx;
                if (lx < 0.0) lx = 0.0;
                if (lx >= cmd.src_w) lx = cmd.src_w - 0.001;
            }
            const std::int32_t tx = static_cast<std::int32_t>(std::floor(cmd.src_x + lx));
            const std::int32_t ty = static_cast<std::int32_t>(std::floor(cmd.src_y + ly));
            if (tx < 0 || ty < 0 || tx >= static_cast<std::int32_t>(tex.width) ||
                ty >= static_cast<std::int32_t>(tex.height)) {
                continue;
            }
            const std::size_t soff =
                (static_cast<std::size_t>(ty) * tex.width + static_cast<std::size_t>(tx)) * 4U;
            float sa = (tex.rgba[soff + 3] / 255.0f) * opacity_f;
            if (sa <= 0.0f) continue;

            float sr = tex.rgba[soff] / 255.0f;
            float sg = tex.rgba[soff + 1] / 255.0f;
            float sb = tex.rgba[soff + 2] / 255.0f;
            apply_tone_and_color(sr, sg, sb, cmd.tone, cmd.color);

            const std::size_t doff =
                (static_cast<std::size_t>(py) * width_ + static_cast<std::size_t>(px)) * 4U;
            float dr = framebuffer_[doff] / 255.0f;
            float dg = framebuffer_[doff + 1] / 255.0f;
            float db = framebuffer_[doff + 2] / 255.0f;
            float da = framebuffer_[doff + 3] / 255.0f;

            if (cmd.blend_type == pal::BlendType::Additive) {
                dr = std::clamp(dr + sr * sa, 0.0f, 1.0f);
                dg = std::clamp(dg + sg * sa, 0.0f, 1.0f);
                db = std::clamp(db + sb * sa, 0.0f, 1.0f);
            } else if (cmd.blend_type == pal::BlendType::Subtractive) {
                dr = std::clamp(dr - sr * sa, 0.0f, 1.0f);
                dg = std::clamp(dg - sg * sa, 0.0f, 1.0f);
                db = std::clamp(db - sb * sa, 0.0f, 1.0f);
            } else {
                const float out_a = sa + da * (1.0f - sa);
                dr = sr * sa + dr * (1.0f - sa);
                dg = sg * sa + dg * (1.0f - sa);
                db = sb * sa + db * (1.0f - sa);
                da = out_a;
            }
            framebuffer_[doff] = float_to_u8(dr);
            framebuffer_[doff + 1] = float_to_u8(dg);
            framebuffer_[doff + 2] = float_to_u8(db);
            framebuffer_[doff + 3] = float_to_u8(da);
        }
    }
}

void GraphicsHeadlessBackend::freeze_screen() {
    if (!initialized_) return;
    freeze_buffer_ = framebuffer_;
    has_freeze_ = true;
}

void GraphicsHeadlessBackend::draw_transition(pal::TextureHandle mask_texture,
                                              float progress,
                                              std::uint32_t vague) {
    if (!initialized_ || !has_freeze_ || freeze_buffer_.size() != framebuffer_.size()) {
        return;
    }
    const float p = std::clamp(progress, 0.0f, 1.0f);
    if (p >= 1.0f) {
        return;
    }
    const std::uint32_t clamped_vague = std::clamp<std::uint32_t>(vague, 1U, 255U);
    const float v = static_cast<float>(clamped_vague) / 255.0f;

    const TextureEntry* mask = nullptr;
    if (mask_texture.valid()) {
        auto it = textures_.find(mask_texture.id);
        if (it != textures_.end()) {
            mask = &it->second;
            touch_lru(mask_texture.id, it->second);
        }
    }

    for (std::uint32_t y = 0; y < height_; ++y) {
        for (std::uint32_t x = 0; x < width_; ++x) {
            float reveal = p;
            if (mask && mask->width > 0 && mask->height > 0) {
                const std::uint32_t mx =
                    std::min(mask->width - 1U, (x * mask->width) / width_);
                const std::uint32_t my =
                    std::min(mask->height - 1U, (y * mask->height) / height_);
                const std::size_t moff = (static_cast<std::size_t>(my) * mask->width + mx) * 4U;
                const float lum =
                    (0.299f * mask->rgba[moff] + 0.587f * mask->rgba[moff + 1] +
                     0.114f * mask->rgba[moff + 2]) /
                    255.0f;
                reveal = std::clamp((p * (1.0f + v) - lum) / v, 0.0f, 1.0f);
            }
            const std::size_t off = (static_cast<std::size_t>(y) * width_ + x) * 4U;
            for (int c = 0; c < 4; ++c) {
                const float fz = freeze_buffer_[off + c] / 255.0f;
                const float lv = framebuffer_[off + c] / 255.0f;
                framebuffer_[off + c] = float_to_u8(fz + (lv - fz) * reveal);
            }
        }
    }
}

bool GraphicsHeadlessBackend::snap_to_rgba(std::vector<std::uint8_t>& out_rgba,
                                           std::uint32_t& out_width,
                                           std::uint32_t& out_height) {
    if (!initialized_) return false;
    out_width = width_;
    out_height = height_;
    out_rgba = framebuffer_;
    return true;
}

}  // namespace pocketxp::platform::host
