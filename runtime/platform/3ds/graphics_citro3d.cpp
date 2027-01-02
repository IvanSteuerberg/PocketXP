// SPDX-License-Identifier: MIT
#include "graphics_citro3d.hpp"

#ifdef __3DS__

#include <algorithm>
#include <cmath>
#include <cstring>

#include "pocketxp/rgss/pica_swizzle.hpp"
#include "pocketxp/rgss/transition_tev.hpp"

namespace pocketxp::platform::n3ds {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kVboVertexCapacity = 18432;  // 3072 quads per frame (~811 KB linear RAM)
constexpr std::size_t kLinearHeadroomFloorBytes = 2ULL * 1024ULL * 1024ULL;
constexpr std::uint16_t kHudTexPotW = 512;
constexpr std::uint16_t kHudTexPotH = 256;
constexpr u32 kDisplayTransferFlags =
    GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
    GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |
    GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO);

GPU_TEXCOLOR to_gpu_texcolor(pal::PixelFormat fmt) noexcept {
    switch (fmt) {
        case pal::PixelFormat::ETC1:
            return GPU_ETC1;
        case pal::PixelFormat::ETC1A4:
            return GPU_ETC1A4;
        case pal::PixelFormat::RGBA5551:
            return GPU_RGBA5551;
        case pal::PixelFormat::RGBA4444:
            return GPU_RGBA4;
        case pal::PixelFormat::RGBA8888:
        default:
            return GPU_RGBA8;
    }
}

u32 pack_tev_color(float r, float g, float b, float a) noexcept {
    auto c = [](float v) noexcept -> u32 {
        return static_cast<u32>(std::clamp(std::lround(v * 255.0f), 0L, 255L));
    };
    return c(r) | (c(g) << 8U) | (c(b) << 16U) | (c(a) << 24U);
}

}  // namespace

GraphicsCitro3DBackend::GraphicsCitro3DBackend(const void* shbin_data,
                                               std::size_t shbin_size,
                                               std::size_t texture_budget_bytes)
    : shbin_data_(shbin_data), shbin_size_(shbin_size), budget_bytes_(texture_budget_bytes) {}

GraphicsCitro3DBackend::~GraphicsCitro3DBackend() { shutdown(); }

bool GraphicsCitro3DBackend::init(std::uint32_t virtual_width, std::uint32_t virtual_height) {
    if (virtual_width == 0 || virtual_height == 0) {
        return false;
    }
    if (budget_bytes_ == 0) {
        bool is_new3ds = false;
        APT_CheckNew3DS(&is_new3ds);
        const std::size_t target =
            is_new3ds ? kDefaultNew3DSBudgetBytes : kDefaultOld3DSBudgetBytes;
        const std::size_t lin_free = static_cast<std::size_t>(linearSpaceFree());
        const std::size_t max_safe =
            (lin_free > kLinearHeadroomFloorBytes) ? (lin_free - kLinearHeadroomFloorBytes)
                                                   : (lin_free / 2);
        budget_bytes_ = std::min(target, max_safe);
    }
    metrics_.texture_bytes_budget = budget_bytes_;

    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
        return false;
    }

    // Screen render targets in VRAM (240x400 + 240x320, no depth buffer needed for 2D).
    top_target_ = C3D_RenderTargetCreate(kTopScreenHeight, kTopScreenWidth, GPU_RB_RGBA8, -1);
    bot_target_ = C3D_RenderTargetCreate(kBottomScreenHeight, kBottomScreenWidth, GPU_RB_RGBA8, -1);
    if (!top_target_ || !bot_target_) {
        shutdown();
        return false;
    }
    C3D_RenderTargetSetOutput(top_target_, GFX_TOP, GFX_LEFT, kDisplayTransferFlags);
    C3D_RenderTargetSetOutput(bot_target_, GFX_BOTTOM, GFX_LEFT, kDisplayTransferFlags);

    Mtx_OrthoTilt(&top_proj_, 0.0f, static_cast<float>(kTopScreenWidth),
                  static_cast<float>(kTopScreenHeight), 0.0f, -1.0f, 1.0f, true);
    Mtx_OrthoTilt(&bot_proj_, 0.0f, static_cast<float>(kBottomScreenWidth),
                  static_cast<float>(kBottomScreenHeight), 0.0f, -1.0f, 1.0f, true);

    if (C3D_TexInit(&hud_tex_, kHudTexPotW, kHudTexPotH, GPU_RGBA5551)) {
        C3D_TexSetFilter(&hud_tex_, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&hud_tex_, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        std::memset(hud_tex_.data, 0,
                    rgss::pica::calc_texture_bytes(kHudTexPotW, kHudTexPotH,
                                                   pal::PixelFormat::RGBA5551));
        GSPGPU_FlushDataCache(hud_tex_.data,
                              rgss::pica::calc_texture_bytes(kHudTexPotW, kHudTexPotH,
                                                             pal::PixelFormat::RGBA5551));
        has_hud_tex_ = true;
    }

    if (!allocate_offscreen_targets(virtual_width, virtual_height)) {
        shutdown();
        return false;
    }

    if (shbin_data_ && shbin_size_ > 0) {
        dvlb_ = DVLB_ParseFile(const_cast<u32*>(static_cast<const u32*>(shbin_data_)),
                               static_cast<u32>(shbin_size_));
        if (!dvlb_) {
            shutdown();
            return false;
        }
        shaderProgramInit(&program_);
        shaderProgramSetVsh(&program_, &dvlb_->DVLE[0]);
        C3D_BindProgram(&program_);
        proj_loc_ = shaderInstanceGetUniformLocation(program_.vertexShader, "projection");
    }

    AttrInfo_Init(&attr_info_);
    AttrInfo_AddLoader(&attr_info_, 0, GPU_FLOAT, 3);  // v0: position
    AttrInfo_AddLoader(&attr_info_, 1, GPU_FLOAT, 4);  // v1: texcoord0.xy, texcoord1.zw
    AttrInfo_AddLoader(&attr_info_, 2, GPU_FLOAT, 4);  // v2: color/opacity
    C3D_SetAttrInfo(&attr_info_);

    vbo_capacity_ = kVboVertexCapacity;
    vbo_ = static_cast<Vertex2D*>(linearAlloc(vbo_capacity_ * sizeof(Vertex2D)));
    if (!vbo_) {
        shutdown();
        return false;
    }
    BufInfo_Init(&buf_info_);
    BufInfo_Add(&buf_info_, vbo_, sizeof(Vertex2D), 3, 0x210);
    C3D_SetBufInfo(&buf_info_);

    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);

    initialized_ = true;
    return true;
}

