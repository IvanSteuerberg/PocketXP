// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "pocketxp/pal/graphics.hpp"
#include "pocketxp/rgss/color.hpp"
#include "pocketxp/rgss/font.hpp"
#include "pocketxp/rgss/rect.hpp"
#include "pocketxp/rgss/tone.hpp"

namespace pocketxp::rgss {

class FontManager {
public:
    FontManager();
    ~FontManager();

    FontManager(const FontManager&) = delete;
    FontManager& operator=(const FontManager&) = delete;

    // Registers a TrueType/OpenType font from disk or memory under the given logical family name.
    bool register_font_file(const std::string& family_name, const std::string& path);
    bool register_font_memory(const std::string& family_name,
                              const std::uint8_t* data,
                              std::size_t size);
    void unregister_font(const std::string& family_name);
    void clear();

    bool has_truetype_fonts() const noexcept;
    std::size_t cached_glyph_count() const noexcept;

    struct GlyphBitmap {
        std::int32_t width = 0;
        std::int32_t height = 0;
        std::int32_t bearing_x = 0;
        std::int32_t bearing_y = 0;
        std::int32_t advance_x = 0;
        std::vector<std::uint8_t> coverage;  // width * height, 0..255
    };

    // Measures text dimensions in pixels using FreeType when available or the built-in fallback.
    Rect measure_text(const Font& font, const std::string& text);

    // Rasterizes a single Unicode codepoint into a grayscale coverage bitmap.
    bool render_glyph(const Font& font, std::uint32_t codepoint, GlyphBitmap& out,
                      std::int32_t& out_ascent, std::int32_t& out_line_height);

    static FontManager& global();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct BitmapPage {
    std::uint16_t col = 0;
    std::uint16_t row = 0;
    std::uint32_t src_x = 0;
    std::uint32_t src_y = 0;
    std::uint16_t logical_w = 0;
    std::uint16_t logical_h = 0;
    std::uint16_t pot_w = 0;
    std::uint16_t pot_h = 0;
    pal::PixelFormat format = pal::PixelFormat::RGBA8888;
    bool pre_swizzled = false;
    bool dirty = false;
    Rect dirty_rect{};
    // Byte size of the packed TEX_PICA payload; survives CPU-side release so
    // on-demand reloads can validate what the loader returns.
    std::uint32_t payload_bytes = 0;
    std::vector<std::uint8_t> raw_bytes;  // Static packed TEX_PICA bytes prior to CoW promotion.
    pal::TextureHandle handle{};
};

// Hybrid RGSS1 Bitmap with 2D grid pagination (<=1024x1024 pages for PICA200).
// Supports both mutable linear RGBA8 pixel buffers and lazy static TEX_PICA packed pages
// with copy-on-write promotion on mutation.
class Bitmap {
public:
    Bitmap() = default;
    Bitmap(std::int32_t width, std::int32_t height, pal::IGraphicsBackend* backend = nullptr);
    ~Bitmap();

    Bitmap(Bitmap&& other) noexcept;
    Bitmap& operator=(Bitmap&& other) noexcept;
    Bitmap(const Bitmap&) = delete;
    Bitmap& operator=(const Bitmap&) = delete;

    static std::unique_ptr<Bitmap> from_rgba(const std::uint8_t* rgba,
                                             std::uint32_t width,
                                             std::uint32_t height,
                                             pal::IGraphicsBackend* backend = nullptr);
    static std::unique_ptr<Bitmap> load_memory(const std::uint8_t* data,
                                               std::size_t size,
                                               pal::IGraphicsBackend* backend = nullptr,
                                               std::string* error = nullptr);
    static std::unique_ptr<Bitmap> load_file(const std::string& path,
                                             pal::IGraphicsBackend* backend = nullptr,
                                             std::string* error = nullptr);
    // A view whose owner keeps even a temporary linear-RAM allocation alive
    // through one upload or CPU read. Nothing pins that allocation afterwards.
    struct PackedPageData {
        std::shared_ptr<const std::uint8_t> bytes;
        std::size_t size = 0;
    };
    using PackedPageLoader = std::function<PackedPageData(std::size_t)>;
    // Optional single-pass batch streamer for multi-page compressed TEX_PICA
    // reloads (avoids O(N^2) LZ4 rescanning while keeping peak RAM to 1 page).
    using PackedPageCallback =
        std::function<bool(std::size_t page_index, const std::uint8_t* data, std::size_t size)>;
    using PackedPageBatchVisitor =
        std::function<bool(const std::size_t* page_indices,
                           std::size_t count,
                           const PackedPageCallback& on_page)>;

