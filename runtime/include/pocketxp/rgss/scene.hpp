// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "pocketxp/pal/graphics.hpp"
#include "pocketxp/rgss/bitmap.hpp"
#include "pocketxp/rgss/color.hpp"
#include "pocketxp/rgss/rect.hpp"
#include "pocketxp/rgss/table.hpp"
#include "pocketxp/rgss/tone.hpp"

namespace pocketxp::rgss {

class GraphicsContext;
class Viewport;

struct FlashState {
    Color color{};
    std::int32_t duration = 0;
    std::int32_t elapsed = 0;
    bool active = false;
    bool hide_target = false;

    void trigger(const Color* c, std::int32_t frames) noexcept;
    void clear() noexcept;
    void step() noexcept;
    std::array<float, 4> current_overlay() const noexcept;
};

class Drawable {
public:
    virtual ~Drawable();

    Viewport* viewport() const noexcept { return viewport_; }
    void set_viewport(Viewport* vp) noexcept { viewport_ = vp; }

    std::int32_t z() const noexcept { return z_; }
    void set_z(std::int32_t z) noexcept { z_ = z; }

    bool visible() const noexcept { return visible_; }
    void set_visible(bool v) noexcept { visible_ = v; }

    bool disposed() const noexcept { return disposed_; }
    virtual void dispose() noexcept;
    virtual void update() {}

    struct RenderItem {
        std::int32_t sort_z = 0;
        std::uint8_t sort_rank = 1;  // 0=ground tile, 1=sprite/plane/window, 2=priority tile
        std::uint64_t order = 0;
        pal::ViewportRect clip_rect{};
        bool use_scissor = false;
        pal::SpriteDrawCmd cmd{};
    };

    virtual void collect_draw_commands(GraphicsContext& ctx,
                                       std::int32_t vp_ox,
                                       std::int32_t vp_oy,
                                       const pal::ViewportRect& clip_rect,
                                       bool use_scissor,
                                       const std::array<float, 4>& vp_color,
                                       const std::array<float, 4>& vp_tone,
                                       std::vector<RenderItem>& out) = 0;

protected:
    explicit Drawable(GraphicsContext* ctx = nullptr, Viewport* vp = nullptr);
    void detach_from_context() noexcept;

    GraphicsContext* ctx_ = nullptr;
    Viewport* viewport_ = nullptr;
    std::int32_t z_ = 0;
    bool visible_ = true;
    bool disposed_ = false;
    std::uint64_t creation_order_ = 0;

    friend class GraphicsContext;
};

class Viewport {
public:
    Viewport(GraphicsContext* ctx, const Rect& rect);
    Viewport(GraphicsContext* ctx, std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h);
    ~Viewport();

    Viewport(const Viewport&) = delete;
    Viewport& operator=(const Viewport&) = delete;

    Rect rect() const noexcept { return rect_; }
    void set_rect(const Rect& r) noexcept { rect_ = r; }

    std::int32_t ox() const noexcept { return ox_; }
    std::int32_t oy() const noexcept { return oy_; }
    void set_ox(std::int32_t v) noexcept { ox_ = v; }
    void set_oy(std::int32_t v) noexcept { oy_ = v; }

    std::int32_t z() const noexcept { return z_; }
    void set_z(std::int32_t v) noexcept { z_ = v; }

    bool visible() const noexcept { return visible_; }
    void set_visible(bool v) noexcept { visible_ = v; }

    Color& color() noexcept { return color_; }
    const Color& color() const noexcept { return color_; }
    void set_color(const Color& c) noexcept { color_ = c; }

    Tone& tone() noexcept { return tone_; }
    const Tone& tone() const noexcept { return tone_; }
    void set_tone(const Tone& t) noexcept { tone_ = t; }

    void flash(const Color* c, std::int32_t duration) noexcept { flash_.trigger(c, duration); }
    void flash(const Color& c, std::int32_t duration) noexcept { flash_.trigger(&c, duration); }
    bool flash_hidden() const noexcept { return flash_.active && flash_.hide_target; }