bool GraphicsCitro3DBackend::allocate_offscreen_targets(std::uint32_t virtual_w,
                                                        std::uint32_t virtual_h) {
    release_offscreen_targets();
    virtual_w_ = virtual_w;
    virtual_h_ = virtual_h;
    scene_pot_w_ = rgss::pica::next_pica_pot(virtual_w);
    scene_pot_h_ = rgss::pica::next_pica_pot(virtual_h);

    // Strictly bounded VRAM offscreen pair:
    // - scene_tex_: RGBA8 for crisp compositing + snap_to_rgba readback
    // - freeze_tex_: RGBA5551 (half VRAM footprint) for freeze/transition mask pass
    if (!C3D_TexInitVRAM(&scene_tex_, scene_pot_w_, scene_pot_h_, GPU_RGBA8)) {
        return false;
    }
    C3D_TexSetFilter(&scene_tex_, smooth_scaling_ ? GPU_LINEAR : GPU_NEAREST,
                     smooth_scaling_ ? GPU_LINEAR : GPU_NEAREST);
    C3D_TexSetWrap(&scene_tex_, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    scene_target_ = C3D_RenderTargetCreateFromTex(&scene_tex_, GPU_TEXFACE_2D, 0, -1);
    if (!scene_target_) {
        release_offscreen_targets();
        return false;
    }

    if (!C3D_TexInitVRAM(&freeze_tex_, scene_pot_w_, scene_pot_h_, GPU_RGBA5551)) {
        release_offscreen_targets();
        return false;
    }
    C3D_TexSetFilter(&freeze_tex_, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&freeze_tex_, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    freeze_target_ = C3D_RenderTargetCreateFromTex(&freeze_tex_, GPU_TEXFACE_2D, 0, -1);
    if (!freeze_target_) {
        release_offscreen_targets();
        return false;
    }

    // Top=0, bottom=pot_h places row 0 at the top of scene_tex_ (matching RGSS1 & PNG readback).
    // PICA200 texture sampling has v=1 at row 0, so draw quads invert V accordingly.
    Mtx_Ortho(&scene_proj_, 0.0f, static_cast<float>(scene_pot_w_),
              static_cast<float>(scene_pot_h_), 0.0f, -1.0f, 1.0f, true);
    viewport_ = pal::ViewportRect{0, 0, static_cast<std::int32_t>(virtual_w_),
                                  static_cast<std::int32_t>(virtual_h_)};
    scissor_rect_ = viewport_;
    has_freeze_ = false;
    return true;
}

void GraphicsCitro3DBackend::release_offscreen_targets() noexcept {
    if (freeze_target_) {
        C3D_RenderTargetDelete(freeze_target_);
        freeze_target_ = nullptr;
    }
    if (freeze_tex_.data) {
        C3D_TexDelete(&freeze_tex_);
        std::memset(&freeze_tex_, 0, sizeof(freeze_tex_));
    }
    if (scene_target_) {
        C3D_RenderTargetDelete(scene_target_);
        scene_target_ = nullptr;
    }
    if (scene_tex_.data) {
        C3D_TexDelete(&scene_tex_);
        std::memset(&scene_tex_, 0, sizeof(scene_tex_));
    }
}

void GraphicsCitro3DBackend::flush_pending_deletes() noexcept {
    if (pending_deletes_.empty()) return;
    for (C3D_Tex& tex : pending_deletes_) {
        if (tex.data) {
            C3D_TexDelete(&tex);
        }
    }
    pending_deletes_.clear();
}

std::size_t GraphicsCitro3DBackend::pending_delete_count() const noexcept {
    return pending_deletes_.size();
}

void GraphicsCitro3DBackend::shutdown() {
    if (initialized_) {
        C3D_FrameSync();
    }
    flush_pending_deletes();
    for (auto& kv : textures_) {
        C3D_TexDelete(&kv.second.tex);
    }
    textures_.clear();
    lru_.clear();
    metrics_.texture_count = 0;
    metrics_.texture_bytes_used = 0;

    if (has_hud_tex_) {
        C3D_TexDelete(&hud_tex_);
        std::memset(&hud_tex_, 0, sizeof(hud_tex_));
        has_hud_tex_ = false;
        hud_uploaded_ = false;
    }
    if (vbo_) {
        linearFree(vbo_);
        vbo_ = nullptr;
        vbo_capacity_ = 0;
    }
    if (dvlb_) {
        shaderProgramFree(&program_);
        DVLB_Free(dvlb_);
        dvlb_ = nullptr;
        proj_loc_ = -1;
    }
    release_offscreen_targets();
    if (bot_target_) {
        C3D_RenderTargetDelete(bot_target_);
        bot_target_ = nullptr;
    }
    if (top_target_) {
        C3D_RenderTargetDelete(top_target_);
        top_target_ = nullptr;
    }
    if (initialized_) {
        C3D_Fini();
        initialized_ = false;
    }
    batch_active_ = false;
    batch_vertex_count_ = 0;
    invalidate_gpu_state();
    in_frame_ = false;
}

void GraphicsCitro3DBackend::set_virtual_resolution(std::uint32_t width, std::uint32_t height) {
    if (!initialized_ || width == 0 || height == 0) return;
    if (width == virtual_w_ && height == virtual_h_) return;
    C3D_FrameSync();
    flush_pending_deletes();
    allocate_offscreen_targets(width, height);
}

void GraphicsCitro3DBackend::touch_lru(std::uint64_t id, TextureEntry& entry) {
    entry.last_used_frame = render_epoch_;
    lru_.erase(entry.lru_it);
    lru_.push_front(id);
    entry.lru_it = lru_.begin();
}

void GraphicsCitro3DBackend::evict_for_bytes(std::size_t incoming_bytes, bool force_one) {
    if (!in_frame_) {
        C3D_FrameSync();
        flush_pending_deletes();
    }
    bool forced_done = !force_one;
    auto should_continue = [&]() -> bool {
        if (lru_.empty()) return false;
        if (!forced_done) return true;
        if (budget_bytes_ > 0 && metrics_.texture_bytes_used + incoming_bytes > budget_bytes_) {
            return true;
        }
        if (!in_frame_) {
            const std::size_t lin_free = static_cast<std::size_t>(linearSpaceFree());
            if (lin_free < incoming_bytes + kLinearHeadroomFloorBytes) {
                return true;
            }
        }
        return false;
    };

    while (should_continue()) {
        // Prefer evicting textures not touched in the current render epoch.
        auto victim_lru = lru_.end();
        for (auto rit = lru_.rbegin(); rit != lru_.rend(); ++rit) {
            auto it = textures_.find(*rit);
            if (it != textures_.end() && it->second.last_used_frame < render_epoch_) {
                victim_lru = std::next(rit).base();
                break;
            }
        }
        if (victim_lru == lru_.end()) {
            // While mid-frame, evicting a texture used in the current epoch only
            // defers deletion until next frame while trashing active draw state.
            if (in_frame_ && force_one) {
                break;
            }
            victim_lru = std::prev(lru_.end());
        }
        const std::uint64_t victim_id = *victim_lru;
        lru_.erase(victim_lru);
        auto it = textures_.find(victim_id);
        if (it != textures_.end()) {
            if (in_frame_ && batch_active_ && batch_state_.texture_id == victim_id) {
                flush_quad_batch();
            }
            if (gpu_state_valid_ && gpu_state_.texture_id == victim_id) {
                gpu_state_valid_ = false;
            }
            metrics_.texture_bytes_used = (it->second.byte_size <= metrics_.texture_bytes_used)
                                              ? (metrics_.texture_bytes_used - it->second.byte_size)
                                              : 0;
            if (in_frame_) {
                pending_deletes_.push_back(it->second.tex);
            } else {
                C3D_TexDelete(&it->second.tex);
            }
            textures_.erase(it);
            ++metrics_.texture_evictions;
            forced_done = true;
        } else if (!forced_done) {
            forced_done = true;
        }
    }
    metrics_.texture_count = static_cast<std::uint32_t>(textures_.size());
}

pal::TextureHandle GraphicsCitro3DBackend::create_texture(const pal::BitmapDesc& desc,
                                                          const void* initial_data,
                                                          std::size_t data_size) {
    if (!initialized_ || desc.width == 0 || desc.height == 0 ||
        desc.width > pal::TexPicaHeader::kMaxPageDimension ||
        desc.height > pal::TexPicaHeader::kMaxPageDimension) {
        return {};
    }
    const std::uint16_t w_pot = rgss::pica::next_pica_pot(desc.width);
    const std::uint16_t h_pot = rgss::pica::next_pica_pot(desc.height);
    const std::size_t tex_bytes = rgss::pica::calc_texture_bytes(w_pot, h_pot, desc.format);

    if (initial_data && data_size > 0 && !desc.pre_swizzled) {
        const std::size_t min_rgba =
            static_cast<std::size_t>(desc.width) * static_cast<std::size_t>(desc.height) * 4U;
        if (data_size < min_rgba) {
            return {};
        }
    }

    evict_for_bytes(tex_bytes);

    TextureEntry entry;
    entry.logical_w = desc.width;
    entry.logical_h = desc.height;
    entry.pot_w = w_pot;
    entry.pot_h = h_pot;
    entry.format = desc.format;
    entry.byte_size = tex_bytes;
    entry.packed = desc.pre_swizzled && initial_data && data_size == tex_bytes;
    entry.last_used_frame = render_epoch_;

    // C3D_TexInit allocates in linearAlloc FCRAM (never depleting the 6 MB VRAM pool).
    bool tex_ok = C3D_TexInit(&entry.tex, w_pot, h_pot, to_gpu_texcolor(desc.format));
    if (!tex_ok && !in_frame_) {
        while (!tex_ok && !lru_.empty()) {
            evict_for_bytes(tex_bytes, true);
            C3D_FrameSync();
            flush_pending_deletes();
            tex_ok = C3D_TexInit(&entry.tex, w_pot, h_pot, to_gpu_texcolor(desc.format));
        }
    } else if (!tex_ok) {
        // Mid-frame allocation failure: schedule one older-epoch texture for
        // deferred deletion so the next frame recovers linear headroom cleanly.
        evict_for_bytes(tex_bytes, true);
    }
    if (!tex_ok) {
        return {};
    }
    C3D_TexSetFilter(&entry.tex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&entry.tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);

    if (initial_data && data_size > 0 && entry.tex.data) {
        if (desc.pre_swizzled) {
            const std::size_t copy_bytes = std::min(tex_bytes, data_size);
            std::memcpy(entry.tex.data, initial_data, copy_bytes);
            if (copy_bytes < tex_bytes) {
                std::memset(static_cast<std::uint8_t*>(entry.tex.data) + copy_bytes, 0,
                            tex_bytes - copy_bytes);
            }
        } else {
            std::memset(entry.tex.data, 0, tex_bytes);
            const std::uint32_t row_stride = desc.width * 4U;
            rgss::pica::swizzle_rgba_region_to_pica(
                static_cast<const std::uint8_t*>(initial_data), row_stride, 0, 0, desc.width,
                desc.height, static_cast<std::uint8_t*>(entry.tex.data), w_pot, h_pot,
                desc.format);
        }
        GSPGPU_FlushDataCache(entry.tex.data, tex_bytes);
        C3D_TexFlush(&entry.tex);
    }

    const std::uint64_t id = next_handle_id_++;
    lru_.push_front(id);
    entry.lru_it = lru_.begin();
    textures_.emplace(id, std::move(entry));
    metrics_.texture_bytes_used += tex_bytes;
    metrics_.texture_count = static_cast<std::uint32_t>(textures_.size());
    return pal::TextureHandle{id};
}

bool GraphicsCitro3DBackend::update_texture_region(pal::TextureHandle handle,
                                                   const pal::ViewportRect& region,
                                                   const void* data,
                                                   std::size_t data_size,
                                                   std::uint32_t row_stride_bytes) {
    if (!initialized_ || !handle.valid() || !data || region.width <= 0 || region.height <= 0) {
        return false;
    }
    auto it = textures_.find(handle.id);
    if (it == textures_.end()) {
        return false;
    }
    TextureEntry& entry = it->second;
    if (in_frame_ && batch_active_ && batch_state_.texture_id == handle.id) {
        flush_quad_batch();
    }
    touch_lru(handle.id, entry);
    if (!entry.tex.data || entry.format == pal::PixelFormat::ETC1 ||
        entry.format == pal::PixelFormat::ETC1A4) {
        return false;
    }
    const std::int32_t x0 = std::max<std::int32_t>(0, region.x);
    const std::int32_t y0 = std::max<std::int32_t>(0, region.y);
    const std::int32_t x1 = std::min<std::int32_t>(static_cast<std::int32_t>(entry.logical_w),
                                                   region.x + region.width);
    const std::int32_t y1 = std::min<std::int32_t>(static_cast<std::int32_t>(entry.logical_h),
                                                   region.y + region.height);
    if (x1 <= x0 || y1 <= y0) return true;

    const std::uint32_t stride = row_stride_bytes ? row_stride_bytes
                                                  : static_cast<std::uint32_t>(region.width) * 4U;
    const std::size_t needed =
        static_cast<std::size_t>(y1 - region.y - 1) * stride +
        static_cast<std::size_t>(x1 - region.x) * 4U;
    if (needed > data_size) {
        return false;
    }

    const auto* src = static_cast<const std::uint8_t*>(data) +
                      static_cast<std::size_t>(y0 - region.y) * stride +
                      static_cast<std::size_t>(x0 - region.x) * 4U;
    rgss::pica::swizzle_rgba_region_to_pica(
        src, stride, static_cast<std::uint32_t>(x0), static_cast<std::uint32_t>(y0),
        static_cast<std::uint32_t>(x1 - x0), static_cast<std::uint32_t>(y1 - y0),
        static_cast<std::uint8_t*>(entry.tex.data), entry.pot_w, entry.pot_h, entry.format);
    GSPGPU_FlushDataCache(entry.tex.data, entry.byte_size);
    C3D_TexFlush(&entry.tex);
    return true;
}

void GraphicsCitro3DBackend::destroy_texture(pal::TextureHandle handle) {
    if (!handle.valid()) return;
    auto it = textures_.find(handle.id);
    if (it != textures_.end()) {
        if (in_frame_ && batch_active_ && batch_state_.texture_id == handle.id) {
            flush_quad_batch();
        }
        if (gpu_state_valid_ && gpu_state_.texture_id == handle.id) {
            gpu_state_valid_ = false;
        }
        lru_.erase(it->second.lru_it);
        metrics_.texture_bytes_used = (it->second.byte_size <= metrics_.texture_bytes_used)
                                          ? (metrics_.texture_bytes_used - it->second.byte_size)
                                          : 0;
        if (in_frame_) {
            pending_deletes_.push_back(it->second.tex);
        } else if (initialized_) {
            C3D_FrameSync();
            flush_pending_deletes();
            C3D_TexDelete(&it->second.tex);
        } else {
            C3D_TexDelete(&it->second.tex);
        }
        textures_.erase(it);
        metrics_.texture_count = static_cast<std::uint32_t>(textures_.size());
    }
}

bool GraphicsCitro3DBackend::texture_alive(pal::TextureHandle handle) const {
    return handle.valid() && textures_.find(handle.id) != textures_.end();
}

const std::uint8_t* GraphicsCitro3DBackend::packed_texture_data(
    pal::TextureHandle handle, std::size_t size) const {
    const auto it = textures_.find(handle.id);
    if (it == textures_.end() || !it->second.packed || it->second.byte_size != size) {
        return nullptr;
    }
    // Sampled textures are allocated in CPU-visible linear RAM. They are
    // never GPU render targets, so there is no framebuffer readback here.
    return static_cast<const std::uint8_t*>(it->second.tex.data);
}

void GraphicsCitro3DBackend::begin_frame() {
    if (!initialized_) return;
    vbo_cursor_ = 0;
    vbo_flush_cursor_ = 0;
    batch_active_ = false;
    batch_start_ = 0;
    batch_vertex_count_ = 0;
    invalidate_gpu_state();
    metrics_.draw_calls = 0;
    in_frame_ = C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    if (!in_frame_) return;
    ++render_epoch_;
    flush_pending_deletes();

    C3D_RenderTargetClear(scene_target_, C3D_CLEAR_COLOR, 0x000000FFU, 0);
    C3D_FrameDrawOn(scene_target_);
    C3D_SetViewport(0, 0, scene_pot_w_, scene_pot_h_);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    scissor_enabled_ = false;
    scissor_state_valid_ = true;
    if (dvlb_) {
        C3D_BindProgram(&program_);
    }
    if (proj_loc_ >= 0) {
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, proj_loc_, &scene_proj_);
    }
    C3D_SetAttrInfo(&attr_info_);
    C3D_SetBufInfo(&buf_info_);
}

void GraphicsCitro3DBackend::invalidate_gpu_state() noexcept {
    gpu_state_valid_ = false;
    scissor_state_valid_ = false;
}

void GraphicsCitro3DBackend::reset_tev_passthrough() {
    C3D_TexEnvBufUpdate(0, 0);
    for (int i = 0; i < 6; ++i) {
        C3D_TexEnv* env = C3D_GetTexEnv(i);
        C3D_TexEnvInit(env);
    }
}

void GraphicsCitro3DBackend::configure_blend(pal::BlendType blend_type) {
    switch (blend_type) {
        case pal::BlendType::Additive:
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_ZERO, GPU_ONE);
            break;
        case pal::BlendType::Subtractive:
            C3D_AlphaBlend(GPU_BLEND_REVERSE_SUBTRACT, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE,
                           GPU_ZERO, GPU_ONE);
            break;
        case pal::BlendType::Normal:
        default:
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                           GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
            break;
    }
}

