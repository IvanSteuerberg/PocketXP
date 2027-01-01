// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <unordered_map>
#include <vector>

#include "pocketxp/pal/graphics.hpp"

#ifdef __3DS__
#include <3ds.h>
#include <citro3d.h>
#endif

namespace pocketxp::platform::n3ds {

// Nintendo 3DS PICA200 backend over libctru + citro3d.
// Keeps VRAM strictly bounded to display targets + 1 scene target + 1 freeze target,
// storing all sprite/tileset textures in a linearAlloc FCRAM LRU pool.
class GraphicsCitro3DBackend final : public pal::IGraphicsBackend {
public:
    static constexpr std::size_t kDefaultNew3DSBudgetBytes = 44ULL * 1024ULL * 1024ULL;
    static constexpr std::size_t kDefaultOld3DSBudgetBytes = 14ULL * 1024ULL * 1024ULL;
    static constexpr std::uint32_t kTopScreenWidth = 400;
    static constexpr std::uint32_t kTopScreenHeight = 240;
    static constexpr std::uint32_t kBottomScreenWidth = 320;
    static constexpr std::uint32_t kBottomScreenHeight = 240;

    // Pass compiled sprite2d.v.pica SHBIN bytes (0/nullptr disables shader draw until bound).
    // Passing texture_budget_bytes == 0 selects 44 MB on New 3DS or 14 MB on Old 3DS.
    explicit GraphicsCitro3DBackend(const void* shbin_data = nullptr,
                                    std::size_t shbin_size = 0,
                                    std::size_t texture_budget_bytes = 0);
    ~GraphicsCitro3DBackend() override;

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

    void set_smooth_scaling(bool smooth) noexcept { smooth_scaling_ = smooth; }
    void set_stretch_top_screen(bool stretch) noexcept { stretch_top_screen_ = stretch; }

private:
#ifdef __3DS__
    struct Vertex2D {
        float x, y, z;
        float u0, v0;
        float u1, v1;
        float r, g, b, a;
    };

    struct TextureEntry {
        C3D_Tex tex{};
        std::uint32_t logical_w = 0;
        std::uint32_t logical_h = 0;
        std::uint16_t pot_w = 0;
        std::uint16_t pot_h = 0;
        pal::PixelFormat format = pal::PixelFormat::RGBA8888;
        std::size_t byte_size = 0;
        std::list<std::uint64_t>::iterator lru_it;
    };

    bool allocate_offscreen_targets(std::uint32_t virtual_w, std::uint32_t virtual_h);
    void release_offscreen_targets() noexcept;
    void configure_tev_for_cmd(const pal::SpriteDrawCmd& cmd);
    void configure_blend(pal::BlendType blend_type);
    void emit_quad_vertices(const Vertex2D verts[6]);
    void touch_lru(std::uint64_t id, TextureEntry& entry);
    void evict_for_bytes(std::size_t incoming_bytes);
    void blit_scene_to_top_screen();
    void reset_tev_passthrough();

    const void* shbin_data_ = nullptr;
    std::size_t shbin_size_ = 0;
    std::size_t budget_bytes_ = 0;
    bool initialized_ = false;
    bool in_frame_ = false;
    bool smooth_scaling_ = true;
    bool stretch_top_screen_ = false;
    bool has_freeze_ = false;

    std::uint32_t virtual_w_ = 640;
    std::uint32_t virtual_h_ = 480;
    std::uint16_t scene_pot_w_ = 1024;
    std::uint16_t scene_pot_h_ = 512;

    DVLB_s* dvlb_ = nullptr;
    shaderProgram_s program_{};
    int proj_loc_ = -1;
    C3D_AttrInfo attr_info_{};
    C3D_BufInfo buf_info_{};
    Vertex2D* vbo_ = nullptr;
    std::size_t vbo_capacity_ = 0;
    std::size_t vbo_cursor_ = 0;

    C3D_RenderTarget* top_target_ = nullptr;
    C3D_RenderTarget* bot_target_ = nullptr;
    C3D_Tex scene_tex_{};
    C3D_RenderTarget* scene_target_ = nullptr;
    C3D_Tex freeze_tex_{};
    C3D_RenderTarget* freeze_target_ = nullptr;

    C3D_Mtx scene_proj_{};
    C3D_Mtx top_proj_{};

    pal::ViewportRect viewport_{};
    bool scissor_enabled_ = false;
    pal::ViewportRect scissor_rect_{};

    std::uint64_t next_handle_id_ = 1;
    std::list<std::uint64_t> lru_;
    std::unordered_map<std::uint64_t, TextureEntry> textures_;
#endif
    pal::GraphicsMetrics metrics_{};
};

}  // namespace pocketxp::platform::n3ds
