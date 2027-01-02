// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <unordered_map>
#include <vector>

#include "pocketxp/pal/graphics.hpp"

namespace pocketxp::platform::host {

// Pure C++17 software rasterizing implementation of IGraphicsBackend for host CI tests.
// Mirrors RGSS1 Tone/Color/Blend/Transition semantics and LRU texture budget tracking.
class GraphicsHeadlessBackend final : public pal::IGraphicsBackend {
public:
    static constexpr std::size_t kDefaultBudgetBytes = 64ULL * 1024ULL * 1024ULL;

    explicit GraphicsHeadlessBackend(std::size_t texture_budget_bytes = kDefaultBudgetBytes);
    ~GraphicsHeadlessBackend() override;

    bool init(std::uint32_t virtual_width, std::uint32_t virtual_height) override;
    void shutdown() override;

    void begin_frame() override;
    void end_frame() override;
    void present() override;

    pal::TextureHandle create_texture(const pal::BitmapDesc& desc,
                                      const void* initial_data,
                                      std::size_t data_size) override;
    bool update_texture_region(pal::TextureHandle handle,
                               const pal::ViewportRect& region,
                               const void* data,
                               std::size_t data_size,
                               std::uint32_t row_stride_bytes) override;
    void destroy_texture(pal::TextureHandle handle) override;
    bool texture_alive(pal::TextureHandle handle) const override;

    void draw_quad(const pal::SpriteDrawCmd& cmd) override;
    void set_viewport(const pal::ViewportRect& viewport) override;
    void set_scissor(bool enabled, const pal::ViewportRect& rect) override;

    void freeze_screen() override;
    void draw_transition(pal::TextureHandle mask_texture,
                         float progress,
                         std::uint32_t vague) override;
    bool snap_to_rgba(std::vector<std::uint8_t>& out_rgba,
                      std::uint32_t& out_width,
                      std::uint32_t& out_height) override;

    pal::GraphicsMetrics metrics() const override { return metrics_; }
    void set_virtual_resolution(std::uint32_t width, std::uint32_t height) override;

    void set_clear_color(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255);

    // Optional simulated 3DS dual-screen mode for deterministic host tests (disabled by default).
    void set_bottom_screen_available(bool available) noexcept {
        bottom_screen_available_ = available;
    }
    bool supports_bottom_screen() const noexcept override { return bottom_screen_available_; }
    bool present_bottom_screen_rgba(const std::uint8_t* rgba,
                                    std::uint32_t width,
                                    std::uint32_t height) override;
    const std::vector<std::uint8_t>& bottom_screen_rgba() const noexcept {
        return bottom_screen_rgba_;
    }
    std::uint32_t bottom_screen_width() const noexcept { return bottom_screen_w_; }
    std::uint32_t bottom_screen_height() const noexcept { return bottom_screen_h_; }
    std::uint64_t bottom_screen_upload_count() const noexcept {
        return bottom_screen_uploads_;
    }

private:
    struct TextureEntry {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::size_t accounted_bytes = 0;
        std::vector<std::uint8_t> rgba;  // Linear RGBA8 for fast software sampling.
        std::list<std::uint64_t>::iterator lru_it;
    };

    void touch_lru(std::uint64_t id, TextureEntry& entry);
    void evict_for_bytes(std::size_t incoming_bytes);

    bool initialized_ = false;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::uint8_t clear_r_ = 0;
    std::uint8_t clear_g_ = 0;
    std::uint8_t clear_b_ = 0;
    std::uint8_t clear_a_ = 255;

    std::vector<std::uint8_t> framebuffer_;
    std::vector<std::uint8_t> freeze_buffer_;
    bool has_freeze_ = false;

    bool bottom_screen_available_ = false;
    std::vector<std::uint8_t> bottom_screen_rgba_;
    std::uint32_t bottom_screen_w_ = 0;
    std::uint32_t bottom_screen_h_ = 0;
    std::uint64_t bottom_screen_uploads_ = 0;

    pal::ViewportRect viewport_{};
    bool scissor_enabled_ = false;
    pal::ViewportRect scissor_rect_{};

    std::uint64_t next_handle_id_ = 1;
    std::size_t budget_bytes_ = kDefaultBudgetBytes;
    std::list<std::uint64_t> lru_;
    std::unordered_map<std::uint64_t, TextureEntry> textures_;
    pal::GraphicsMetrics metrics_{};
};

}  // namespace pocketxp::platform::host