void GraphicsCitro3DBackend::configure_tev_for_cmd(const pal::SpriteDrawCmd& cmd) {
    reset_tev_passthrough();

    // Stage 0: Sample base texture * vertex color/opacity.
    C3D_TexEnv* s0 = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(s0, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(s0, C3D_Both, GPU_MODULATE);

    const float gray = std::clamp(cmd.tone[3], 0.0f, 1.0f);
    const float tr = std::clamp(cmd.tone[0], -1.0f, 1.0f);
    const float tg = std::clamp(cmd.tone[1], -1.0f, 1.0f);
    const float tb = std::clamp(cmd.tone[2], -1.0f, 1.0f);
    const bool has_tone = (gray > 0.001f || std::fabs(tr) > 0.001f || std::fabs(tg) > 0.001f ||
                           std::fabs(tb) > 0.001f);
    const float ca = std::clamp(cmd.color[3], 0.0f, 1.0f);
    const bool has_color = (ca > 0.001f);

    if (!has_tone) {
        if (has_color) {
            // Stage 1: RGSS1 Color/flash lerp(rgb, color.rgb, color.a).
            C3D_TexEnv* s1 = C3D_GetTexEnv(1);
            C3D_TexEnvSrc(s1, C3D_RGB, GPU_CONSTANT, GPU_PREVIOUS, GPU_CONSTANT);
            C3D_TexEnvOpRgb(s1, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR,
                            GPU_TEVOP_RGB_SRC_ALPHA);
            C3D_TexEnvFunc(s1, C3D_RGB, GPU_INTERPOLATE);
            C3D_TexEnvSrc(s1, C3D_Alpha, GPU_PREVIOUS);
            C3D_TexEnvFunc(s1, C3D_Alpha, GPU_REPLACE);
            C3D_TexEnvColor(s1, pack_tev_color(cmd.color[0], cmd.color[1], cmd.color[2], ca));
        }
        return;
    }

    int next_stage = 1;
    if (gray > 0.001f) {
        // Save Stage 0 output into TexEnvBuf so Stage 3 can interpolate between original & luma.
        C3D_TexEnvBufUpdate(C3D_RGB, BIT(0));

        // Stage 1: Bias [0,1] -> [0.5,1.0] so DOT3 computes unsigned dot(rgb, luma) without clamp.
        C3D_TexEnv* s1 = C3D_GetTexEnv(1);
        C3D_TexEnvSrc(s1, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, GPU_CONSTANT);
        C3D_TexEnvFunc(s1, C3D_RGB, GPU_MULTIPLY_ADD);
        C3D_TexEnvSrc(s1, C3D_Alpha, GPU_PREVIOUS);
        C3D_TexEnvFunc(s1, C3D_Alpha, GPU_REPLACE);
        C3D_TexEnvColor(s1, pack_tev_color(0.5f, 0.5f, 0.5f, 0.5f));

        // Stage 2: DOT3_RGB(0.5*rgb + 0.5, 0.5 + 0.5*luma) = dot(rgb, (0.299, 0.587, 0.114)).
        C3D_TexEnv* s2 = C3D_GetTexEnv(2);
        C3D_TexEnvSrc(s2, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT);
        C3D_TexEnvFunc(s2, C3D_RGB, GPU_DOT3_RGB);
        C3D_TexEnvSrc(s2, C3D_Alpha, GPU_PREVIOUS);
        C3D_TexEnvFunc(s2, C3D_Alpha, GPU_REPLACE);
        // 166, 203, 143 => signed deltas (38 + 75 + 15) = 128 exactly for [0,1] luma.
        C3D_TexEnvColor(s2, pack_tev_color(166.0f / 255.0f, 203.0f / 255.0f, 143.0f / 255.0f, 1.0f));

        // Stage 3: Interpolate between luma (PREVIOUS) and original RGB (PREVIOUS_BUFFER).
        C3D_TexEnv* s3 = C3D_GetTexEnv(3);
        C3D_TexEnvSrc(s3, C3D_RGB, GPU_PREVIOUS, GPU_PREVIOUS_BUFFER, GPU_CONSTANT);
        C3D_TexEnvOpRgb(s3, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR,
                        GPU_TEVOP_RGB_SRC_ALPHA);
        C3D_TexEnvFunc(s3, C3D_RGB, GPU_INTERPOLATE);
        C3D_TexEnvSrc(s3, C3D_Alpha, GPU_PREVIOUS);
        C3D_TexEnvFunc(s3, C3D_Alpha, GPU_REPLACE);
        C3D_TexEnvColor(s3, pack_tev_color(0.0f, 0.0f, 0.0f, gray));

        next_stage = 4;
    }

    const float pos_r = std::max(0.0f, tr);
    const float pos_g = std::max(0.0f, tg);
    const float pos_b = std::max(0.0f, tb);
    const float neg_r = std::max(0.0f, -tr);
    const float neg_g = std::max(0.0f, -tg);
    const float neg_b = std::max(0.0f, -tb);
    const bool has_pos = (pos_r > 0.001f || pos_g > 0.001f || pos_b > 0.001f);
    const bool has_neg = (neg_r > 0.001f || neg_g > 0.001f || neg_b > 0.001f);

    // Reserve one TEV stage for RGSS1 Color/flash when active so positive/negative
    // Tone offsets and Color tint all fit cleanly (e.g. sunset Tone(60,-20,-40,0) + Color).
    const int tone_stage_limit = has_color ? 4 : 5;
    if (has_pos && next_stage <= tone_stage_limit) {
        C3D_TexEnv* sp = C3D_GetTexEnv(next_stage++);
        C3D_TexEnvSrc(sp, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT);
        C3D_TexEnvFunc(sp, C3D_RGB, GPU_ADD);
        C3D_TexEnvSrc(sp, C3D_Alpha, GPU_PREVIOUS);
        C3D_TexEnvFunc(sp, C3D_Alpha, GPU_REPLACE);
        C3D_TexEnvColor(sp, pack_tev_color(pos_r, pos_g, pos_b, 0.0f));
    }
    if (has_neg && next_stage <= tone_stage_limit) {
        C3D_TexEnv* sn = C3D_GetTexEnv(next_stage++);
        C3D_TexEnvSrc(sn, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT);
        C3D_TexEnvFunc(sn, C3D_RGB, GPU_SUBTRACT);
        C3D_TexEnvSrc(sn, C3D_Alpha, GPU_PREVIOUS);
        C3D_TexEnvFunc(sn, C3D_Alpha, GPU_REPLACE);
        C3D_TexEnvColor(sn, pack_tev_color(neg_r, neg_g, neg_b, 0.0f));
    }

    if (has_color && next_stage <= 5) {
        C3D_TexEnv* sc = C3D_GetTexEnv(next_stage);
        C3D_TexEnvSrc(sc, C3D_RGB, GPU_CONSTANT, GPU_PREVIOUS, GPU_CONSTANT);
        C3D_TexEnvOpRgb(sc, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR,
                        GPU_TEVOP_RGB_SRC_ALPHA);
        C3D_TexEnvFunc(sc, C3D_RGB, GPU_INTERPOLATE);
        C3D_TexEnvSrc(sc, C3D_Alpha, GPU_PREVIOUS);
        C3D_TexEnvFunc(sc, C3D_Alpha, GPU_REPLACE);
        C3D_TexEnvColor(sc, pack_tev_color(cmd.color[0], cmd.color[1], cmd.color[2], ca));
    }
}

void GraphicsCitro3DBackend::flush_vbo() noexcept {
    if (!vbo_ || vbo_cursor_ <= vbo_flush_cursor_) {
        return;
    }
    GSPGPU_FlushDataCache(vbo_ + vbo_flush_cursor_,
                          (vbo_cursor_ - vbo_flush_cursor_) * sizeof(Vertex2D));
    vbo_flush_cursor_ = vbo_cursor_;
}

void GraphicsCitro3DBackend::emit_quad_vertices(const Vertex2D verts[6]) {
    if (!dvlb_) {
        return;
    }
    if (!vbo_ || vbo_cursor_ + 6 > vbo_capacity_) {
        ++vbo_overflows_;
        C3D_ImmDrawBegin(GPU_TRIANGLES);
        for (int i = 0; i < 6; ++i) {
            C3D_ImmSendAttrib(verts[i].x, verts[i].y, verts[i].z, 1.0f);
            C3D_ImmSendAttrib(verts[i].u0, verts[i].v0, verts[i].u1, verts[i].v1);
            C3D_ImmSendAttrib(verts[i].r, verts[i].g, verts[i].b, verts[i].a);
        }
        C3D_ImmDrawEnd();
        return;
    }
    const std::size_t base = vbo_cursor_;
    std::memcpy(vbo_ + base, verts, 6 * sizeof(Vertex2D));
    vbo_cursor_ += 6;
    flush_vbo();
    C3D_DrawArrays(GPU_TRIANGLES, static_cast<int>(base), 6);
}

void GraphicsCitro3DBackend::flush_quad_batch() {
    if (!batch_active_ || batch_vertex_count_ == 0) {
        batch_active_ = false;
        batch_vertex_count_ = 0;
        return;
    }
    if (dvlb_ && vbo_) {
        flush_vbo();
        C3D_DrawArrays(GPU_TRIANGLES, static_cast<int>(batch_start_),
                       static_cast<int>(batch_vertex_count_));
        ++metrics_.draw_calls;
    }
    batch_active_ = false;
    batch_vertex_count_ = 0;
}

void GraphicsCitro3DBackend::set_viewport(const pal::ViewportRect& viewport) {
    viewport_ = viewport;
}

void GraphicsCitro3DBackend::set_scissor(bool enabled, const pal::ViewportRect& rect) {
    if (in_frame_ && scissor_state_valid_ && enabled == scissor_enabled_ &&
        (!enabled || (rect.x == scissor_rect_.x && rect.y == scissor_rect_.y &&
                      rect.width == scissor_rect_.width && rect.height == scissor_rect_.height))) {
        return;
    }
    if (in_frame_) {
        flush_quad_batch();
    }
    scissor_enabled_ = enabled;
    scissor_rect_ = rect;
    if (!in_frame_) return;
    scissor_state_valid_ = true;
    if (enabled) {
        const std::int32_t x0 = std::clamp<std::int32_t>(rect.x, 0, scene_pot_w_);
        const std::int32_t x1 = std::clamp<std::int32_t>(rect.x + rect.width, 0, scene_pot_w_);
        const std::int32_t y0 = std::clamp<std::int32_t>(rect.y, 0, scene_pot_h_);
        const std::int32_t y1 = std::clamp<std::int32_t>(rect.y + rect.height, 0, scene_pot_h_);
        if (x1 <= x0 || y1 <= y0) {
            C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 1, 1);
            return;
        }
        // Convert top-down virtual coords into PICA200 bottom-origin scissor coords.
        const u32 l = static_cast<u32>(x0);
        const u32 r = static_cast<u32>(x1);
        const u32 t = static_cast<u32>(scene_pot_h_ - y1);
        const u32 b = static_cast<u32>(scene_pot_h_ - y0);
        C3D_SetScissor(GPU_SCISSOR_NORMAL, l, t, r, b);
    } else {
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    }
}