    void update() noexcept { flash_.step(); }
    void dispose() noexcept;
    bool disposed() const noexcept { return disposed_; }

    std::array<float, 4> effective_color() const noexcept;
    std::array<float, 4> effective_tone() const noexcept;

private:
    GraphicsContext* ctx_ = nullptr;
    Rect rect_{};
    std::int32_t ox_ = 0;
    std::int32_t oy_ = 0;
    std::int32_t z_ = 0;
    bool visible_ = true;
    bool disposed_ = false;
    Color color_{};
    Tone tone_{};
    FlashState flash_{};
    std::uint64_t creation_order_ = 0;

    friend class GraphicsContext;
};

class Sprite : public Drawable {
public:
    explicit Sprite(GraphicsContext* ctx = nullptr, Viewport* vp = nullptr);

    Bitmap* bitmap() const noexcept { return bitmap_; }
    void set_bitmap(Bitmap* bmp) noexcept;

    Rect& src_rect() noexcept { return src_rect_; }
    const Rect& src_rect() const noexcept { return src_rect_; }
    void set_src_rect(const Rect& r) noexcept { src_rect_ = r; }

    std::int32_t width() const noexcept { return src_rect_.width; }
    std::int32_t height() const noexcept { return src_rect_.height; }

    float x() const noexcept { return x_; }
    float y() const noexcept { return y_; }
    void set_x(float v) noexcept { x_ = v; }
    void set_y(float v) noexcept { y_ = v; }

    float ox() const noexcept { return ox_; }
    float oy() const noexcept { return oy_; }
    void set_ox(float v) noexcept { ox_ = v; }
    void set_oy(float v) noexcept { oy_ = v; }

    float zoom_x() const noexcept { return zoom_x_; }
    float zoom_y() const noexcept { return zoom_y_; }
    void set_zoom_x(float v) noexcept { zoom_x_ = v; }
    void set_zoom_y(float v) noexcept { zoom_y_ = v; }

    float angle() const noexcept { return angle_deg_; }
    void set_angle(float deg) noexcept { angle_deg_ = deg; }

    bool mirror() const noexcept { return mirror_; }
    void set_mirror(bool m) noexcept { mirror_ = m; }

    std::int32_t bush_depth() const noexcept { return bush_depth_; }
    void set_bush_depth(std::int32_t d) noexcept { bush_depth_ = d; }

    std::uint8_t bush_opacity() const noexcept { return bush_opacity_; }
    void set_bush_opacity(std::uint8_t o) noexcept { bush_opacity_ = o; }

    std::uint8_t opacity() const noexcept { return opacity_; }
    void set_opacity(std::int32_t o) noexcept;

    pal::BlendType blend_type() const noexcept { return blend_type_; }
    void set_blend_type(pal::BlendType b) noexcept { blend_type_ = b; }

    Color& color() noexcept { return color_; }
    const Color& color() const noexcept { return color_; }
    void set_color(const Color& c) noexcept { color_ = c; }

    Tone& tone() noexcept { return tone_; }
    const Tone& tone() const noexcept { return tone_; }
    void set_tone(const Tone& t) noexcept { tone_ = t; }

    float wave_amp() const noexcept { return wave_amp_; }
    float wave_length() const noexcept { return wave_length_; }
    float wave_speed() const noexcept { return wave_speed_; }
    float wave_phase() const noexcept { return wave_phase_; }
    void set_wave_amp(float v) noexcept { wave_amp_ = v; }
    void set_wave_length(float v) noexcept { wave_length_ = v; }
    void set_wave_speed(float v) noexcept { wave_speed_ = v; }
    void set_wave_phase(float v) noexcept { wave_phase_ = v; }

    Bitmap* pattern() const noexcept { return pattern_; }
    void set_pattern(Bitmap* bmp) noexcept { pattern_ = bmp; }