    // Creates a lazy static packed bitmap backed by PXP v1 TEX_PICA pre-swizzled pages.
    // Supports arbitrary 2D grids (e.g., 48k px wide strips or 24k px tall tilesets).
    static std::unique_ptr<Bitmap> from_tex_pica(
        const pal::TexPicaHeader& header,
        const std::vector<pal::TexPageDesc>& page_descs,
        std::vector<std::vector<std::uint8_t>> page_payloads,
        pal::IGraphicsBackend* backend = nullptr,
        PackedPageLoader loader = nullptr,
        PackedPageBatchVisitor batch_visitor = nullptr);

    void attach_backend(pal::IGraphicsBackend* backend);
    void detach_backend() noexcept;

    void dispose() noexcept;
    bool disposed() const noexcept { return disposed_; }

    std::int32_t width() const noexcept { return width_; }
    std::int32_t height() const noexcept { return height_; }
    Rect rect() const noexcept { return Rect(0, 0, width_, height_); }
    // RGSS1 / mkxp-z extension: true when either dimension exceeds 1024 px.
    bool mega() const noexcept {
        return width_ > pal::TexPicaHeader::kMaxPageDimension ||
               height_ > pal::TexPicaHeader::kMaxPageDimension;
    }
    bool is_static_packed() const noexcept { return static_packed_; }

    // Bytes of packed page payloads currently resident on the CPU side (test hook).
    std::size_t resident_packed_bytes() const noexcept;

    Font& font() noexcept { return font_; }
    const Font& font() const noexcept { return font_; }
    void set_font(const Font& f) { font_ = f; }

    std::uint16_t page_cols() const noexcept { return page_cols_; }
    std::uint16_t page_rows() const noexcept { return page_rows_; }
    std::uint16_t page_stride_x() const noexcept { return page_stride_x_; }
    std::uint16_t page_stride_y() const noexcept { return page_stride_y_; }
    const std::vector<BitmapPage>& pages() const noexcept { return pages_; }
    const BitmapPage* page_at(std::uint16_t col, std::uint16_t row) const noexcept;

    // Core RGSS1 pixel manipulation methods (promote static packed bitmaps copy-on-write).
    bool blt(std::int32_t x,
             std::int32_t y,
             const Bitmap& src,
             const Rect& src_rect,
             std::int32_t opacity = 255);
    bool stretch_blt(const Rect& dest_rect,
                     const Bitmap& src,
                     const Rect& src_rect,
                     std::int32_t opacity = 255);
    void fill_rect(std::int32_t x,
                   std::int32_t y,
                   std::int32_t w,
                   std::int32_t h,
                   const Color& color);
    void fill_rect(const Rect& rect, const Color& color) {
        fill_rect(rect.x, rect.y, rect.width, rect.height, color);
    }
    void gradient_fill_rect(std::int32_t x,
                            std::int32_t y,
                            std::int32_t w,
                            std::int32_t h,
                            const Color& color1,
                            const Color& color2,
                            bool vertical = false);
    void gradient_fill_rect(const Rect& rect,
                            const Color& color1,
                            const Color& color2,
                            bool vertical = false) {
        gradient_fill_rect(rect.x, rect.y, rect.width, rect.height, color1, color2, vertical);
    }
    void clear();
    void clear_rect(std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h);
    void clear_rect(const Rect& rect) { clear_rect(rect.x, rect.y, rect.width, rect.height); }