void GraphicsCitro3DBackend::draw_quad(const pal::SpriteDrawCmd& cmd) {
    if (!in_frame_ || !cmd.texture.valid() || cmd.opacity == 0 || cmd.src_w <= 0.0f ||
        cmd.src_h <= 0.0f) {
        return;
    }
    auto it = textures_.find(cmd.texture.id);
    if (it == textures_.end()) {
        return;
    }
    TextureEntry& entry = it->second;
    touch_lru(cmd.texture.id, entry);

    float u0 = cmd.src_x / static_cast<float>(entry.pot_w);
    float u1 = (cmd.src_x + cmd.src_w) / static_cast<float>(entry.pot_w);
    // PICA200 textures have v=1 at memory row 0 (top of top-down PNG / TEX_PICA).
    const float v0 = 1.0f - (cmd.src_y / static_cast<float>(entry.pot_h));
    const float v1 = 1.0f - ((cmd.src_y + cmd.src_h) / static_cast<float>(entry.pot_h));
    if (cmd.mirror) {
        std::swap(u0, u1);
    }

    const double rad = static_cast<double>(cmd.angle_deg) * (kPi / 180.0);
    const double cos_a = std::cos(rad);
    const double sin_a = std::sin(rad);
    const double lx0 = -static_cast<double>(cmd.ox) * cmd.zoom_x;
    const double ly0 = -static_cast<double>(cmd.oy) * cmd.zoom_y;
    const double lx1 = (static_cast<double>(cmd.src_w) - cmd.ox) * cmd.zoom_x;
    const double ly1 = (static_cast<double>(cmd.src_h) - cmd.oy) * cmd.zoom_y;

    auto xf = [&](double lx, double ly, float u, float v) -> Vertex2D {
        return Vertex2D{
            static_cast<float>(cmd.dst_x + lx * cos_a + ly * sin_a),
            static_cast<float>(cmd.dst_y - lx * sin_a + ly * cos_a),
            0.0f,
            u,
            v,
            u,
            v,
            1.0f,
            1.0f,
            1.0f,
            static_cast<float>(cmd.opacity) / 255.0f,
        };
    };

    const Vertex2D tl = xf(lx0, ly0, u0, v0);
    const Vertex2D tr = xf(lx1, ly0, u1, v0);
    const Vertex2D bl = xf(lx0, ly1, u0, v1);
    const Vertex2D br = xf(lx1, ly1, u1, v1);
    const Vertex2D quad[6] = {tl, tr, br, tl, br, bl};

    const bool can_append_batch = batch_active_ && batch_state_.matches(cmd.texture.id, cmd) &&
                                  vbo_ != nullptr && (vbo_cursor_ + 6 <= vbo_capacity_);
    if (!can_append_batch) {
        flush_quad_batch();
        if (!gpu_state_valid_ || gpu_state_.texture_id != cmd.texture.id) {
            C3D_TexBind(0, &entry.tex);
        }
        if (!gpu_state_valid_ || gpu_state_.color != cmd.color || gpu_state_.tone != cmd.tone) {
            configure_tev_for_cmd(cmd);
        }
        if (!gpu_state_valid_ || gpu_state_.blend_type != cmd.blend_type) {
            configure_blend(cmd.blend_type);
        }
        gpu_state_.texture_id = cmd.texture.id;
        gpu_state_.blend_type = cmd.blend_type;
        gpu_state_.color = cmd.color;
        gpu_state_.tone = cmd.tone;
        gpu_state_valid_ = true;

        if (!vbo_ || vbo_cursor_ + 6 > vbo_capacity_) {
            emit_quad_vertices(quad);
            ++metrics_.draw_calls;
            return;
        }
        batch_state_ = gpu_state_;
        batch_start_ = vbo_cursor_;
        batch_vertex_count_ = 0;
        batch_active_ = true;
    }

    std::memcpy(vbo_ + vbo_cursor_, quad, 6 * sizeof(Vertex2D));
    vbo_cursor_ += 6;
    batch_vertex_count_ += 6;
}