    std::uint8_t pattern_opacity() const noexcept { return pattern_opacity_; }
    void set_pattern_opacity(std::int32_t o) noexcept;

    pal::BlendType pattern_blend_type() const noexcept { return pattern_blend_type_; }
    void set_pattern_blend_type(pal::BlendType b) noexcept { pattern_blend_type_ = b; }

    std::int32_t pattern_scroll_x() const noexcept { return pattern_scroll_x_; }
    std::int32_t pattern_scroll_y() const noexcept { return pattern_scroll_y_; }
    void set_pattern_scroll_x(std::int32_t v) noexcept { pattern_scroll_x_ = v; }
    void set_pattern_scroll_y(std::int32_t v) noexcept { pattern_scroll_y_ = v; }

    float pattern_zoom_x() const noexcept { return pattern_zoom_x_; }
    float pattern_zoom_y() const noexcept { return pattern_zoom_y_; }
    void set_pattern_zoom_x(float v) noexcept { pattern_zoom_x_ = v; }
    void set_pattern_zoom_y(float v) noexcept { pattern_zoom_y_ = v; }

    bool pattern_tile() const noexcept { return pattern_tile_; }
    void set_pattern_tile(bool v) noexcept { pattern_tile_ = v; }

    void flash(const Color* c, std::int32_t duration) noexcept { flash_.trigger(c, duration); }
    void flash(const Color& c, std::int32_t duration) noexcept { flash_.trigger(&c, duration); }
    void update() override;

    void collect_draw_commands(GraphicsContext& ctx,
                               std::int32_t vp_ox,
                               std::int32_t vp_oy,
                               const pal::ViewportRect& clip_rect,
                               bool use_scissor,
                               const std::array<float, 4>& vp_color,
                               const std::array<float, 4>& vp_tone,
                               std::vector<RenderItem>& out) override;

private:
    Bitmap* bitmap_ = nullptr;
    Rect src_rect_{};
    float x_ = 0.0f;
    float y_ = 0.0f;
    float ox_ = 0.0f;
    float oy_ = 0.0f;
    float zoom_x_ = 1.0f;
    float zoom_y_ = 1.0f;
    float angle_deg_ = 0.0f;
    bool mirror_ = false;
    std::int32_t bush_depth_ = 0;
    std::uint8_t bush_opacity_ = 128;
    std::uint8_t opacity_ = 255;
    pal::BlendType blend_type_ = pal::BlendType::Normal;
    Color color_{};
    Tone tone_{};
    FlashState flash_{};
    float wave_amp_ = 0.0f;
    float wave_length_ = 180.0f;
    float wave_speed_ = 360.0f;
    float wave_phase_ = 0.0f;
    Bitmap* pattern_ = nullptr;
    std::uint8_t pattern_opacity_ = 255;
    pal::BlendType pattern_blend_type_ = pal::BlendType::Normal;
    std::int32_t pattern_scroll_x_ = 0;
    std::int32_t pattern_scroll_y_ = 0;
    float pattern_zoom_x_ = 1.0f;
    float pattern_zoom_y_ = 1.0f;
    bool pattern_tile_ = true;
};

class Plane : public Drawable {
public:
    explicit Plane(GraphicsContext* ctx = nullptr, Viewport* vp = nullptr);

    Bitmap* bitmap() const noexcept { return bitmap_; }
    void set_bitmap(Bitmap* bmp) noexcept { bitmap_ = bmp; }

    std::int32_t ox() const noexcept { return ox_; }
    std::int32_t oy() const noexcept { return oy_; }
    void set_ox(std::int32_t v) noexcept { ox_ = v; }
    void set_oy(std::int32_t v) noexcept { oy_ = v; }