    Color get_pixel(std::int32_t x, std::int32_t y) const;
    void set_pixel(std::int32_t x, std::int32_t y, const Color& color);

    void hue_change(double degrees);
    void blur();
    void radial_blur(double angle_deg, std::int32_t division);

    // mkxp-z extensions: direct raw RGBA8 byte access.
    std::vector<std::uint8_t> raw_data() const;
    bool set_raw_data(const std::uint8_t* data, std::size_t size);
    const std::uint8_t* mutable_pixels() const noexcept {
        return static_packed_ ? nullptr : pixels_.data();
    }

    // Text rendering via FreeType2 (with built-in synthetic 8x16 fallback font).
    void draw_text(std::int32_t x,
                   std::int32_t y,
                   std::int32_t w,
                   std::int32_t h,
                   const std::string& text,
                   std::int32_t align = 0,
                   FontManager* font_manager = nullptr);
    void draw_text(const Rect& rect,
                   const std::string& text,
                   std::int32_t align = 0,
                   FontManager* font_manager = nullptr) {
        draw_text(rect.x, rect.y, rect.width, rect.height, text, align, font_manager);
    }
    Rect text_size(const std::string& text, FontManager* font_manager = nullptr) const;

    // Monotonic revision counter incremented on every CPU pixel mutation.
    std::uint64_t revision() const noexcept { return revision_; }

    // Marks a logical region dirty across overlapping pages.
    void mark_dirty(const Rect& region);
    // Ensures all pages intersecting the given rect (or all pages if nullptr) are uploaded.
    void sync_to_backend(pal::IGraphicsBackend& backend, const Rect* region = nullptr);
    // Releases GPU texture handles without discarding CPU pixels or packed payload bytes.
    void release_gpu_textures() noexcept;

    // Emits one SpriteDrawCmd per overlapping 2D page for the given logical source rectangle.
    void emit_paged_quads(const Rect& src_rect,
                          float dst_x,
                          float dst_y,
                          float ox,
                          float oy,
                          float zoom_x,
                          float zoom_y,
                          float angle_deg,
                          bool mirror,
                          std::uint8_t opacity,
                          pal::BlendType blend_type,
                          const std::array<float, 4>& color,
                          const std::array<float, 4>& tone,
                          std::int32_t z,
                          pal::IGraphicsBackend& backend,
                          std::vector<pal::SpriteDrawCmd>& out_cmds);

private:
    void init_mutable_grid(std::int32_t width, std::int32_t height);
    bool ensure_mutable();
    std::vector<std::uint8_t> decode_all_to_rgba() const;
    std::vector<std::uint8_t> decode_region(const Rect& region) const;
    bool upload_page(BitmapPage& page, pal::IGraphicsBackend& backend);
    const std::uint8_t* packed_page_bytes(std::size_t index, PackedPageData& scratch) const;
    static void union_rect(Rect& dst, const Rect& add) noexcept;

    std::int32_t width_ = 0;
    std::int32_t height_ = 0;
    std::uint16_t page_cols_ = 0;
    std::uint16_t page_rows_ = 0;
    std::uint16_t page_stride_x_ = 0;
    std::uint16_t page_stride_y_ = 0;
    bool static_packed_ = false;
    bool disposed_ = true;
    std::uint64_t revision_ = 1;
    Font font_{};
    PackedPageLoader packed_page_loader_;
    PackedPageBatchVisitor packed_page_batch_visitor_;
    std::vector<std::uint8_t> pixels_;  // Tightly packed RGBA8 (width_ * height_ * 4).
    std::vector<BitmapPage> pages_;
    pal::IGraphicsBackend* bound_backend_ = nullptr;
};

}  // namespace pocketxp::rgss