void GraphicsCitro3DBackend::freeze_screen() {
    if (!initialized_ || in_frame_ || !scene_tex_.data || !freeze_target_) return;
    C3D_FrameSync();
    flush_pending_deletes();
    vbo_cursor_ = 0;
    vbo_flush_cursor_ = 0;
    if (!C3D_FrameBegin(C3D_FRAME_SYNCDRAW)) return;

    C3D_FrameDrawOn(freeze_target_);
    C3D_SetViewport(0, 0, scene_pot_w_, scene_pot_h_);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    if (dvlb_) {
        C3D_BindProgram(&program_);
    }
    if (proj_loc_ >= 0) {
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, proj_loc_, &scene_proj_);
    }
    C3D_SetAttrInfo(&attr_info_);
    C3D_SetBufInfo(&buf_info_);
    C3D_TexBind(0, &scene_tex_);
    reset_tev_passthrough();
    C3D_TexEnv* s0 = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(s0, C3D_Both, GPU_TEXTURE0);
    C3D_TexEnvFunc(s0, C3D_Both, GPU_REPLACE);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);

    const float u1 = static_cast<float>(virtual_w_) / static_cast<float>(scene_pot_w_);
    const float v0 = 1.0f;
    const float v1 = 1.0f - static_cast<float>(virtual_h_) / static_cast<float>(scene_pot_h_);
    const float w = static_cast<float>(virtual_w_);
    const float h = static_cast<float>(virtual_h_);
    const Vertex2D quad[6] = {
        {0.0f, 0.0f, 0.0f, 0.0f, v0, 0.0f, v0, 1.0f, 1.0f, 1.0f, 1.0f},
        {w, 0.0f, 0.0f, u1, v0, u1, v0, 1.0f, 1.0f, 1.0f, 1.0f},
        {w, h, 0.0f, u1, v1, u1, v1, 1.0f, 1.0f, 1.0f, 1.0f},
        {0.0f, 0.0f, 0.0f, 0.0f, v0, 0.0f, v0, 1.0f, 1.0f, 1.0f, 1.0f},
        {w, h, 0.0f, u1, v1, u1, v1, 1.0f, 1.0f, 1.0f, 1.0f},
        {0.0f, h, 0.0f, 0.0f, v1, 0.0f, v1, 1.0f, 1.0f, 1.0f, 1.0f},
    };
    emit_quad_vertices(quad);
    flush_vbo();
    C3D_FrameEnd(0);
    has_freeze_ = true;
}