    float zoom_x() const noexcept { return zoom_x_; }
    float zoom_y() const noexcept { return zoom_y_; }
    void set_zoom_x(float v) noexcept { zoom_x_ = v; }
    void set_zoom_y(float v) noexcept { zoom_y_ = v; }

    std::uint8_t opacity() const noexcept { return opacity_; }
    void set_opacity(std::int32_t o) noexcept;

    pal::BlendType blend_type() const noexcept { return blend_type_; }
    void set_blend_type(pal::BlendType b) noexcept { blend_type_ = b; }

    Color& color() noexcept { return color_; }
    const Color& color() const noexcept { return color_; }
    void set_color(const Color& c) noexcept { color_ = c; }

    Tone& tone() noexcept { return tone_; }
    const Tone& tone() const noexcept { return tone_; }
    void set_tone(const Tone& t) noexcept { tone_ = t; }

    void collect_draw_commands(GraphicsContext& ctx,
                               std::int32_t vp_ox,
                               std::int32_t vp_oy,
                               const pal::ViewportRect& clip_rect,
                               bool use_scissor,
                               const std::array<float, 4>& vp_color,
                               const std::array<float, 4>& vp_tone,
                               std::vector<RenderItem>& out) override;

private:
    Bitmap* bitmap_ = nullptr;
    std::int32_t ox_ = 0;
    std::int32_t oy_ = 0;
    float zoom_x_ = 1.0f;
    float zoom_y_ = 1.0f;
    std::uint8_t opacity_ = 255;
    pal::BlendType blend_type_ = pal::BlendType::Normal;
    Color color_{};
    Tone tone_{};
};

class Tilemap : public Drawable {
public:
    static constexpr std::size_t kAutotileCount = 7;
    static constexpr std::int32_t kTileSize = 32;

    explicit Tilemap(GraphicsContext* ctx = nullptr, Viewport* vp = nullptr);

    Table* map_data() const noexcept { return map_data_; }
    void set_map_data(Table* t) noexcept { map_data_ = t; }

    Table* priorities() const noexcept { return priorities_; }
    void set_priorities(Table* t) noexcept { priorities_ = t; }

    Table* flash_data() const noexcept { return flash_data_; }
    void set_flash_data(Table* t) noexcept { flash_data_ = t; }

    Bitmap* tileset() const noexcept { return tileset_; }
    void set_tileset(Bitmap* bmp) noexcept { tileset_ = bmp; }

    Bitmap* autotile(std::size_t index) const noexcept {
        return index < kAutotileCount ? autotiles_[index] : nullptr;
    }
    void set_autotile(std::size_t index, Bitmap* bmp) noexcept {
        if (index < kAutotileCount) autotiles_[index] = bmp;
    }

    std::int32_t ox() const noexcept { return ox_; }
    std::int32_t oy() const noexcept { return oy_; }
    void set_ox(std::int32_t v) noexcept { ox_ = v; }
    void set_oy(std::int32_t v) noexcept { oy_ = v; }

    std::uint32_t autotile_frame() const noexcept { return autotile_frame_; }
    std::uint32_t flash_frame() const noexcept { return flash_frame_; }

    void update() override;

    void collect_draw_commands(GraphicsContext& ctx,
                               std::int32_t vp_ox,
                               std::int32_t vp_oy,
                               const pal::ViewportRect& clip_rect,
                               bool use_scissor,
                               const std::array<float, 4>& vp_color,
                               const std::array<float, 4>& vp_tone,
                               std::vector<RenderItem>& out) override;

private:
    Table* map_data_ = nullptr;
    Table* priorities_ = nullptr;
    Table* flash_data_ = nullptr;
    Bitmap* tileset_ = nullptr;
    std::array<Bitmap*, kAutotileCount> autotiles_{};
    std::int32_t ox_ = 0;
    std::int32_t oy_ = 0;
    std::uint32_t anim_ticks_ = 0;
    std::uint32_t autotile_frame_ = 0;
    std::uint32_t flash_frame_ = 0;
};

class Window : public Drawable {
public:
    explicit Window(GraphicsContext* ctx = nullptr, Viewport* vp = nullptr);

