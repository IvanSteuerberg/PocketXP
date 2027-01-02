// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pocketxp::pal {

// Binary-compatible with PXP v1 TEX_PICA pixel_format encoding.
enum class PixelFormat : std::uint8_t {
    ETC1 = 0,
    ETC1A4 = 1,
    RGBA5551 = 2,
    RGBA4444 = 3,
    RGBA8888 = 4,
};

// Matches RGSS1 Sprite#blend_type values.
enum class BlendType : std::uint8_t {
    Normal = 0,
    Additive = 1,
    Subtractive = 2,
};

struct TexPageDesc {
    std::uint16_t page_w_pot = 0;
    std::uint16_t page_h_pot = 0;
    std::uint16_t logical_w = 0;
    std::uint16_t logical_h = 0;
    std::uint32_t byte_size = 0;
};

struct TexPicaHeader {
    static constexpr std::uint16_t kMaxPageDimension = 1024;

    std::uint16_t orig_width = 0;
    std::uint16_t orig_height = 0;
    std::uint16_t page_count = 0;
    std::uint16_t page_cols = 0;
    std::uint16_t page_rows = 0;
    std::uint16_t page_stride_x = 0;
    std::uint16_t page_stride_y = 0;
    PixelFormat pixel_format = PixelFormat::RGBA8888;
    std::uint8_t flags = 0;
};

struct TextureHandle {
    std::uint64_t id = 0;

    constexpr bool valid() const noexcept { return id != 0; }
    constexpr explicit operator bool() const noexcept { return valid(); }
    constexpr bool operator==(const TextureHandle& other) const noexcept { return id == other.id; }
    constexpr bool operator!=(const TextureHandle& other) const noexcept { return id != other.id; }
};

struct BitmapDesc {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    PixelFormat format = PixelFormat::RGBA8888;
    bool pre_swizzled = false;
    bool mutable_cpu = false;
};

struct ViewportRect {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
};

// Draw command submitted to the backend compositor for Sprite/Plane/Window/Tilemap quads.
// color: RGBA tint normalized to [0.0, 1.0].
// tone: RGB offset normalized to [-1.0, 1.0], gray mix factor in [0.0, 1.0].
struct SpriteDrawCmd {
    TextureHandle texture{};
    float src_x = 0.0f;
    float src_y = 0.0f;
    float src_w = 0.0f;
    float src_h = 0.0f;
    float dst_x = 0.0f;
    float dst_y = 0.0f;
    float ox = 0.0f;
    float oy = 0.0f;
    float zoom_x = 1.0f;
    float zoom_y = 1.0f;
    float angle_deg = 0.0f;
    bool mirror = false;
    std::uint8_t opacity = 255;
    BlendType blend_type = BlendType::Normal;
    std::array<float, 4> color = {0.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 4> tone = {0.0f, 0.0f, 0.0f, 0.0f};
    std::int32_t bush_depth = 0;
    std::uint8_t bush_opacity = 128;
    std::int32_t z = 0;
};

// One cell in a 2D paginated texture grid (each page <= 1024x1024 on 3DS PICA200).
// Supports both tall tilesets and wide horizontal animation strips.
struct TilemapPage {
    TextureHandle texture{};
    TexPageDesc desc{};
    std::uint16_t col = 0;
    std::uint16_t row = 0;
    std::uint32_t src_x_offset = 0;
    std::uint32_t src_y_offset = 0;
};

struct GraphicsMetrics {
    std::uint64_t frame_count = 0;
    double fps = 0.0;
    double last_frame_ms = 0.0;
    std::uint32_t draw_calls = 0;
    std::uint32_t texture_count = 0;
    std::size_t texture_bytes_used = 0;
    std::size_t texture_bytes_budget = 0;
    std::uint64_t texture_evictions = 0;
};

class IGraphicsBackend {
public:
    virtual ~IGraphicsBackend() = default;

    virtual bool init(std::uint32_t virtual_width, std::uint32_t virtual_height) = 0;
    virtual void shutdown() = 0;

    virtual void begin_frame() = 0;
    virtual void end_frame() = 0;
    virtual void present() = 0;

    virtual TextureHandle create_texture(const BitmapDesc& desc,
                                         const void* initial_data,
                                         std::size_t data_size) = 0;
    virtual bool update_texture_region(TextureHandle handle,
                                       const ViewportRect& region,
                                       const void* data,
                                       std::size_t data_size,
                                       std::uint32_t row_stride_bytes) = 0;
    virtual void destroy_texture(TextureHandle handle) = 0;
    // Returns true when `handle` still refers to a live GPU texture. Backends that evict
    // textures from an LRU pool override this so callers can detect stale handles.
    virtual bool texture_alive(TextureHandle handle) const { return handle.valid(); }

    // Optional read-only view of original pre-swizzled bytes in CPU-visible
    // texture memory. Valid only until the next backend mutation. Return null
    // for a missing handle, mismatched byte size or inaccessible storage.
    virtual const std::uint8_t* packed_texture_data(TextureHandle, std::size_t) const {
        return nullptr;
    }

    virtual void draw_quad(const SpriteDrawCmd& cmd) = 0;
    virtual void set_viewport(const ViewportRect& viewport) = 0;
    virtual void set_scissor(bool enabled, const ViewportRect& rect) = 0;

    virtual void freeze_screen() = 0;
    virtual void draw_transition(TextureHandle mask_texture,
                                 float progress,
                                 std::uint32_t vague) = 0;
    virtual bool snap_to_rgba(std::vector<std::uint8_t>& out_rgba,
                              std::uint32_t& out_width,
                              std::uint32_t& out_height) = 0;

    virtual GraphicsMetrics metrics() const = 0;
    virtual void set_virtual_resolution(std::uint32_t width, std::uint32_t height) = 0;

    // Optional native dual-screen support (e.g. Nintendo 3DS 320x240 bottom screen).
    // Single-screen platforms keep the default no-op implementation.
    virtual bool supports_bottom_screen() const noexcept { return false; }
    virtual bool present_bottom_screen_rgba(const std::uint8_t* rgba,
                                            std::uint32_t width,
                                            std::uint32_t height) {
        (void)rgba;
        (void)width;
        (void)height;
        return false;
    }
};

}  // namespace pocketxp::pal