void GraphicsCitro3DBackend::draw_transition(pal::TextureHandle mask_texture,
                                             float progress,
                                             std::uint32_t vague) {
    if (!in_frame_ || !has_freeze_) return;
    const float p = std::clamp(progress, 0.0f, 1.0f);
    if (p >= 1.0f) return;
    flush_quad_batch();
    invalidate_gpu_state();

    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_TexBind(0, &freeze_tex_);
    reset_tev_passthrough();

    float mu1 = 1.0f;
    float mv0 = 1.0f;
    float mv1 = 0.0f;
    auto it = mask_texture.valid() ? textures_.find(mask_texture.id) : textures_.end();
    if (it != textures_.end()) {
        touch_lru(mask_texture.id, it->second);
        C3D_TexBind(1, &it->second.tex);
        mu1 = static_cast<float>(it->second.logical_w) / static_cast<float>(it->second.pot_w);
        mv1 = 1.0f - static_cast<float>(it->second.logical_h) / static_cast<float>(it->second.pot_h);

        auto to_tev_scale = [](std::uint8_t s) noexcept -> GPU_TEVSCALE {
            if (s >= 4) return GPU_TEVSCALE_4;
            if (s >= 2) return GPU_TEVSCALE_2;
            return GPU_TEVSCALE_1;
        };

        // Stage 0: Bias mask RGB [0,1] -> [0.5,1.0] for unsigned Rec.601 DOT3 luma.
        C3D_TexEnv* s0 = C3D_GetTexEnv(0);
        C3D_TexEnvSrc(s0, C3D_RGB, GPU_TEXTURE1, GPU_CONSTANT, GPU_CONSTANT);
        C3D_TexEnvFunc(s0, C3D_RGB, GPU_MULTIPLY_ADD);
        C3D_TexEnvSrc(s0, C3D_Alpha, GPU_CONSTANT);
        C3D_TexEnvFunc(s0, C3D_Alpha, GPU_REPLACE);
        C3D_TexEnvColor(s0, pack_tev_color(0.5f, 0.5f, 0.5f, 1.0f));

        // Stage 1: Rec.601 luma of mask RGB into PREVIOUS.rgb.
        C3D_TexEnv* s1 = C3D_GetTexEnv(1);
        C3D_TexEnvSrc(s1, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT);
        C3D_TexEnvFunc(s1, C3D_RGB, GPU_DOT3_RGB);
        C3D_TexEnvSrc(s1, C3D_Alpha, GPU_CONSTANT);
        C3D_TexEnvFunc(s1, C3D_Alpha, GPU_REPLACE);
        C3D_TexEnvColor(s1, pack_tev_color(166.0f / 255.0f, 202.0f / 255.0f, 142.0f / 255.0f, 1.0f));

        // Stages 2..5: Emit frozen scene RGB from TEXTURE0 and compute exact
        // freeze_alpha = clamp((lum + v - p * (1 + v)) / v, 0, 1).
        const rgss::TransitionTevPlan plan = rgss::plan_transition_tev(p, vague);
        for (std::size_t i = 0; i < plan.stage_count; ++i) {
            const auto& st = plan.stages[i];
            C3D_TexEnv* env = C3D_GetTexEnv(static_cast<int>(2 + i));
            C3D_TexEnvSrc(env, C3D_RGB, (i == 0) ? GPU_TEXTURE0 : GPU_PREVIOUS);
            C3D_TexEnvFunc(env, C3D_RGB, GPU_REPLACE);

            if (i == 0) {
                C3D_TexEnvSrc(env, C3D_Alpha, GPU_PREVIOUS, GPU_CONSTANT);
                C3D_TexEnvOpAlpha(env, GPU_TEVOP_A_SRC_R, GPU_TEVOP_A_SRC_ALPHA);
                C3D_TexEnvFunc(env, C3D_Alpha,
                               (st.op == rgss::TransitionTevAlphaStage::Op::Add)
                                   ? GPU_ADD
                                   : GPU_SUBTRACT);
                C3D_TexEnvColor(env, pack_tev_color(1.0f, 1.0f, 1.0f, st.const_alpha));
            } else if (st.op == rgss::TransitionTevAlphaStage::Op::Modulate) {
                C3D_TexEnvSrc(env, C3D_Alpha, GPU_PREVIOUS, GPU_CONSTANT);
                C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);
                C3D_TexEnvColor(env, pack_tev_color(1.0f, 1.0f, 1.0f, st.const_alpha));
            } else {
                C3D_TexEnvSrc(env, C3D_Alpha, GPU_PREVIOUS);
                C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
            }
            C3D_TexEnvScale(env, C3D_Alpha, to_tev_scale(st.scale));
        }
    } else {
        C3D_TexEnv* s0 = C3D_GetTexEnv(0);
        C3D_TexEnvSrc(s0, C3D_RGB, GPU_TEXTURE0);
        C3D_TexEnvFunc(s0, C3D_RGB, GPU_REPLACE);
        C3D_TexEnvSrc(s0, C3D_Alpha, GPU_CONSTANT);
        C3D_TexEnvFunc(s0, C3D_Alpha, GPU_REPLACE);
        C3D_TexEnvColor(s0, pack_tev_color(1.0f, 1.0f, 1.0f, 1.0f - p));
    }

    configure_blend(pal::BlendType::Normal);
    const float u1 = static_cast<float>(virtual_w_) / static_cast<float>(scene_pot_w_);
    const float v0 = 1.0f;
    const float v1 = 1.0f - static_cast<float>(virtual_h_) / static_cast<float>(scene_pot_h_);
    const float w = static_cast<float>(virtual_w_);
    const float h = static_cast<float>(virtual_h_);
    const Vertex2D quad[6] = {
        {0.0f, 0.0f, 0.0f, 0.0f, v0, 0.0f, mv0, 1.0f, 1.0f, 1.0f, 1.0f},
        {w, 0.0f, 0.0f, u1, v0, mu1, mv0, 1.0f, 1.0f, 1.0f, 1.0f},
        {w, h, 0.0f, u1, v1, mu1, mv1, 1.0f, 1.0f, 1.0f, 1.0f},
        {0.0f, 0.0f, 0.0f, 0.0f, v0, 0.0f, mv0, 1.0f, 1.0f, 1.0f, 1.0f},
        {w, h, 0.0f, u1, v1, mu1, mv1, 1.0f, 1.0f, 1.0f, 1.0f},
        {0.0f, h, 0.0f, 0.0f, v1, 0.0f, mv1, 1.0f, 1.0f, 1.0f, 1.0f},
    };
    emit_quad_vertices(quad);
}