    Bitmap* windowskin() const noexcept { return windowskin_; }
    void set_windowskin(Bitmap* bmp) noexcept { windowskin_ = bmp; }

    Bitmap* contents() const noexcept { return contents_; }
    void set_contents(Bitmap* bmp) noexcept { contents_ = bmp; }

    bool stretch() const noexcept { return stretch_; }
    void set_stretch(bool s) noexcept { stretch_ = s; }

    Rect& cursor_rect() noexcept { return cursor_rect_; }
    const Rect& cursor_rect() const noexcept { return cursor_rect_; }
    void set_cursor_rect(const Rect& r) noexcept { cursor_rect_ = r; }

    bool active() const noexcept { return active_; }
    void set_active(bool a) noexcept { active_ = a; }

    bool pause() const noexcept { return pause_; }
    void set_pause(bool p) noexcept { pause_ = p; }

    std::int32_t x() const noexcept { return x_; }
    std::int32_t y() const noexcept { return y_; }
    std::int32_t width() const noexcept { return width_; }
    std::int32_t height() const noexcept { return height_; }
    void set_x(std::int32_t v) noexcept { x_ = v; }
    void set_y(std::int32_t v) noexcept { y_ = v; }
    void set_width(std::int32_t v) noexcept { width_ = v; }
    void set_height(std::int32_t v) noexcept { height_ = v; }

    std::int32_t ox() const noexcept { return ox_; }
    std::int32_t oy() const noexcept { return oy_; }
    void set_ox(std::int32_t v) noexcept { ox_ = v; }
    void set_oy(std::int32_t v) noexcept { oy_ = v; }

    std::uint8_t opacity() const noexcept { return opacity_; }
    std::uint8_t back_opacity() const noexcept { return back_opacity_; }
    std::uint8_t contents_opacity() const noexcept { return contents_opacity_; }
    std::uint8_t openness() const noexcept { return openness_; }
    void set_opacity(std::int32_t o) noexcept;
    void set_back_opacity(std::int32_t o) noexcept;
    void set_contents_opacity(std::int32_t o) noexcept;
    void set_openness(std::int32_t o) noexcept;

    void update() override;

    void collect_draw_commands(GraphicsContext& ctx,
                               std::int32_t vp_ox,
                               std::int32_t vp_oy,
                               const pal::ViewportRect& clip_rect,
                               bool use_scissor,
                               const std::array<float, 4>& vp_color,
                               const std::array<float, 4>& vp_tone,
                               std::vector<RenderItem>& out) override;

private:
    Bitmap* windowskin_ = nullptr;
    Bitmap* contents_ = nullptr;
    bool stretch_ = true;
    Rect cursor_rect_{};
    bool active_ = true;
    bool pause_ = false;
    std::int32_t x_ = 0;
    std::int32_t y_ = 0;
    std::int32_t width_ = 0;
    std::int32_t height_ = 0;
    std::int32_t ox_ = 0;
    std::int32_t oy_ = 0;
    std::uint8_t opacity_ = 255;
    std::uint8_t back_opacity_ = 255;
    std::uint8_t contents_opacity_ = 255;
    std::uint8_t openness_ = 255;
    std::uint32_t cursor_tick_ = 0;
    std::uint32_t pause_tick_ = 0;
};

class GraphicsContext {
public:
    explicit GraphicsContext(pal::IGraphicsBackend& backend,
                             std::uint32_t virtual_width = 640,
                             std::uint32_t virtual_height = 480);
    ~GraphicsContext();

    pal::IGraphicsBackend& backend() noexcept { return backend_; }
    const pal::IGraphicsBackend& backend() const noexcept { return backend_; }

    std::uint32_t width() const noexcept { return width_; }
    std::uint32_t height() const noexcept { return height_; }
    void resize_screen(std::uint32_t w, std::uint32_t h);