void GraphicsCitro3DBackend::blit_scene_to_top_screen() {
    C3D_RenderTargetClear(top_target_, C3D_CLEAR_COLOR, 0x000000FFU, 0);
    C3D_FrameDrawOn(top_target_);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    if (dvlb_) {
        C3D_BindProgram(&program_);
    }
    if (proj_loc_ >= 0) {
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, proj_loc_, &top_proj_);
    }
    C3D_SetAttrInfo(&attr_info_);
    C3D_SetBufInfo(&buf_info_);

    float dx = 0.0f;
    float dy = 0.0f;
    float dw = static_cast<float>(kTopScreenWidth);
    float dh = static_cast<float>(kTopScreenHeight);
    if (!stretch_top_screen_ && virtual_w_ > 0 && virtual_h_ > 0) {
        const float sx = dw / static_cast<float>(virtual_w_);
        const float sy = dh / static_cast<float>(virtual_h_);
        const float scale = std::min(sx, sy);
        dw = static_cast<float>(virtual_w_) * scale;
        dh = static_cast<float>(virtual_h_) * scale;
        dx = (static_cast<float>(kTopScreenWidth) - dw) * 0.5f;
        dy = (static_cast<float>(kTopScreenHeight) - dh) * 0.5f;
    }

    C3D_TexSetFilter(&scene_tex_, smooth_scaling_ ? GPU_LINEAR : GPU_NEAREST,
                     smooth_scaling_ ? GPU_LINEAR : GPU_NEAREST);
    C3D_TexBind(0, &scene_tex_);
    reset_tev_passthrough();
    C3D_TexEnv* s0 = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(s0, C3D_Both, GPU_TEXTURE0);
    C3D_TexEnvFunc(s0, C3D_Both, GPU_REPLACE);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);

    const float u1 = static_cast<float>(virtual_w_) / static_cast<float>(scene_pot_w_);
    const float v0 = 1.0f;
    const float v1 = 1.0f - static_cast<float>(virtual_h_) / static_cast<float>(scene_pot_h_);
    const Vertex2D quad[6] = {
        {dx, dy, 0.0f, 0.0f, v0, 0.0f, v0, 1.0f, 1.0f, 1.0f, 1.0f},
        {dx + dw, dy, 0.0f, u1, v0, u1, v0, 1.0f, 1.0f, 1.0f, 1.0f},
        {dx + dw, dy + dh, 0.0f, u1, v1, u1, v1, 1.0f, 1.0f, 1.0f, 1.0f},
        {dx, dy, 0.0f, 0.0f, v0, 0.0f, v0, 1.0f, 1.0f, 1.0f, 1.0f},
        {dx + dw, dy + dh, 0.0f, u1, v1, u1, v1, 1.0f, 1.0f, 1.0f, 1.0f},
        {dx, dy + dh, 0.0f, 0.0f, v1, 0.0f, v1, 1.0f, 1.0f, 1.0f, 1.0f},
    };
    emit_quad_vertices(quad);
}

bool GraphicsCitro3DBackend::set_bottom_hud_rgba(const std::uint8_t* rgba,
                                                 std::uint32_t width,
                                                 std::uint32_t height) {
    if (!initialized_ || !has_hud_tex_ || !rgba || width == 0 || height == 0 ||
        width > kHudTexPotW || height > kHudTexPotH) {
        return false;
    }
    if (!in_frame_) {
        C3D_FrameSync();
    }
    const std::size_t tex_bytes =
        rgss::pica::calc_texture_bytes(kHudTexPotW, kHudTexPotH, pal::PixelFormat::RGBA5551);
    rgss::pica::swizzle_rgba_region_to_pica(
        rgba, width * 4U, 0, 0, width, height, static_cast<std::uint8_t*>(hud_tex_.data),
        kHudTexPotW, kHudTexPotH, pal::PixelFormat::RGBA5551);
    GSPGPU_FlushDataCache(hud_tex_.data, tex_bytes);
    C3D_TexFlush(&hud_tex_);
    hud_uploaded_ = true;
    return true;
}

void GraphicsCitro3DBackend::clear_bottom_hud() noexcept {
    hud_uploaded_ = false;
}

void GraphicsCitro3DBackend::blit_bottom_hud() {
    if (!bot_target_) return;
    C3D_RenderTargetClear(bot_target_, C3D_CLEAR_COLOR, 0x0E1525FFU, 0);
    if (!has_hud_tex_ || !hud_uploaded_ || !dvlb_) {
        return;
    }
    C3D_FrameDrawOn(bot_target_);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_BindProgram(&program_);
    if (proj_loc_ >= 0) {
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, proj_loc_, &bot_proj_);
    }
    C3D_SetAttrInfo(&attr_info_);
    C3D_SetBufInfo(&buf_info_);
    C3D_TexBind(0, &hud_tex_);
    reset_tev_passthrough();
    C3D_TexEnv* s0 = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(s0, C3D_Both, GPU_TEXTURE0);
    C3D_TexEnvFunc(s0, C3D_Both, GPU_REPLACE);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);

    const float u1 = static_cast<float>(kBottomScreenWidth) / static_cast<float>(kHudTexPotW);
    const float v0 = 1.0f;
    const float v1 = 1.0f - static_cast<float>(kBottomScreenHeight) / static_cast<float>(kHudTexPotH);
    const float w = static_cast<float>(kBottomScreenWidth);
    const float h = static_cast<float>(kBottomScreenHeight);
    const Vertex2D quad[6] = {
        {0.0f, 0.0f, 0.0f, 0.0f, v0, 0.0f, v0, 1.0f, 1.0f, 1.0f, 1.0f},
        {w, 0.0f, 0.0f, u1, v0, u1, v0, 1.0f, 1.0f, 1.0f, 1.0f},
        {w, h, 0.0f, u1, v1, u1, v1, 1.0f, 1.0f, 1.0f, 1.0f},
        {0.0f, 0.0f, 0.0f, 0.0f, v0, 0.0f, v0, 1.0f, 1.0f, 1.0f, 1.0f},
        {w, h, 0.0f, u1, v1, u1, v1, 1.0f, 1.0f, 1.0f, 1.0f},
        {0.0f, h, 0.0f, 0.0f, v1, 0.0f, v1, 1.0f, 1.0f, 1.0f, 1.0f},
    };
    emit_quad_vertices(quad);
}

void GraphicsCitro3DBackend::end_frame() {
    if (!in_frame_) return;
    flush_quad_batch();
    invalidate_gpu_state();
    blit_scene_to_top_screen();
    blit_bottom_hud();
    flush_vbo();
    C3D_FrameEnd(0);
    in_frame_ = false;
}

void GraphicsCitro3DBackend::present() {
    if (!initialized_) return;
    ++metrics_.frame_count;
}

bool GraphicsCitro3DBackend::snap_to_rgba(std::vector<std::uint8_t>& out_rgba,
                                          std::uint32_t& out_width,
                                          std::uint32_t& out_height) {
    if (!initialized_ || !scene_tex_.data) {
        return false;
    }
    C3D_FrameSync();
    flush_pending_deletes();
    out_width = virtual_w_;
    out_height = virtual_h_;
    out_rgba.assign(static_cast<std::size_t>(virtual_w_) * virtual_h_ * 4U, 0);
    const std::size_t tex_bytes =
        rgss::pica::calc_texture_bytes(scene_pot_w_, scene_pot_h_, pal::PixelFormat::RGBA8888);
    return rgss::pica::unswizzle_pica_to_rgba(
        static_cast<const std::uint8_t*>(scene_tex_.data), tex_bytes, scene_pot_w_, scene_pot_h_,
        virtual_w_, virtual_h_, pal::PixelFormat::RGBA8888, out_rgba.data());
}

}  // namespace pocketxp::platform::n3ds

#else  // !__3DS__

namespace pocketxp::platform::n3ds {

GraphicsCitro3DBackend::GraphicsCitro3DBackend(const void*, std::size_t, std::size_t) {}
GraphicsCitro3DBackend::~GraphicsCitro3DBackend() = default;
bool GraphicsCitro3DBackend::init(std::uint32_t, std::uint32_t) { return false; }
void GraphicsCitro3DBackend::shutdown() {}
void GraphicsCitro3DBackend::begin_frame() {}
void GraphicsCitro3DBackend::end_frame() {}
void GraphicsCitro3DBackend::present() {}
pal::TextureHandle GraphicsCitro3DBackend::create_texture(const pal::BitmapDesc&,
                                                          const void*,
                                                          std::size_t) {
    return {};
}
bool GraphicsCitro3DBackend::update_texture_region(pal::TextureHandle,
                                                   const pal::ViewportRect&,
                                                   const void*,
                                                   std::size_t,
                                                   std::uint32_t) {
    return false;
}
void GraphicsCitro3DBackend::destroy_texture(pal::TextureHandle) {}
bool GraphicsCitro3DBackend::texture_alive(pal::TextureHandle) const { return false; }
const std::uint8_t* GraphicsCitro3DBackend::packed_texture_data(pal::TextureHandle,
                                                               std::size_t) const {
    return nullptr;
}
void GraphicsCitro3DBackend::draw_quad(const pal::SpriteDrawCmd&) {}
void GraphicsCitro3DBackend::set_viewport(const pal::ViewportRect&) {}
void GraphicsCitro3DBackend::set_scissor(bool, const pal::ViewportRect&) {}
void GraphicsCitro3DBackend::freeze_screen() {}
void GraphicsCitro3DBackend::draw_transition(pal::TextureHandle, float, std::uint32_t) {}
bool GraphicsCitro3DBackend::snap_to_rgba(std::vector<std::uint8_t>&,
                                          std::uint32_t&,
                                          std::uint32_t&) {
    return false;
}
void GraphicsCitro3DBackend::set_virtual_resolution(std::uint32_t, std::uint32_t) {}
bool GraphicsCitro3DBackend::set_bottom_hud_rgba(const std::uint8_t*,
                                                 std::uint32_t,
                                                 std::uint32_t) {
    return false;
}
void GraphicsCitro3DBackend::clear_bottom_hud() noexcept {}
std::size_t GraphicsCitro3DBackend::pending_delete_count() const noexcept { return 0; }

}  // namespace pocketxp::platform::n3ds

#endif