    std::uint32_t frame_rate() const noexcept { return frame_rate_; }
    void set_frame_rate(std::uint32_t fps) noexcept;

    std::uint64_t frame_count() const noexcept { return frame_count_; }
    void set_frame_count(std::uint64_t fc) noexcept { frame_count_ = fc; }

    // Counts frames that actually ran begin_frame/render/end_frame/present in update().
    std::uint64_t rendered_frame_count() const noexcept { return rendered_frame_count_; }

    // 2x turbo mode: advances game logic/timers every VSync while skipping PICA200
    // rendering on odd frames (except while frozen or mid-transition).
    void set_turbo_mode(bool enabled) noexcept { turbo_mode_ = enabled; }
    bool turbo_mode() const noexcept { return turbo_mode_; }

    double delta() const noexcept { return delta_; }
    double average_frame_rate() const noexcept { return average_frame_rate_; }
    void frame_reset() noexcept;

    // Captures current scene into the backend's freeze buffer and pauses live display updates.
    void freeze();
    bool is_frozen() const noexcept { return frozen_; }
    bool is_transitioning() const noexcept { return transitioning_; }

    // Transitions from frozen image to live scene over `duration` frames using optional mask.
    void transition(std::uint32_t duration = 8,
                    Bitmap* mask_bitmap = nullptr,
                    std::uint32_t vague = 40);
    void clear_transition_mask() noexcept { trans_mask_ = nullptr; }

    // Captures the most recently rendered frame as a mutable RGBA8 Bitmap.
    std::unique_ptr<Bitmap> snap_to_bitmap();

    // Advances drawables/viewports, renders a frame, updates timing metrics, and presents.
    void update();
    // Renders the current scene graph once without advancing animation/frame counters.
    void render_scene();

    void register_drawable(Drawable* d);
    void unregister_drawable(Drawable* d) noexcept;
    void register_viewport(Viewport* vp);
    void unregister_viewport(Viewport* vp) noexcept;

    // Lazily creates and returns a reusable 8x8 opaque white texture for solid overlays.
    pal::TextureHandle solid_white_texture();

    // Reusable per-frame scratch buffer for bitmap quad emission (zero heap churn).
    std::vector<pal::SpriteDrawCmd>& quad_scratch() noexcept { return quad_scratch_; }

private:
    struct SceneSlot {
        Viewport* vp = nullptr;      // non-null for a Viewport bucket
        std::size_t item_index = 0;  // index into root_items_scratch_ when vp == nullptr
        std::int32_t sort_z = 0;
        std::uint8_t sort_rank = 1;
        std::uint64_t order = 0;
    };

    pal::IGraphicsBackend& backend_;
    std::uint32_t width_ = 640;
    std::uint32_t height_ = 480;
    std::uint32_t frame_rate_ = 60;
    std::uint64_t frame_count_ = 0;
    std::uint64_t rendered_frame_count_ = 0;
    bool turbo_mode_ = false;
    double delta_ = 0.0;
    double average_frame_rate_ = 0.0;
    std::uint64_t last_tick_ns_ = 0;
    std::uint64_t next_order_ = 1;

    bool frozen_ = false;
    bool transitioning_ = false;
    std::uint32_t trans_duration_ = 0;
    std::uint32_t trans_elapsed_ = 0;
    std::uint32_t trans_vague_ = 40;
    Bitmap* trans_mask_ = nullptr;

    std::vector<Viewport*> viewports_;
    std::vector<Drawable*> drawables_;
    pal::TextureHandle overlay_tex_{};
    std::vector<Drawable::RenderItem> root_items_scratch_;
    std::vector<Drawable::RenderItem> vp_items_scratch_;
    std::vector<SceneSlot> slots_scratch_;
    std::vector<pal::SpriteDrawCmd> quad_scratch_;
};

}  // namespace pocketxp::rgss
