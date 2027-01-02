// SPDX-License-Identifier: MIT
#include <png.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "host/graphics_headless.hpp"
#include "image_decode.hpp"
#include "pocketxp/rgss/bitmap.hpp"
#include "pocketxp/rgss/pica_swizzle.hpp"
#include "pocketxp/rgss/scene.hpp"
#include "pocketxp/rgss/transition_tev.hpp"

using namespace pocketxp;
using namespace pocketxp::rgss;

namespace {

int g_failures = 0;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

bool near_color(const Color& c, int r, int g, int b, int a, int tol = 3) {
    return std::abs(static_cast<int>(std::lround(c.red())) - r) <= tol &&
           std::abs(static_cast<int>(std::lround(c.green())) - g) <= tol &&
           std::abs(static_cast<int>(std::lround(c.blue())) - b) <= tol &&
           std::abs(static_cast<int>(std::lround(c.alpha())) - a) <= tol;
}

void write_u16_le(std::vector<std::uint8_t>& buf, std::uint16_t v) {
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    buf.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void write_u32_le(std::vector<std::uint8_t>& buf, std::uint32_t v) {
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    buf.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    buf.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    buf.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

// Synthesizes a valid RGBA PNG in memory using libpng.
std::vector<std::uint8_t> make_synthetic_png(std::uint32_t w, std::uint32_t h,
                                             const std::vector<std::uint8_t>& rgba) {
    std::vector<std::uint8_t> out;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png_create_info_struct(png);
    png_set_write_fn(
        png, &out,
        [](png_structp p, png_bytep data, png_size_t len) {
            auto* v = static_cast<std::vector<std::uint8_t>*>(png_get_io_ptr(p));
            v->insert(v->end(), data, data + len);
        },
        [](png_structp) {});
    png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    std::vector<png_bytep> rows(h);
    for (std::uint32_t y = 0; y < h; ++y) {
        rows[y] = const_cast<png_bytep>(rgba.data() + static_cast<std::size_t>(y) * w * 4U);
    }
    png_write_image(png, rows.data());
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    return out;
}

// Synthesizes a 24-bit bottom-up or 32-bit top-down BMP.
std::vector<std::uint8_t> make_synthetic_bmp(std::uint32_t w, std::uint32_t h,
                                             std::uint16_t bpp, bool top_down) {
    const std::uint32_t row_stride = ((w * bpp + 31U) / 32U) * 4U;
    const std::uint32_t img_size = row_stride * h;
    std::vector<std::uint8_t> buf;
    buf.push_back('B');
    buf.push_back('M');
    write_u32_le(buf, 54 + img_size);
    write_u32_le(buf, 0);
    write_u32_le(buf, 54);
    write_u32_le(buf, 40);
    write_u32_le(buf, w);
    const std::int32_t signed_h = top_down ? -static_cast<std::int32_t>(h) : static_cast<std::int32_t>(h);
    std::uint32_t uh = 0;
    std::memcpy(&uh, &signed_h, 4);
    write_u32_le(buf, uh);
    write_u16_le(buf, 1);
    write_u16_le(buf, bpp);
    write_u32_le(buf, 0);
    write_u32_le(buf, img_size);
    write_u32_le(buf, 2835);
    write_u32_le(buf, 2835);
    write_u32_le(buf, 0);
    write_u32_le(buf, 0);

    std::vector<std::uint8_t> pixels(img_size, 0);
    for (std::uint32_t sy = 0; sy < h; ++sy) {
        const std::uint32_t y = top_down ? sy : (h - 1U - sy);
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint8_t r = static_cast<std::uint8_t>(y == 0 ? 255 : 0);
            const std::uint8_t g = static_cast<std::uint8_t>(x == 1 ? 200 : 10);
            const std::uint8_t b = 50;
            const std::size_t off = sy * row_stride + x * (bpp / 8U);
            pixels[off + 0] = b;
            pixels[off + 1] = g;
            pixels[off + 2] = r;
            if (bpp == 32) pixels[off + 3] = 180;
        }
    }
    buf.insert(buf.end(), pixels.begin(), pixels.end());
    return buf;
}

// Synthesizes a minimal valid 2-frame 2x2 GIF89a with LZW code size 2 and transparency.
std::vector<std::uint8_t> make_synthetic_gif89a() {
    std::vector<std::uint8_t> buf = {'G', 'I', 'F', '8', '9', 'a'};
    buf.reserve(128);
    write_u16_le(buf, 2);
    write_u16_le(buf, 2);
    buf.push_back(0x91);  // GCT flag, 2bpp (4 colors)
    buf.push_back(0);
    buf.push_back(0);
    // Palette: 0=black(transparent), 1=red, 2=green, 3=blue
    const std::uint8_t pal[] = {0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255};
    buf.insert(buf.end(), pal, pal + sizeof(pal));

    auto append_frame = [&](std::uint8_t c0, std::uint8_t c1, std::uint8_t c2, std::uint8_t c3,
                            bool transparent, std::uint16_t delay_cs) {
        // Graphic Control Extension
        buf.push_back(0x21);
        buf.push_back(0xF9);
        buf.push_back(0x04);
        buf.push_back(transparent ? 0x05 : 0x04);  // disposal=1 (keep), transparent bit=0x01
        write_u16_le(buf, delay_cs);
        buf.push_back(0x00);  // transparent index 0
        buf.push_back(0x00);
        // Image Descriptor
        buf.push_back(0x2C);
        write_u16_le(buf, 0);
        write_u16_le(buf, 0);
        write_u16_le(buf, 2);
        write_u16_le(buf, 2);
        buf.push_back(0x00);
        // LZW min code size = 2 => clear=4, end=5, next_code starts at 6.
        // After clear, c0, c1, c2, next_code reaches 8 so code_size bumps 3->4 before c3 & end.
        // [clear(4):3, c0:3, c1:3, c2:3, c3:4, end(5):4] = 20 bits = 3 bytes.
        buf.push_back(0x02);
        const std::uint32_t bits = 4U | (static_cast<std::uint32_t>(c0) << 3U) |
                                   (static_cast<std::uint32_t>(c1) << 6U) |
                                   (static_cast<std::uint32_t>(c2) << 9U) |
                                   (static_cast<std::uint32_t>(c3) << 12U) | (5U << 16U);
        buf.push_back(0x03);
        buf.push_back(static_cast<std::uint8_t>(bits & 0xFFU));
        buf.push_back(static_cast<std::uint8_t>((bits >> 8U) & 0xFFU));
        buf.push_back(static_cast<std::uint8_t>((bits >> 16U) & 0xFFU));
        buf.push_back(0x00);
    };

    append_frame(1, 0, 2, 3, true, 12);  // frame 0: (0,0)=red, (1,0)=trans, (0,1)=green, (1,1)=blue
    append_frame(3, 3, 3, 3, false, 8);  // frame 1: all blue
    buf.push_back(0x3B);
    return buf;
}

void test_swizzle_and_etc1() {
    constexpr std::uint32_t w = 16;
    constexpr std::uint32_t h = 16;
    std::vector<std::uint8_t> src(w * h * 4);
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::size_t off = (y * w + x) * 4;
            src[off] = static_cast<std::uint8_t>(x * 16);
            src[off + 1] = static_cast<std::uint8_t>(y * 16);
            src[off + 2] = static_cast<std::uint8_t>((x + y) * 8);
            src[off + 3] = (x & 1) ? 255 : 0;
        }
    }

    for (auto fmt : {pal::PixelFormat::RGBA8888, pal::PixelFormat::RGBA5551,
                     pal::PixelFormat::RGBA4444}) {
        const std::size_t bytes = pica::calc_texture_bytes(w, h, fmt);
        std::vector<std::uint8_t> packed(bytes, 0);
        CHECK(pica::swizzle_rgba_region_to_pica(src.data(), w * 4, 0, 0, w, h, packed.data(), w, h,
                                                fmt));
        std::vector<std::uint8_t> unpacked(w * h * 4, 0);
        CHECK(pica::unswizzle_pica_to_rgba(packed.data(), packed.size(), w, h, w, h, fmt,
                                           unpacked.data()));
        const int tol = (fmt == pal::PixelFormat::RGBA8888) ? 0
                        : (fmt == pal::PixelFormat::RGBA5551) ? 8
                                                              : 17;
        for (std::size_t i = 0; i < src.size(); ++i) {
            CHECK(std::abs(static_cast<int>(src[i]) - static_cast<int>(unpacked[i])) <= tol);
        }
    }

    // Solid ETC1A4 8x8 tile round-trip check (4 sub-blocks of 16 bytes = 64 bytes).
    std::vector<std::uint8_t> etc1a4(64, 0);
    for (int i = 0; i < 4; ++i) {
        pica::encode_solid_etc1_block_4x4(200, 100, 50, 128, true, etc1a4.data() + i * 16);
    }
    std::vector<std::uint8_t> out(8 * 8 * 4, 0);
    CHECK(pica::unswizzle_pica_to_rgba(etc1a4.data(), etc1a4.size(), 8, 8, 8, 8,
                                       pal::PixelFormat::ETC1A4, out.data()));
    CHECK(std::abs(static_cast<int>(out[0]) - 200) <= 10);
    CHECK(std::abs(static_cast<int>(out[1]) - 100) <= 10);
    CHECK(std::abs(static_cast<int>(out[2]) - 50) <= 10);
    CHECK(std::abs(static_cast<int>(out[3]) - 136) <= 12);
}

void test_image_decoders() {
    // PNG
    std::vector<std::uint8_t> src(4 * 4 * 4, 0);
    for (int i = 0; i < 16; ++i) {
        src[i * 4 + 0] = static_cast<std::uint8_t>(i * 15);
        src[i * 4 + 1] = 120;
        src[i * 4 + 2] = 240;
        src[i * 4 + 3] = (i == 0) ? 0 : 255;
    }
    const auto png = make_synthetic_png(4, 4, src);
    auto png_bmp = Bitmap::load_memory(png.data(), png.size());
    CHECK(png_bmp && png_bmp->width() == 4 && png_bmp->height() == 4);
    CHECK(near_color(png_bmp->get_pixel(0, 0), 0, 120, 240, 0, 0));
    CHECK(near_color(png_bmp->get_pixel(3, 3), 225, 120, 240, 255, 0));

    // BMP 24-bit bottom-up and 32-bit top-down
    const auto bmp24 = make_synthetic_bmp(3, 2, 24, false);
    auto b24 = Bitmap::load_memory(bmp24.data(), bmp24.size());
    CHECK(b24 && b24->width() == 3 && b24->height() == 2);
    CHECK(near_color(b24->get_pixel(1, 0), 255, 200, 50, 255, 0));
    CHECK(near_color(b24->get_pixel(0, 1), 0, 10, 50, 255, 0));

    const auto bmp32 = make_synthetic_bmp(3, 2, 32, true);
    auto b32 = Bitmap::load_memory(bmp32.data(), bmp32.size());
    CHECK(b32 && near_color(b32->get_pixel(1, 0), 255, 200, 50, 180, 0));

    // GIF89a 2-frame with transparency
    const auto gif_bytes = make_synthetic_gif89a();
    image::DecodedGif gif;
    CHECK(image::decode_gif_memory(gif_bytes.data(), gif_bytes.size(), gif, false));
    CHECK(gif.width == 2 && gif.height == 2 && gif.frames.size() == 2);
    if (gif.frames.size() == 2) {
        CHECK(gif.frames[0].delay_ms == 120 && gif.frames[1].delay_ms == 80);
        // (0,0)=red, (1,0)=transparent
        CHECK(gif.frames[0].rgba[0] == 255 && gif.frames[0].rgba[3] == 255);
        CHECK(gif.frames[0].rgba[7] == 0);
        // frame 1 overwritten with blue
        CHECK(gif.frames[1].rgba[2] == 255 && gif.frames[1].rgba[3] == 255);
    }
}

void test_bitmap_ops_and_text() {
    Bitmap bmp(128, 64);
    CHECK(!bmp.mega() && !bmp.disposed());
    bmp.fill_rect(0, 0, 128, 64, Color(20, 40, 60, 255));
    CHECK(near_color(bmp.get_pixel(10, 10), 20, 40, 60, 255, 0));

    bmp.gradient_fill_rect(0, 0, 100, 10, Color(0, 0, 0, 255), Color(255, 0, 0, 255), false);
    CHECK(near_color(bmp.get_pixel(0, 0), 0, 0, 0, 255, 0));
    CHECK(near_color(bmp.get_pixel(99, 0), 255, 0, 0, 255, 0));

    bmp.clear_rect(10, 10, 20, 20);
    CHECK(near_color(bmp.get_pixel(15, 15), 0, 0, 0, 0, 0));

    Bitmap src(16, 16);
    src.fill_rect(0, 0, 16, 16, Color(255, 0, 0, 255));
    CHECK(bmp.blt(10, 10, src, src.rect(), 255));
    CHECK(near_color(bmp.get_pixel(15, 15), 255, 0, 0, 255, 0));
    // Self-overlap blt must not corrupt source region.
    CHECK(bmp.blt(14, 14, bmp, Rect(10, 10, 8, 8), 255));
    CHECK(near_color(bmp.get_pixel(20, 20), 255, 0, 0, 255, 0));

    bmp.hue_change(120.0);  // Red -> Green
    CHECK(near_color(bmp.get_pixel(15, 15), 0, 255, 0, 255, 2));

    Bitmap stretched(32, 32);
    CHECK(stretched.stretch_blt(stretched.rect(), src, src.rect(), 128));
    CHECK(stretched.get_pixel(30, 30).red() > 200);

    // Blur & radial blur
    Bitmap blur_bmp(16, 16);
    blur_bmp.set_pixel(8, 8, Color(255, 255, 255, 255));
    blur_bmp.blur();
    CHECK(blur_bmp.get_pixel(8, 8).alpha() < 100 && blur_bmp.get_pixel(7, 7).alpha() > 0);
    blur_bmp.radial_blur(30.0, 4);
    CHECK(blur_bmp.get_pixel(8, 8).alpha() > 0);

    // raw_data round-trip
    const auto raw = bmp.raw_data();
    CHECK(raw.size() == 128 * 64 * 4);
    Bitmap copy(128, 64);
    CHECK(copy.set_raw_data(raw.data(), raw.size()));
    CHECK(near_color(copy.get_pixel(15, 15), 0, 255, 0, 255, 0));

    // Text rendering with built-in fallback font + FreeType FontManager init check
    Bitmap text_bmp(160, 40);
    Font f;
    f.size = 16;
    f.outline = true;
    f.shadow = true;
    f.color = Color(255, 255, 255, 255);
    f.out_color = Color(0, 0, 255, 255);
    text_bmp.set_font(f);
    const Rect sz = text_bmp.text_size("Hi!");
    CHECK(sz.width == 24 && sz.height == 16);
    text_bmp.draw_text(0, 0, 160, 40, "Hi!", 1);
    int lit_pixels = 0;
    int outline_pixels = 0;
    for (int y = 0; y < 40; ++y) {
        for (int x = 0; x < 160; ++x) {
            const Color c = text_bmp.get_pixel(x, y);
            if (c.red() > 200 && c.green() > 200 && c.blue() > 200) ++lit_pixels;
            if (c.blue() > 200 && c.red() < 50) ++outline_pixels;
        }
    }
    CHECK(lit_pixels > 20 && outline_pixels > 10);
    CHECK(FontManager::global().cached_glyph_count() >= 3);

    // Regression test: tall glyphs/descenders/outline/shadow must not be clipped
    // vertically to a tight draw_text rect height when space remains in the bitmap.
    Bitmap clip_bmp(160, 48);
    clip_bmp.set_font(f);
    // With fallback font size=16 (ascent=11, line_h=16, bearing_y=9, h=7),
    // y=16, h=4 centers baseline at 16 + (4-16)/2 + 11 = 21: glyph rows span [12..18]
    // and outline/shadow extend to [11..19], strictly outside [16..19].
    clip_bmp.draw_text(0, 16, 160, 4, "gy!", 0);
    int above_rect_pixels = 0;
    int below_or_bottom_pixels = 0;
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 160; ++x) {
            if (clip_bmp.get_pixel(x, y).alpha() > 0) ++above_rect_pixels;
        }
    }
    // Check bottom row of glyph+shadow reaches below draw_text rect's bottom when h is tight.
    Bitmap tight_bmp(160, 48);
    tight_bmp.set_font(f);
    // y=16, h=2 -> baseline = 16 + (2-16)/2 + 11 = 20, rect ends at y=17 (exclusive 18);
    // outline/shadow bottom must still render at y>=18.
    tight_bmp.draw_text(0, 16, 160, 2, "gy!", 0);
    for (int y = 18; y < 48; ++y) {
        for (int x = 0; x < 160; ++x) {
            if (tight_bmp.get_pixel(x, y).alpha() > 0) ++below_or_bottom_pixels;
        }
    }
    CHECK(above_rect_pixels > 0);
    CHECK(below_or_bottom_pixels > 0);
    // Horizontal clipping still bounds text inside [x, x + w).
    Bitmap hclip_bmp(160, 48);
    hclip_bmp.set_font(f);
    hclip_bmp.draw_text(20, 8, 10, 24, "HelloWorld", 0);
    int outside_horiz = 0;
    for (int y = 0; y < 48; ++y) {
        for (int x = 0; x < 160; ++x) {
            if ((x < 20 || x >= 30) && hclip_bmp.get_pixel(x, y).alpha() > 0) ++outside_horiz;
        }
    }
    CHECK(outside_horiz == 0);

    text_bmp.dispose();
    CHECK(text_bmp.disposed());
}

// Single-slot CPU-visible texture memory. A replacement invalidates the
// previous handle, as in a full LRU cache.
class SharedTextureBackend final : public pal::IGraphicsBackend {
public:
    bool init(std::uint32_t, std::uint32_t) override { return true; }
    void shutdown() override {}
    void begin_frame() override {}
    void end_frame() override {}
    void present() override {}
    pal::TextureHandle create_texture(const pal::BitmapDesc& desc, const void* src,
                                      std::size_t n) override {
        if (!desc.pre_swizzled || !src || !n) return {};
        const auto* bytes = static_cast<const std::uint8_t*>(src);
        memory_.assign(bytes, bytes + n);
        return pal::TextureHandle{++id_};
    }
    bool update_texture_region(pal::TextureHandle, const pal::ViewportRect&, const void*,
                               std::size_t, std::uint32_t) override { return false; }
    void destroy_texture(pal::TextureHandle h) override {
        if (texture_alive(h)) memory_.clear();
    }
    bool texture_alive(pal::TextureHandle h) const override {
        return h.id == id_ && !memory_.empty();
    }
    const std::uint8_t* packed_texture_data(pal::TextureHandle h, std::size_t n) const override {
        return texture_alive(h) && n == memory_.size() ? memory_.data() : nullptr;
    }
    void draw_quad(const pal::SpriteDrawCmd&) override {}
    void set_viewport(const pal::ViewportRect&) override {}
    void set_scissor(bool, const pal::ViewportRect&) override {}
    void freeze_screen() override {}
    void draw_transition(pal::TextureHandle, float, std::uint32_t) override {}
    bool snap_to_rgba(std::vector<std::uint8_t>&, std::uint32_t&, std::uint32_t&) override {
        return false;
    }
    pal::GraphicsMetrics metrics() const override { return {}; }
    void set_virtual_resolution(std::uint32_t, std::uint32_t) override {}

private:
    std::vector<std::uint8_t> memory_;
    std::uint64_t id_ = 0;
};

void test_2d_paged_mega_and_cow() {
    platform::host::GraphicsHeadlessBackend backend;
    CHECK(backend.init(128, 128));

    // Wide horizontal strip >1024 px (2560 x 64 => 3x1 pages)
    Bitmap wide(2560, 64, &backend);
    CHECK(wide.mega() && wide.page_cols() == 3 && wide.page_rows() == 1);
    wide.fill_rect(0, 0, 1024, 64, Color(255, 0, 0, 255));
    wide.fill_rect(1024, 0, 1024, 64, Color(0, 255, 0, 255));
    wide.fill_rect(2048, 0, 512, 64, Color(0, 0, 255, 255));

    GraphicsContext gfx(backend, 128, 128);
    Sprite sp(&gfx);
    sp.set_bitmap(&wide);
    // Straddle page 0 -> page 1 seam at x=1024
    sp.set_src_rect(Rect(1000, 0, 64, 64));
    sp.set_x(10);
    sp.set_y(10);
    gfx.update();
    auto snap = gfx.snap_to_bitmap();
    CHECK(snap != nullptr);
    CHECK(near_color(snap->get_pixel(15, 20), 255, 0, 0, 255, 2));  // page 0
    CHECK(near_color(snap->get_pixel(50, 20), 0, 255, 0, 255, 2));  // page 1

    // Static packed TEX_PICA (ETC1A4) with lazy upload + Copy-on-Write mutation
    pal::TexPicaHeader hdr;
    hdr.orig_width = 16;
    hdr.orig_height = 8;
    hdr.page_cols = 2;
    hdr.page_rows = 1;
    hdr.page_count = 2;
    hdr.page_stride_x = 8;
    hdr.page_stride_y = 8;
    hdr.pixel_format = pal::PixelFormat::ETC1A4;

    std::vector<pal::TexPageDesc> descs(2);
    std::vector<std::vector<std::uint8_t>> payloads(2);
    for (int i = 0; i < 2; ++i) {
        descs[i] = pal::TexPageDesc{8, 8, 8, 8, 64};
        payloads[i].resize(64);
        for (int b = 0; b < 4; ++b) {
            pica::encode_solid_etc1_block_4x4(i == 0 ? 220 : 20, i == 0 ? 40 : 220, 40, 255, true,
                                              payloads[i].data() + b * 16);
        }
    }
    auto packed = Bitmap::from_tex_pica(hdr, descs, payloads, &backend);
    CHECK(packed && packed->is_static_packed());
    CHECK(packed->get_pixel(2, 2).red() > 200);
    CHECK(packed->is_static_packed());  // get_pixel does NOT promote
    // Mutating triggers Copy-on-Write promotion to mutable RGBA8.
    packed->set_pixel(2, 2, Color(10, 20, 250, 255));
    CHECK(!packed->is_static_packed());
    CHECK(near_color(packed->get_pixel(2, 2), 10, 20, 250, 255, 0));
    CHECK(packed->get_pixel(10, 2).green() > 200);  // page 1 decoded intact

    // Simulate transient archive buffers. Neither upload nor get_pixel may
    // retain the scratch owner, even when the backend evicts the texture.
    std::weak_ptr<const std::uint8_t> last_read;
    int reads = 0;
    bool truncate = false;
    auto loader = [&](std::size_t index) -> Bitmap::PackedPageData {
        ++reads;
        auto bytes = std::make_shared<std::vector<std::uint8_t>>(payloads.at(index));
        std::shared_ptr<const std::uint8_t> view(bytes, bytes->data());
        last_read = view;
        return {view, bytes->size() - (truncate ? 1u : 0u)};
    };
    auto streamed = Bitmap::from_tex_pica(hdr, descs, {}, &backend, loader);
    CHECK(streamed && streamed->resident_packed_bytes() == 0);
    if (!streamed) return;
    const Rect left(0, 0, 8, 8);
    streamed->sync_to_backend(backend, &left);
    const auto first = streamed->pages()[0].handle;
    CHECK(backend.texture_alive(first) && !streamed->pages()[1].handle);
    CHECK(reads == 1 && last_read.expired());
    streamed->sync_to_backend(backend, &left);
    CHECK(reads == 1);
    backend.destroy_texture(first);
    CHECK(!backend.texture_alive(first));
    streamed->sync_to_backend(backend, &left);
    CHECK(reads == 2 && backend.texture_alive(streamed->pages()[0].handle));
    CHECK(streamed->get_pixel(10, 2).green() > 200);
    CHECK(reads == 3 && last_read.expired() && streamed->resident_packed_bytes() == 0);

    // A short read must not permanently replace a valid bitmap with blank pixels.
    truncate = true;
    streamed->set_pixel(0, 0, Color(1, 2, 3, 255));
    CHECK(streamed->is_static_packed() && streamed->raw_data().empty());
    truncate = false;
    Bitmap moved(std::move(*streamed));
    moved.set_pixel(0, 0, Color(1, 2, 3, 255));
    CHECK(!moved.is_static_packed() && last_read.expired());
    CHECK(near_color(moved.get_pixel(0, 0), 1, 2, 3, 255, 0));
    CHECK(moved.get_pixel(0, 7).red() > 200 && moved.get_pixel(15, 7).green() > 200);
    moved.sync_to_backend(backend, &left);
    backend.destroy_texture(moved.pages()[0].handle);
    moved.sync_to_backend(backend, &left);
    CHECK(backend.texture_alive(moved.pages()[0].handle));

    SharedTextureBackend shared;
    auto visible = Bitmap::from_tex_pica(hdr, descs, {}, &shared, loader);
    CHECK(visible != nullptr);
    if (!visible) return;
    reads = 0;
    visible->sync_to_backend(shared, &left);
    CHECK(visible->get_pixel(7, 7).red() > 200 && reads == 1);
    const Rect right(8, 0, 8, 8);
    visible->sync_to_backend(shared, &right);
    CHECK(visible->get_pixel(15, 7).green() > 200 && reads == 2);
    CHECK(visible->get_pixel(0, 0).red() > 200 && reads == 3);
    visible->set_pixel(0, 0, Color(1, 2, 3, 255));
    CHECK(reads == 4 && !visible->is_static_packed());
    CHECK(visible->get_pixel(15, 7).green() > 200);

    descs[0].byte_size -= 1;
    CHECK(!Bitmap::from_tex_pica(hdr, descs, {}, &backend, loader));
}

void test_packed_blit_regions() {
    // Uneven logical pages, each with a padded 16x16 PICA surface. The page
    // seams deliberately do not line up with the global 8x8 tile boundaries.
    const pal::TexPicaHeader hdr{23, 21, 4, 2, 2, 13, 11, pal::PixelFormat::RGBA8888, 0};
    std::vector<pal::TexPageDesc> descs;
    std::vector<std::vector<std::uint8_t>> payloads;
    Bitmap reference(23, 21);
    for (int i = 0; i < 4; ++i) {
        const int ox = (i % 2) * 13, oy = (i / 2) * 11;
        const std::uint16_t w = ox ? 10 : 13, h = oy ? 10 : 11;
        descs.push_back({16, 16, w, h, 1024});
        std::vector<std::uint8_t> rgba(w * h * 4);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                auto* pixel = rgba.data() + (y * w + x) * 4;
                pixel[0] = static_cast<std::uint8_t>((ox + x) * 10);
                pixel[1] = static_cast<std::uint8_t>((oy + y) * 11);
                pixel[2] = static_cast<std::uint8_t>(i * 60);
                pixel[3] = 255;
                reference.set_pixel(ox + x, oy + y, Color(pixel[0], pixel[1], pixel[2], 255));
            }
        }
        payloads.emplace_back(1024);
        CHECK(pica::swizzle_rgba_region_to_pica(rgba.data(), w * 4, 0, 0, w, h,
                                                payloads.back().data(), 16, 16, hdr.pixel_format));
    }
    std::vector<std::size_t> reads;
    int fail = -1;
    auto packed = Bitmap::from_tex_pica(hdr, descs, {}, nullptr,
        [&](std::size_t index) -> Bitmap::PackedPageData {
            reads.push_back(index);
            if (static_cast<int>(index) == fail) return {};
            auto bytes = std::make_shared<std::vector<std::uint8_t>>(payloads.at(index));
            return {std::shared_ptr<const std::uint8_t>(bytes, bytes->data()), bytes->size()};
        });
    CHECK(packed != nullptr);
    if (!packed) return;
    CHECK(packed->raw_data() == reference.raw_data());
    Bitmap actual(10, 9), expected(10, 9);
    reads.clear();
    CHECK(actual.blt(-13, -11, *packed, packed->rect()));
    CHECK(expected.blt(-13, -11, reference, reference.rect()));
    CHECK(actual.raw_data() == expected.raw_data());
    CHECK(reads.size() == 1 && reads.front() == 3);

    reads.clear();
    const Rect seam(7, 6, 10, 9);
    CHECK(actual.blt(0, 0, *packed, seam, 150));
    CHECK(expected.blt(0, 0, reference, seam, 150));
    CHECK(actual.raw_data() == expected.raw_data() && reads.size() == 4);

    reads.clear();
    const Rect scaled(-26, -22, 46, 42);
    CHECK(actual.stretch_blt(scaled, *packed, packed->rect(), 215));
    CHECK(expected.stretch_blt(scaled, reference, reference.rect(), 215));
    CHECK(actual.raw_data() == expected.raw_data());
    CHECK(reads.size() == 1 && reads.front() == 3);
    const Rect reduced(-1, 0, 11, 9);
    CHECK(actual.stretch_blt(reduced, *packed, Rect(-3, 0, 26, 22)));
    CHECK(expected.stretch_blt(reduced, reference, Rect(-3, 0, 26, 22)));
    CHECK(actual.raw_data() == expected.raw_data());

    // A failed second page must leave the entire destination untouched.
    fail = 1;
    const auto before = actual.raw_data();
    CHECK(!actual.blt(0, 0, *packed, seam));
    CHECK(actual.raw_data() == before && packed->is_static_packed());

    // Overlapping copies read the original pixels even while writing.
    Bitmap snapshot(10, 9);
    CHECK(snapshot.set_raw_data(before.data(), before.size()));
    const Rect source(1, 1, 6, 6), target(2, 2, 8, 7);
    CHECK(actual.stretch_blt(target, actual, source));
    CHECK(expected.stretch_blt(target, snapshot, source));
    CHECK(actual.raw_data() == expected.raw_data());
}

void test_scene_graph_pixels() {
    platform::host::GraphicsHeadlessBackend backend;
    CHECK(backend.init(160, 128));
    backend.set_clear_color(0, 0, 0, 255);
    GraphicsContext gfx(backend, 160, 128);

    // 1. Sprite transform: rotation (90 deg CCW), mirror, bush_depth, Tone, Color, BlendType
    Bitmap quad(20, 10, &backend);
    quad.fill_rect(0, 0, 10, 10, Color(255, 0, 0, 255));
    quad.fill_rect(10, 0, 10, 10, Color(0, 255, 0, 255));

    Sprite sp(&gfx);
    sp.set_bitmap(&quad);
    sp.set_x(40);
    sp.set_y(40);
    sp.set_ox(0);
    sp.set_oy(0);
    sp.set_angle(90.0f);  // +X goes UP (-Y) in screen coords
    gfx.update();
    auto s1 = gfx.snap_to_bitmap();
    CHECK(near_color(s1->get_pixel(45, 35), 255, 0, 0, 255, 2));  // [0..10) -> y in [30..40)
    CHECK(near_color(s1->get_pixel(45, 25), 0, 255, 0, 255, 2));  // [10..20) -> y in [20..30)

    // Mirror + tone grayscale + flash
    sp.set_angle(0.0f);
    sp.set_mirror(true);
    sp.set_tone(Tone(0, 0, 0, 255));  // pure grayscale
    gfx.update();
    auto s2 = gfx.snap_to_bitmap();
    // Mirrored: left half is green (luma ~150), right half is red (luma ~76)
    const Color left_px = s2->get_pixel(45, 45);
    const Color right_px = s2->get_pixel(55, 45);
    CHECK(std::abs(left_px.red() - left_px.green()) <= 2 && left_px.red() > 140);
    CHECK(std::abs(right_px.red() - right_px.green()) <= 2 && right_px.red() < 90);

    // Mixed-sign Tone (+R, -G, -B) combined with Color tint + repeated updates (scratch reuse).
    sp.set_mirror(false);
    sp.set_tone(Tone(80, -80, -40, 0));
    sp.set_color(Color(0, 0, 255, 128));
    for (int f = 0; f < 3; ++f) {
        gfx.update();
    }
    auto s2b = gfx.snap_to_bitmap();
    // Green half (0,255,0) -> tone (80,175,0) -> 50% blue tint (~40, ~87, ~128).
    CHECK(near_color(s2b->get_pixel(55, 45), 40, 88, 128, 255, 4));
    sp.set_tone(Tone(0, 0, 0, 0));
    sp.set_color(Color(0, 0, 0, 0));

    // Additive & Subtractive blend test
    sp.set_visible(false);
    Bitmap bg(64, 64, &backend);
    bg.fill_rect(0, 0, 64, 64, Color(100, 100, 100, 255));
    Bitmap fg(20, 20, &backend);
    fg.fill_rect(0, 0, 20, 20, Color(80, 40, 20, 255));
    Sprite s_bg(&gfx), s_add(&gfx), s_sub(&gfx);
    s_bg.set_bitmap(&bg);
    s_bg.set_z(0);
    s_add.set_bitmap(&fg);
    s_add.set_blend_type(pal::BlendType::Additive);
    s_add.set_x(0);
    s_add.set_y(0);
    s_add.set_z(1);
    s_sub.set_bitmap(&fg);
    s_sub.set_blend_type(pal::BlendType::Subtractive);
    s_sub.set_x(25);
    s_sub.set_y(0);
    s_sub.set_z(1);
    gfx.update();
    auto s3 = gfx.snap_to_bitmap();
    CHECK(near_color(s3->get_pixel(5, 5), 180, 140, 120, 255, 2));   // additive
    CHECK(near_color(s3->get_pixel(30, 5), 20, 60, 80, 255, 2));     // subtractive
    s_bg.dispose();
    s_add.dispose();
    s_sub.dispose();

    // Bush depth test
    Bitmap bush_bmp(16, 16, &backend);
    bush_bmp.fill_rect(0, 0, 16, 16, Color(200, 200, 200, 255));
    Sprite s_bush(&gfx);
    s_bush.set_bitmap(&bush_bmp);
    s_bush.set_bush_depth(8);
    s_bush.set_bush_opacity(128);
    gfx.update();
    auto s_b = gfx.snap_to_bitmap();
    CHECK(s_b->get_pixel(4, 4).red() > 190);
    CHECK(s_b->get_pixel(4, 12).red() < 120);
    s_bush.dispose();

    // 2. Plane tiling with negative offset
    Bitmap p_tex(8, 8, &backend);
    p_tex.fill_rect(0, 0, 4, 8, Color(255, 0, 0, 255));
    p_tex.fill_rect(4, 0, 4, 8, Color(0, 0, 255, 255));
    Plane plane(&gfx);
    plane.set_bitmap(&p_tex);
    plane.set_ox(-2);
    gfx.update();
    auto sp_plane = gfx.snap_to_bitmap();
    CHECK(near_color(sp_plane->get_pixel(0, 0), 0, 0, 255, 255, 2));
    CHECK(near_color(sp_plane->get_pixel(2, 0), 255, 0, 0, 255, 2));
    plane.dispose();

    // 3. Viewport scissor + ox/oy + tone/color
    Viewport vp(&gfx, 40, 20, 40, 40);
    vp.set_ox(10);
    vp.set_color(Color(0, 0, 255, 255));
    Sprite vp_sp(&gfx, &vp);
    vp_sp.set_bitmap(&bg);
    gfx.update();
    auto svp = gfx.snap_to_bitmap();
    CHECK(near_color(svp->get_pixel(30, 30), 0, 0, 0, 255, 0));    // clipped outside viewport
    CHECK(near_color(svp->get_pixel(50, 30), 0, 0, 255, 255, 2));  // tinted by viewport color
    vp_sp.dispose();
    vp.dispose();

    // 3b. Root drawable (viewport == nullptr) with high z draws above lower-z Viewport,
    // and empty Viewport with color alpha > 0 overlays its rect (fadeout/fadein).
    Viewport bg_vp(&gfx, 0, 0, 160, 128);
    bg_vp.set_z(0);
    Sprite bg_vp_sp(&gfx, &bg_vp);
    Bitmap green_fill(160, 128, &backend);
    green_fill.fill_rect(0, 0, 160, 128, Color(0, 200, 0, 255));
    bg_vp_sp.set_bitmap(&green_fill);

    Sprite root_top(&gfx, nullptr);
    Bitmap red_box(20, 20, &backend);
    red_box.fill_rect(0, 0, 20, 20, Color(255, 0, 0, 255));
    root_top.set_bitmap(&red_box);
    root_top.set_x(10);
    root_top.set_y(10);
    root_top.set_z(100);

    Viewport fade_vp(&gfx, 80, 0, 40, 40);
    fade_vp.set_z(50);
    fade_vp.set_color(Color(0, 0, 0, 128));

    gfx.update();
    auto svp_order = gfx.snap_to_bitmap();
    CHECK(near_color(svp_order->get_pixel(20, 20), 255, 0, 0, 255, 2));   // root z=100 over vp z=0
    CHECK(near_color(svp_order->get_pixel(50, 20), 0, 200, 0, 255, 2));   // untouched green
    CHECK(near_color(svp_order->get_pixel(90, 20), 0, 100, 0, 255, 4));   // dimmed by empty fade_vp
    fade_vp.dispose();
    root_top.dispose();
    bg_vp_sp.dispose();
    bg_vp.dispose();

    // 4. Tilemap: >1024 px tall 2D-paged tileset, autotile animation, row Z-priority sorting
    Bitmap tileset(256, 1536, &backend);  // mega! (1x2 pages)
    CHECK(tileset.mega() && tileset.page_rows() == 2);
    // Tile 384 (page 0, index 0): ground blue
    tileset.fill_rect(0, 0, 32, 32, Color(0, 0, 200, 255));
    // Tile 704 = 384 + 320 (row 40 => y = 1280, page 1!): bright cyan priority-1 canopy
    tileset.fill_rect(0, 1280, 32, 32, Color(0, 255, 255, 255));

    // Animated 4-frame single-tile autotile (128x32): frame 0 red, frame 1 green
    Bitmap at0(128, 32, &backend);
    at0.fill_rect(0, 0, 32, 32, Color(255, 0, 0, 255));
    at0.fill_rect(32, 0, 32, 32, Color(0, 255, 0, 255));

    Table map_data(4, 4, 3);
    map_data.set(0, 0, 0, 384);  // ground blue at (0,0)
    map_data.set(1, 0, 0, 48);   // autotile 0 at (1,0)
    map_data.set(0, 1, 1, 704);  // priority-1 cyan canopy from page 1 at row 1 (z=64)

    Table priorities(800);
    priorities.set(704, 1);

    Tilemap tm(&gfx);
    tm.set_tileset(&tileset);
    tm.set_autotile(0, &at0);
    tm.set_map_data(&map_data);
    tm.set_priorities(&priorities);

    // Character sprite standing ON row 1 (feet at y=64 -> z=64) should be behind priority-1 tile.
    Bitmap hero_bmp(32, 32, &backend);
    hero_bmp.fill_rect(0, 0, 32, 32, Color(255, 255, 0, 255));
    Sprite hero(&gfx);
    hero.set_bitmap(&hero_bmp);
    hero.set_x(0);
    hero.set_y(32);
    hero.set_z(64);
    gfx.update();
    auto stm0 = gfx.snap_to_bitmap();
    CHECK(near_color(stm0->get_pixel(10, 10), 0, 0, 200, 255, 2));    // ground tile (page 0)
    CHECK(near_color(stm0->get_pixel(40, 10), 255, 0, 0, 255, 2));    // autotile frame 0 = red
    CHECK(near_color(stm0->get_pixel(10, 40), 0, 255, 255, 255, 2));  // cyan canopy covers hero

    // Moving hero to z=96 (row 2) places hero IN FRONT of row 1 priority-1 tile!
    hero.set_z(96);
    for (int i = 0; i < 16; ++i) gfx.update();  // advance autotile animation to frame 1
    auto stm1 = gfx.snap_to_bitmap();
    CHECK(tm.autotile_frame() == 1);
    CHECK(near_color(stm1->get_pixel(40, 10), 0, 255, 0, 255, 2));    // autotile frame 1 = green
    CHECK(near_color(stm1->get_pixel(10, 40), 255, 255, 0, 255, 2));  // hero now in front!
    hero.dispose();
    tm.dispose();

    // 5. Window 9-slice + contents + openness + pause
    Bitmap skin(192, 128, &backend);
    skin.fill_rect(0, 0, 128, 128, Color(40, 40, 80, 255));     // bg
    skin.fill_rect(128, 0, 64, 64, Color(220, 220, 220, 255));  // frame
    skin.fill_rect(128, 64, 32, 32, Color(255, 200, 0, 255));   // cursor
    skin.fill_rect(160, 64, 32, 32, Color(0, 255, 0, 255));     // pause
    Bitmap contents(100, 40, &backend);
    contents.fill_rect(0, 0, 100, 40, Color(255, 0, 128, 255));

    Window win(&gfx);
    win.set_windowskin(&skin);
    win.set_contents(&contents);
    win.set_x(10);
    win.set_y(10);
    win.set_width(100);
    win.set_height(60);
    win.set_pause(true);
    gfx.update();
    auto swin = gfx.snap_to_bitmap();
    CHECK(near_color(swin->get_pixel(12, 12), 220, 220, 220, 255, 2));  // top-left corner frame
    CHECK(near_color(swin->get_pixel(30, 30), 255, 0, 128, 255, 2));    // inner contents
    CHECK(near_color(swin->get_pixel(60, 62), 0, 255, 0, 255, 2));      // pause indicator
    win.set_openness(0);
    gfx.update();
    auto swin_closed = gfx.snap_to_bitmap();
    CHECK(near_color(swin_closed->get_pixel(30, 30), 0, 0, 0, 255, 0));
    win.dispose();

    // 6. Graphics freeze & masked transition
    Bitmap old_scene(160, 128, &backend);
    old_scene.fill_rect(0, 0, 160, 128, Color(255, 0, 0, 255));
    Bitmap new_scene(160, 128, &backend);
    new_scene.fill_rect(0, 0, 160, 128, Color(0, 0, 255, 255));
    Bitmap mask(160, 128, &backend);
    mask.gradient_fill_rect(0, 0, 160, 128, Color(0, 0, 0, 255), Color(255, 255, 255, 255), false);

    Sprite s_scene(&gfx);
    s_scene.set_bitmap(&old_scene);
    gfx.update();
    gfx.freeze();
    s_scene.set_bitmap(&new_scene);
    gfx.update();  // still frozen!
    CHECK(near_color(gfx.snap_to_bitmap()->get_pixel(80, 64), 255, 0, 0, 255, 2));

    gfx.transition(4, &mask, 20);
    gfx.update();  // progress = 0.25 -> left revealed (blue), right still frozen (red)
    auto mid = gfx.snap_to_bitmap();
    CHECK(near_color(mid->get_pixel(10, 64), 0, 0, 255, 255, 5));
    CHECK(near_color(mid->get_pixel(150, 64), 255, 0, 0, 255, 5));
    gfx.update();
    gfx.update();
    gfx.update();  // progress = 1.0 -> complete (blue everywhere)
    CHECK(!gfx.is_frozen() && !gfx.is_transitioning());
    CHECK(near_color(gfx.snap_to_bitmap()->get_pixel(150, 64), 0, 0, 255, 255, 2));
}

void test_lru_eviction() {
    // Budget fits 2x 16x16 RGBA8 textures (1024 bytes each = 2048 bytes total).
    platform::host::GraphicsHeadlessBackend backend(2048);
    CHECK(backend.init(32, 32));
    pal::BitmapDesc desc{16, 16, pal::PixelFormat::RGBA8888, false, true};
    auto t1 = backend.create_texture(desc, nullptr, 0);
    auto t2 = backend.create_texture(desc, nullptr, 0);
    auto t3 = backend.create_texture(desc, nullptr, 0);
    CHECK(t1 && t2 && t3);
    const auto m = backend.metrics();
    CHECK(m.texture_evictions == 1 && m.texture_count == 2 && m.texture_bytes_used == 2048);
    CHECK(!backend.texture_alive(t1));
    CHECK(backend.texture_alive(t2) && backend.texture_alive(t3));
}

void test_tex_pica_release_and_eviction_reload() {
    // Budget fits two 8x8 RGBA8 pages (256 bytes each = 512 bytes) so creating
    // an extra 8x8 texture forces eviction of the oldest GPU page handle.
    platform::host::GraphicsHeadlessBackend backend(512);
    CHECK(backend.init(16, 8));
    backend.set_clear_color(0, 0, 0, 255);
    GraphicsContext gfx(backend, 16, 8);

    pal::TexPicaHeader hdr;
    hdr.orig_width = 16;
    hdr.orig_height = 8;
    hdr.page_cols = 2;
    hdr.page_rows = 1;
    hdr.page_count = 2;
    hdr.page_stride_x = 8;
    hdr.page_stride_y = 8;
    hdr.pixel_format = pal::PixelFormat::RGBA8888;

    std::vector<pal::TexPageDesc> descs(2);
    std::vector<std::vector<std::uint8_t>> payloads(2);
    const std::uint8_t colors[2][4] = {{220, 40, 60, 255}, {30, 180, 240, 255}};
    for (int i = 0; i < 2; ++i) {
        std::vector<std::uint8_t> rgba(8 * 8 * 4);
        for (int p = 0; p < 64; ++p) {
            rgba[p * 4 + 0] = colors[i][0];
            rgba[p * 4 + 1] = colors[i][1];
            rgba[p * 4 + 2] = colors[i][2];
            rgba[p * 4 + 3] = colors[i][3];
        }
        payloads[i].resize(8 * 8 * 4);
        CHECK(pica::swizzle_rgba_region_to_pica(rgba.data(), 8 * 4, 0, 0, 8, 8,
                                                payloads[i].data(), 8, 8,
                                                pal::PixelFormat::RGBA8888));
        descs[i] = pal::TexPageDesc{8, 8, 8, 8, static_cast<std::uint32_t>(payloads[i].size())};
    }

    std::size_t reload_calls[2] = {0, 0};
    auto loader = [&](std::size_t page_index) -> Bitmap::PackedPageData {
        if (page_index >= 2) return {};
        ++reload_calls[page_index];
        auto buf = std::make_shared<std::vector<std::uint8_t>>(payloads[page_index]);
        return {std::shared_ptr<const std::uint8_t>(buf, buf->data()), buf->size()};
    };
    auto packed = Bitmap::from_tex_pica(hdr, descs, {}, &backend, loader);
    CHECK(packed && packed->is_static_packed());
    CHECK(packed->resident_packed_bytes() == 0);

    Sprite sp(&gfx);
    sp.set_bitmap(packed.get());
    gfx.update();
    // Initial upload loads each page once on demand and keeps 0 CPU-resident bytes.
    CHECK(packed->resident_packed_bytes() == 0);
    CHECK(reload_calls[0] == 1 && reload_calls[1] == 1);
    auto snap1 = gfx.snap_to_bitmap();
    CHECK(near_color(snap1->get_pixel(2, 2), 220, 40, 60, 255, 0));
    CHECK(near_color(snap1->get_pixel(10, 2), 30, 180, 240, 255, 0));

    // Evict page 0 by filling the backend LRU pool with a separate texture.
    const pal::TextureHandle page0_handle = packed->pages()[0].handle;
    const pal::TextureHandle page1_handle = packed->pages()[1].handle;
    CHECK(page0_handle.valid() && page1_handle.valid());
    pal::BitmapDesc filler_desc{8, 8, pal::PixelFormat::RGBA8888, false, true};
    auto filler = backend.create_texture(filler_desc, nullptr, 0);
    CHECK(filler.valid());
    CHECK(!backend.texture_alive(page0_handle));

    // Next frame must detect !texture_alive, invoke the loader callback for the
    // evicted page, re-upload it, free CPU bytes again, and render exact RGBA.
    gfx.update();
    CHECK(reload_calls[0] == 2);
    CHECK(packed->resident_packed_bytes() == 0);
    auto snap2 = gfx.snap_to_bitmap();
    CHECK(near_color(snap2->get_pixel(2, 2), 220, 40, 60, 255, 0));
    CHECK(near_color(snap2->get_pixel(10, 2), 30, 180, 240, 255, 0));

    // On-demand CPU get_pixel reloads released bytes and returns exact RGBA.
    const std::size_t before_p0 = reload_calls[0];
    const std::size_t before_p1 = reload_calls[1];
    CHECK(near_color(packed->get_pixel(3, 4), 220, 40, 60, 255, 0));
    CHECK(near_color(packed->get_pixel(12, 5), 30, 180, 240, 255, 0));
    CHECK(reload_calls[0] == before_p0 + 1);
    CHECK(reload_calls[1] == before_p1 + 1);

    // Re-upload drops CPU bytes again; detach_backend() must release GPU textures
    // and clear the loader callback so post-shutdown calls never invoke it.
    gfx.update();
    CHECK(packed->resident_packed_bytes() == 0);
    const std::size_t calls_before_detach = reload_calls[0];
    packed->detach_backend();
    CHECK(!packed->pages()[0].handle.valid() && !packed->pages()[1].handle.valid());
    CHECK(near_color(packed->get_pixel(3, 4), 0, 0, 0, 0, 0));
    CHECK(reload_calls[0] == calls_before_detach);
    sp.dispose();
    packed->dispose();
}

void test_rgss1_graphics_audit() {
    platform::host::GraphicsHeadlessBackend backend;
    CHECK(backend.init(256, 160));
    backend.set_clear_color(0, 0, 0, 255);
    GraphicsContext gfx(backend, 256, 160);

    // 1. Tilemap 48-pattern autotile quarter-tile verification.
    // Paint each 16x16 sub-tile (sx in [0..5], sy in [0..7]) with a unique RGB tag.
    Bitmap at(96, 128, &backend);
    auto sub_color = [](int sx, int sy) {
        return Color((sx + 1) * 37, (sy + 1) * 29, (sx * 6 + sy) * 5, 255);
    };
    for (int sy = 0; sy < 8; ++sy) {
        for (int sx = 0; sx < 6; ++sx) {
            at.fill_rect(sx * 16, sy * 16, 16, 16, sub_color(sx, sy));
        }
    }

    Table map_data(8, 4, 1);
    // Row 0: interior(0), inner TL(1), inner TR(2), inner BR(4), inner BL(8), all inner(15), L(16), T(20)
    const int pats[] = {0, 1, 2, 4, 8, 15, 16, 20,
                        24, 28, 32, 33, 34, 36, 38, 40,
                        42, 43, 44, 45, 46, 47};
    for (int i = 0; i < 22; ++i) {
        map_data.set(i % 8, i / 8, 0, static_cast<std::int16_t>(48 + pats[i]));
    }
    Tilemap tm(&gfx);
    tm.set_autotile(0, &at);
    tm.set_map_data(&map_data);
    gfx.update();
    auto sat = gfx.snap_to_bitmap();
    auto expect_quad = [&](int col, int row, int q, int sx, int sy) {
        const int px = col * 32 + ((q & 1) ? 24 : 8);
        const int py = row * 32 + ((q & 2) ? 24 : 8);
        const Color c = sub_color(sx, sy);
        CHECK(near_color(sat->get_pixel(px, py), static_cast<int>(c.red()),
                         static_cast<int>(c.green()), static_cast<int>(c.blue()), 255, 0));
    };
    // Pattern 0 (col 0, row 0): full interior
    expect_quad(0, 0, 0, 2, 4); expect_quad(0, 0, 1, 3, 4);
    expect_quad(0, 0, 2, 2, 5); expect_quad(0, 0, 3, 3, 5);
    // Pattern 1 (col 1, row 0): inner TL corner
    expect_quad(1, 0, 0, 4, 0); expect_quad(1, 0, 3, 3, 5);
    // Pattern 15 (col 5, row 0): all four inner corners
    expect_quad(5, 0, 0, 4, 0); expect_quad(5, 0, 1, 5, 0);
    expect_quad(5, 0, 2, 4, 1); expect_quad(5, 0, 3, 5, 1);
    // Pattern 32 (col 2, row 1): vertical corridor (L+R)
    expect_quad(2, 1, 0, 0, 4); expect_quad(2, 1, 1, 5, 4);
    // Pattern 33 (col 3, row 1): horizontal corridor (T+B)
    expect_quad(3, 1, 0, 2, 2); expect_quad(3, 1, 2, 2, 7);
    // Pattern 34 (col 4, row 1): top-left outer corner
    expect_quad(4, 1, 0, 0, 2); expect_quad(4, 1, 1, 1, 2);
    expect_quad(4, 1, 2, 0, 3); expect_quad(4, 1, 3, 3, 5);
    // Pattern 46 (col 4, row 2): isolated 1x1 tile
    expect_quad(4, 2, 0, 0, 2); expect_quad(4, 2, 1, 5, 2);
    expect_quad(4, 2, 2, 0, 7); expect_quad(4, 2, 3, 5, 7);
    // Pattern 47 (col 5, row 2): preview tile
    expect_quad(5, 2, 0, 0, 0); expect_quad(5, 2, 3, 1, 1);
    tm.dispose();

    // 2. Window 9-slice border & background stretch vs tile + cursor 4 edges + pause cycle.
    Bitmap skin(192, 128, &backend);
    // Background: left 64px green, right 64px blue
    skin.fill_rect(0, 0, 64, 128, Color(0, 200, 0, 255));
    skin.fill_rect(64, 0, 64, 128, Color(0, 0, 200, 255));
    // Frame corners white, top/bottom edges split red (left 16px) / yellow (right 16px)
    skin.fill_rect(128, 0, 64, 64, Color(240, 240, 240, 255));
    skin.fill_rect(144, 0, 16, 16, Color(220, 0, 0, 255));
    skin.fill_rect(160, 0, 16, 16, Color(220, 220, 0, 255));
    // Cursor: corners cyan, center dark gray, top edge magenta, bottom edge orange,
    // left edge lime, right edge purple.
    skin.fill_rect(128, 64, 32, 32, Color(0, 255, 255, 255));
    skin.fill_rect(136, 72, 16, 16, Color(50, 50, 50, 255));
    skin.fill_rect(136, 64, 16, 8, Color(255, 0, 255, 255));
    skin.fill_rect(136, 88, 16, 8, Color(255, 128, 0, 255));
    skin.fill_rect(128, 72, 8, 16, Color(0, 255, 0, 255));
    skin.fill_rect(152, 72, 8, 16, Color(128, 0, 255, 255));
    // Pause frames: distinct RGB colors per 16x16 quadrant in (160, 64, 32, 32)
    skin.fill_rect(160, 64, 16, 16, Color(10, 20, 30, 255));
    skin.fill_rect(176, 64, 16, 16, Color(40, 50, 60, 255));
    skin.fill_rect(160, 80, 16, 16, Color(70, 80, 90, 255));
    skin.fill_rect(176, 80, 16, 16, Color(100, 110, 120, 255));

    Window win(&gfx);
    win.set_windowskin(&skin);
    win.set_back_opacity(255);
    win.set_stretch(true);
    win.set_x(0);
    win.set_y(0);
    win.set_width(112);  // mw = 80 (> 2 * 32)
    win.set_height(80);
    win.set_active(false);  // deterministic 128 cursor opacity
    win.set_cursor_rect(Rect(4, 4, 40, 32));
    win.set_pause(true);
    gfx.update();
    auto sw_stretch = gfx.snap_to_bitmap();
    // Stretched bg: right side (x=90, y=40) is blue half
    CHECK(sw_stretch->get_pixel(90, 40).blue() > 180);
    // Stretched top border: x=16..55 is red, x=56..95 is yellow
    CHECK(near_color(sw_stretch->get_pixel(30, 4), 220, 0, 0, 255, 2));
    CHECK(near_color(sw_stretch->get_pixel(70, 4), 220, 220, 0, 255, 2));
    // Cursor edges must render (not blank bg)! inner=(16,16), cursor=(20,20,40,32)
    // Active=false => cur_op=128 blended over green bg (0,200,0).
    // Top edge at (40,22): magenta(255,0,255) over green(0,200,0) => r>100, b>100
    const Color cur_top = sw_stretch->get_pixel(40, 22);
    CHECK(cur_top.red() > 100 && cur_top.blue() > 100);
    // Bottom edge at (40,48): orange(255,128,0) over green(0,200,0) => r>100, b<10
    const Color cur_bot = sw_stretch->get_pixel(40, 48);
    CHECK(cur_bot.red() > 100 && cur_bot.blue() < 10);
    // Left edge at (22,36): lime(0,255,0) over green(0,200,0) => g>220, r<10
    const Color cur_left = sw_stretch->get_pixel(22, 36);
    CHECK(cur_left.green() > 220 && cur_left.red() < 10);
    // Right edge at (58,36): purple(128,0,255) over green(0,200,0) => b>100, r>50
    const Color cur_right = sw_stretch->get_pixel(58, 36);
    CHECK(cur_right.blue() > 100 && cur_right.red() > 50);
    // Pause frame 0 (tick incremented once by gfx.update() -> tick=1 -> pf=0)
    CHECK(near_color(sw_stretch->get_pixel(56, 72), 10, 20, 30, 255, 2));

    // Advance 8 ticks -> pause frame 1; switch to tiled mode (stretch=false).
    win.set_stretch(false);
    win.set_cursor_rect(Rect(0, 0, 0, 0));
    for (int i = 0; i < 8; ++i) gfx.update();
    auto sw_tile = gfx.snap_to_bitmap();
    // Tiled top border repeats at +32px: x=16+32=48..63 is red again (vs stretched yellow)!
    CHECK(near_color(sw_tile->get_pixel(52, 4), 220, 0, 0, 255, 2));
    // Tiled bg (x=90 < 128) stays in left 64px green region? x=90 is in [64..127] => blue!
    // Check x=60 (tiled green) vs x=70 (tiled blue).
    CHECK(sw_tile->get_pixel(60, 40).green() > 180);
    CHECK(sw_tile->get_pixel(70, 40).blue() > 180);
    // Pause frame 1 at tick=9 -> (9/8)&3 == 1
    CHECK(near_color(sw_tile->get_pixel(56, 72), 40, 50, 60, 255, 2));
    win.dispose();

    // 3. Bitmap edge cases: negative src_rect blt shift, opacity blend, stretch_blt,
    // hue_change (-120/360/NaN), and clipped gradient_fill_rect (H & V).
    Bitmap src(10, 10);
    src.fill_rect(0, 0, 10, 10, Color(200, 0, 0, 255));
    Bitmap dst(20, 20);
    dst.fill_rect(0, 0, 20, 20, Color(0, 0, 100, 255));
    // src_rect starts at x=-3 (3px outside left edge) -> dst starts writing at x=5+3=8
    CHECK(dst.blt(5, 2, src, Rect(-3, 0, 10, 10), 128));
    CHECK(near_color(dst.get_pixel(6, 5), 0, 0, 100, 255, 0));    // untouched
    CHECK(dst.get_pixel(9, 5).red() > 90 && dst.get_pixel(9, 5).blue() > 40);  // blended
    // Negative-dimension src_rect or dest_rect returns false safely
    CHECK(!dst.blt(0, 0, src, Rect(0, 0, -4, 4), 255));
    CHECK(!dst.stretch_blt(Rect(0, 0, -4, 4), src, src.rect(), 255));

    // hue_change negative / 360 / NaN
    Bitmap hue_bmp(4, 4);
    hue_bmp.fill_rect(0, 0, 4, 4, Color(0, 255, 0, 255));
    hue_bmp.hue_change(360.0);
    CHECK(near_color(hue_bmp.get_pixel(1, 1), 0, 255, 0, 255, 0));
    hue_bmp.hue_change(std::numeric_limits<double>::quiet_NaN());
    CHECK(near_color(hue_bmp.get_pixel(1, 1), 0, 255, 0, 255, 0));
    hue_bmp.hue_change(-120.0);  // Green -> Red
    CHECK(near_color(hue_bmp.get_pixel(1, 1), 255, 0, 0, 255, 2));

    // Clipped horizontal & vertical gradient_fill_rect
    Bitmap grad(10, 10);
    grad.gradient_fill_rect(-4, 0, 9, 2, Color(0, 0, 0, 255), Color(255, 0, 0, 255), false);
    // col 0 corresponds to t = (0 - (-4)) / (9 - 1) = 4/8 = 0.5 -> ~128
    CHECK(near_color(grad.get_pixel(0, 0), 128, 0, 0, 255, 2));
    CHECK(near_color(grad.get_pixel(4, 0), 255, 0, 0, 255, 0));
    grad.gradient_fill_rect(0, 0, 2, 11, Color(0, 0, 0, 255), Color(0, 200, 0, 255), true);
    CHECK(near_color(grad.get_pixel(0, 0), 0, 0, 0, 255, 0));
    CHECK(near_color(grad.get_pixel(0, 5), 0, 100, 0, 255, 2));
}

void test_tilemap_flash_and_sprite_pattern() {
    platform::host::GraphicsHeadlessBackend backend;
    CHECK(backend.init(160, 128));
    backend.set_clear_color(0, 0, 0, 255);
    GraphicsContext gfx(backend, 160, 128);

    // 1. Tilemap#flash_data: RGB444 decoding, zero cell dark, 32-frame pulse modulation,
    // viewport clipping, Z-layer ordering, and flash-only tilemap (no map_data).
    Bitmap tileset(256, 32, &backend);
    tileset.fill_rect(0, 0, 32, 32, Color(0, 0, 0, 255));  // tile 384: dark

    Table map_data(4, 2, 1);
    for (int col = 0; col < 4; ++col) {
        map_data.set(col, 0, 0, 384);
        map_data.set(col, 1, 0, 384);
    }

    Table flash_data(4, 2);
    flash_data.set(0, 0, 0x0F00);  // pure red:   (255,   0,   0)
    flash_data.set(1, 0, 0x00F0);  // pure green: (  0, 255,   0)
    flash_data.set(2, 0, 0x000F);  // pure blue:  (  0,   0, 255)
    flash_data.set(3, 0, 0x0000);  // zero cell must remain dark
    flash_data.set(0, 1, 0x0F84);  // mixed:      (255, 136,  68)

    Tilemap tm(&gfx);
    tm.set_tileset(&tileset);
    tm.set_map_data(&map_data);
    tm.set_flash_data(&flash_data);

    // Frame 0 (before update) peaks at alpha=128 over black => (128, 0, 0).
    backend.begin_frame();
    gfx.render_scene();
    backend.end_frame();
    auto sf0 = gfx.snap_to_bitmap();
    CHECK(tm.flash_frame() == 0);
    CHECK(near_color(sf0->get_pixel(16, 16), 128, 0, 0, 255, 2));
    CHECK(near_color(sf0->get_pixel(48, 16), 0, 128, 0, 255, 2));
    CHECK(near_color(sf0->get_pixel(80, 16), 0, 0, 128, 255, 2));
    CHECK(near_color(sf0->get_pixel(112, 16), 0, 0, 0, 255, 0));
    const Color mixed0 = sf0->get_pixel(16, 48);
    CHECK(mixed0.red() > mixed0.green() && mixed0.green() > mixed0.blue() && mixed0.blue() > 20);

    // Step 16 updates to reach trough (flash_frame=16 => alpha=32 over black).
    for (int i = 0; i < 16; ++i) gfx.update();
    CHECK(tm.flash_frame() == 16);
    auto sf16 = gfx.snap_to_bitmap();
    const Color red_trough = sf16->get_pixel(16, 16);
    CHECK(near_color(red_trough, 32, 0, 0, 255, 2));
    CHECK(red_trough.red() < sf0->get_pixel(16, 16).red());

    // Step 16 more updates to wrap 32-frame cycle back to peak (flash_frame=0 => alpha=128).
    for (int i = 0; i < 16; ++i) gfx.update();
    CHECK(tm.flash_frame() == 0);
    auto sf32 = gfx.snap_to_bitmap();
    CHECK(near_color(sf32->get_pixel(16, 16), 128, 0, 0, 255, 2));

    // Character sprite at z=0 (sort_rank=1) draws above ground flash (sort_rank=0).
    Bitmap white_sp_bmp(16, 16, &backend);
    white_sp_bmp.fill_rect(0, 0, 16, 16, Color(240, 240, 240, 255));
    Sprite on_tile(&gfx);
    on_tile.set_bitmap(&white_sp_bmp);
    on_tile.set_x(8);
    on_tile.set_y(8);
    on_tile.set_z(0);
    backend.begin_frame();
    gfx.render_scene();
    backend.end_frame();
    auto sf_sp = gfx.snap_to_bitmap();
    CHECK(near_color(sf_sp->get_pixel(16, 16), 240, 240, 240, 255, 2));
    CHECK(near_color(sf_sp->get_pixel(4, 4), 128, 0, 0, 255, 2));
    on_tile.dispose();

    // Flash respects viewport clipping and still renders without map_data.
    Viewport clip_vp(&gfx, 0, 0, 48, 64);
    tm.set_viewport(&clip_vp);
    tm.set_map_data(nullptr);
    backend.begin_frame();
    gfx.render_scene();
    backend.end_frame();
    auto sf_clip = gfx.snap_to_bitmap();
    CHECK(near_color(sf_clip->get_pixel(16, 16), 128, 0, 0, 255, 2));
    CHECK(near_color(sf_clip->get_pixel(40, 16), 0, 128, 0, 255, 2));
    CHECK(near_color(sf_clip->get_pixel(56, 16), 0, 0, 0, 255, 0));
    CHECK(near_color(sf_clip->get_pixel(80, 16), 0, 0, 0, 255, 0));
    tm.dispose();
    clip_vp.dispose();

    // 2. Sprite#pattern: tiled + scrolled + zoomed + opacity + non-tiled + clipping + z-order + blend.
    Bitmap base_bmp(32, 32, &backend);
    base_bmp.fill_rect(0, 0, 32, 32, Color(20, 20, 20, 255));
    Bitmap pat_bmp(8, 8, &backend);
    pat_bmp.fill_rect(0, 0, 4, 8, Color(255, 0, 0, 255));  // left half red
    pat_bmp.fill_rect(4, 0, 4, 8, Color(0, 0, 255, 255));  // right half blue

    Sprite sp(&gfx);
    sp.set_bitmap(&base_bmp);
    sp.set_x(20);
    sp.set_y(20);
    sp.set_pattern(&pat_bmp);
    sp.set_pattern_tile(true);
    sp.set_pattern_opacity(255);
    sp.set_pattern_scroll_x(0);
    sp.set_pattern_scroll_y(0);
    sp.set_pattern_zoom_x(1.0f);
    sp.set_pattern_zoom_y(1.0f);

    gfx.update();
    auto sp_tiled = gfx.snap_to_bitmap();
    CHECK(near_color(sp_tiled->get_pixel(21, 25), 255, 0, 0, 255, 2));
    CHECK(near_color(sp_tiled->get_pixel(25, 25), 0, 0, 255, 255, 2));
    CHECK(near_color(sp_tiled->get_pixel(29, 25), 255, 0, 0, 255, 2));
    // Must never bleed outside sprite destination rect [20..51] x [20..51].
    CHECK(near_color(sp_tiled->get_pixel(19, 25), 0, 0, 0, 255, 0));
    CHECK(near_color(sp_tiled->get_pixel(52, 25), 0, 0, 0, 255, 0));
    CHECK(near_color(sp_tiled->get_pixel(25, 19), 0, 0, 0, 255, 0));
    CHECK(near_color(sp_tiled->get_pixel(25, 52), 0, 0, 0, 255, 0));

    // Scroll X=4 flips red/blue positions inside the tile.
    sp.set_pattern_scroll_x(4);
    gfx.update();
    auto sp_scroll = gfx.snap_to_bitmap();
    CHECK(near_color(sp_scroll->get_pixel(21, 25), 0, 0, 255, 255, 2));
    CHECK(near_color(sp_scroll->get_pixel(25, 25), 255, 0, 0, 255, 2));
    CHECK(near_color(sp_scroll->get_pixel(19, 25), 0, 0, 0, 255, 0));
    CHECK(near_color(sp_scroll->get_pixel(52, 25), 0, 0, 0, 255, 0));

    // Zoom 2x with scroll_x=2 => tile_w=16, offset=4px => [20..23] red, [24..31] blue, [32..39] red.
    sp.set_pattern_zoom_x(2.0f);
    sp.set_pattern_zoom_y(2.0f);
    sp.set_pattern_scroll_x(2);
    gfx.update();
    auto sp_zoom = gfx.snap_to_bitmap();
    CHECK(near_color(sp_zoom->get_pixel(21, 25), 255, 0, 0, 255, 2));
    CHECK(near_color(sp_zoom->get_pixel(26, 25), 0, 0, 255, 255, 2));
    CHECK(near_color(sp_zoom->get_pixel(34, 25), 255, 0, 0, 255, 2));
    CHECK(near_color(sp_zoom->get_pixel(52, 25), 0, 0, 0, 255, 0));

    // Pattern opacity blends over sprite base (20,20,20).
    sp.set_pattern_zoom_x(1.0f);
    sp.set_pattern_zoom_y(1.0f);
    sp.set_pattern_scroll_x(0);
    sp.set_pattern_opacity(128);
    gfx.update();
    auto sp_op = gfx.snap_to_bitmap();
    const Color op_px = sp_op->get_pixel(21, 25);
    CHECK(op_px.red() > 120 && op_px.red() < 155 && op_px.green() < 20 && op_px.blue() < 20);

    // Non-tiled pattern stretches a single quad across the sprite (no repeat at +8px).
    sp.set_pattern_tile(false);
    sp.set_pattern_opacity(255);
    gfx.update();
    auto sp_stretch = gfx.snap_to_bitmap();
    CHECK(near_color(sp_stretch->get_pixel(21, 25), 255, 0, 0, 255, 2));
    CHECK(near_color(sp_stretch->get_pixel(33, 25), 255, 0, 0, 255, 2));
    CHECK(near_color(sp_stretch->get_pixel(38, 25), 0, 0, 255, 255, 2));
    CHECK(near_color(sp_stretch->get_pixel(49, 25), 0, 0, 255, 255, 2));
    CHECK(near_color(sp_stretch->get_pixel(52, 25), 0, 0, 0, 255, 0));

    // Sibling sprite created after sp at the same z=0 must draw above sp's pattern.
    Bitmap sibling_bmp(12, 12, &backend);
    sibling_bmp.fill_rect(0, 0, 12, 12, Color(255, 255, 0, 255));
    Sprite sibling(&gfx);
    sibling.set_bitmap(&sibling_bmp);
    sibling.set_x(24);
    sibling.set_y(24);
    sibling.set_z(0);
    gfx.update();
    auto sp_order = gfx.snap_to_bitmap();
    CHECK(near_color(sp_order->get_pixel(26, 26), 255, 255, 0, 255, 2));
    sibling.dispose();

    // Additive pattern blend adds onto base color.
    base_bmp.fill_rect(0, 0, 32, 32, Color(100, 100, 100, 255));
    Bitmap blue_pat(8, 8, &backend);
    blue_pat.fill_rect(0, 0, 8, 8, Color(0, 0, 255, 255));
    sp.set_pattern(&blue_pat);
    sp.set_pattern_blend_type(pal::BlendType::Additive);
    sp.set_pattern_opacity(100);
    gfx.update();
    auto sp_add = gfx.snap_to_bitmap();
    CHECK(near_color(sp_add->get_pixel(25, 25), 100, 100, 200, 255, 3));

    // Reassigning the same Bitmap must preserve src_rect; a different Bitmap resets it.
    sp.set_pattern(nullptr);
    sp.set_src_rect(Rect(4, 5, 8, 9));
    sp.set_bitmap(&base_bmp);
    CHECK(sp.src_rect().x == 4 && sp.src_rect().y == 5 &&
          sp.src_rect().width == 8 && sp.src_rect().height == 9);
    sp.set_bitmap(&pat_bmp);
    CHECK(sp.src_rect().x == 0 && sp.src_rect().y == 0 &&
          sp.src_rect().width == 8 && sp.src_rect().height == 8);
    sp.dispose();
}

void test_turbo_mode_frame_skip() {
    platform::host::GraphicsHeadlessBackend backend;
    CHECK(backend.init(64, 64));
    backend.set_clear_color(0, 0, 0, 255);
    GraphicsContext gfx(backend, 64, 64);

    // Baseline: turbo disabled renders every frame.
    CHECK(!gfx.turbo_mode());
    for (int i = 0; i < 6; ++i) {
        gfx.update();
    }
    CHECK(gfx.frame_count() == 6);
    CHECK(gfx.rendered_frame_count() == 6);

    // Arm Sprite#flash and a Tilemap before enabling turbo mode.
    Bitmap red_bmp(16, 16, &backend);
    red_bmp.fill_rect(0, 0, 16, 16, Color(255, 0, 0, 255));
    Sprite sp(&gfx);
    sp.set_bitmap(&red_bmp);
    sp.set_x(0);
    sp.set_y(0);
    sp.flash(Color(255, 255, 255, 255), 6);

    Tilemap tm(&gfx);
    CHECK(tm.flash_frame() == 0);

    // Turbo enabled: 6 updates advance game logic 6 ticks but skip odd frames.
    gfx.set_turbo_mode(true);
    CHECK(gfx.turbo_mode());
    for (int i = 0; i < 6; ++i) {
        gfx.update();
    }
    CHECK(gfx.frame_count() == 12);
    CHECK(gfx.rendered_frame_count() == 9);
    CHECK(tm.flash_frame() == 6);

    // Sprite flash must have stepped through all 6 ticks too (expired -> pure red).
    backend.begin_frame();
    gfx.render_scene();
    backend.end_frame();
    auto flash_done = gfx.snap_to_bitmap();
    CHECK(flash_done != nullptr);
    if (flash_done) {
        CHECK(near_color(flash_done->get_pixel(8, 8), 255, 0, 0, 255, 2));
    }

    // Frozen display and transitions never skip frames under turbo mode.
    gfx.freeze();
    const std::uint64_t rendered_after_freeze = gfx.rendered_frame_count();
    gfx.update();  // frame_count 12 -> 13 (odd), but frozen must still render/present
    CHECK(gfx.frame_count() == 13);
    CHECK(gfx.is_frozen());
    CHECK(gfx.rendered_frame_count() == rendered_after_freeze + 1);

    gfx.transition(4, nullptr, 30);
    for (int i = 0; i < 4; ++i) {
        gfx.update();
    }
    CHECK(!gfx.is_frozen());
    CHECK(!gfx.is_transitioning());
    CHECK(gfx.frame_count() == 17);
    CHECK(gfx.rendered_frame_count() == rendered_after_freeze + 5);

    sp.dispose();
    tm.dispose();
}

void test_rgss1_wave_plane_viewport_transition_and_batch() {
    platform::host::GraphicsHeadlessBackend backend;
    CHECK(backend.init(160, 128));
    backend.set_clear_color(0, 0, 0, 255);
    GraphicsContext gfx(backend, 160, 128);

    // 1. Sprite#wave_* horizontal sine displacement, phase wrap, negative amp, and bush split.
    {
        Bitmap bar(16, 32, &backend);
        bar.fill_rect(0, 0, 16, 32, Color(240, 80, 40, 255));
        Sprite w(&gfx);
        w.set_bitmap(&bar);
        w.set_x(50);
        w.set_y(16);
        w.set_wave_amp(12.0f);
        w.set_wave_length(32.0f);   // 1 full sine wave across 32px height
        w.set_wave_speed(360.0f);   // 6 deg/frame
        w.set_wave_phase(0.0f);
        w.set_bush_depth(5);        // top_h = 27 (non-even split to test exact seam)
        w.set_bush_opacity(128);

        backend.begin_frame();
        gfx.render_scene();
        backend.end_frame();
        auto s0 = gfx.snap_to_bitmap();
        // At sy=8 (quarter wavelength -> sin(pi/2)=+1): bar shifted right by +12px -> [62..78).
        CHECK(s0->get_pixel(70, 16 + 8).red() > 220);
        CHECK(s0->get_pixel(52, 16 + 8).red() < 20);
        // At sy=24 (three-quarter wavelength -> sin(3pi/2)=-1): shifted left by -12px -> [38..54).
        CHECK(s0->get_pixel(44, 16 + 24).red() > 220);
        CHECK(s0->get_pixel(64, 16 + 24).red() < 20);
        // Exact bush_depth=5 seam: sy=26 (above seam) is full brightness, sy=28 (in bush) is dimmed!
        CHECK(s0->get_pixel(46, 16 + 26).red() > 210);
        CHECK(s0->get_pixel(50, 16 + 28).red() > 80 && s0->get_pixel(50, 16 + 28).red() < 150);

        // Phase advances and wraps cleanly mod 360 across 70 updates.
        for (int i = 0; i < 70; ++i) {
            gfx.update();
        }
        CHECK(w.wave_phase() >= 0.0f && w.wave_phase() < 360.0f);
        // 70 * 6 = 420 -> wraps to 60 deg.
        CHECK(std::fabs(w.wave_phase() - 60.0f) < 0.05f);
        w.dispose();
    }

    // 2. Plane scroll wrapping: non-zero-origin Viewport + vp.ox/oy + fractional zoom + negative ox.
    {
        Bitmap p_tex(10, 10, &backend);
        p_tex.fill_rect(0, 0, 5, 10, Color(255, 0, 0, 255));    // left 5px red
        p_tex.fill_rect(5, 0, 5, 10, Color(0, 0, 255, 255));    // right 5px blue

        // Viewport placed at (37, 23) — NOT a multiple of tile period 10!
        Viewport vp(&gfx, 37, 23, 50, 30);
        vp.set_ox(0);
        vp.set_oy(0);
        Plane pl(&gfx, &vp);
        pl.set_bitmap(&p_tex);
        pl.set_ox(0);
        pl.set_oy(0);
        gfx.update();
        auto sp0 = gfx.snap_to_bitmap();
        // Texture (0,0) MUST align to viewport top-left (37,23): [37..41] red, [42..46] blue!
        CHECK(near_color(sp0->get_pixel(38, 25), 255, 0, 0, 255, 2));
        CHECK(near_color(sp0->get_pixel(43, 25), 0, 0, 255, 255, 2));
        CHECK(near_color(sp0->get_pixel(48, 25), 255, 0, 0, 255, 2));
        // Outside viewport stays black.
        CHECK(near_color(sp0->get_pixel(35, 25), 0, 0, 0, 255, 0));

        // Shift ox + vp.ox = 5 + 10 = 15 (mod 10 == 5) -> swaps red & blue!
        pl.set_ox(5);
        vp.set_ox(10);
        gfx.update();
        auto sp1 = gfx.snap_to_bitmap();
        CHECK(near_color(sp1->get_pixel(38, 25), 0, 0, 255, 255, 2));
        CHECK(near_color(sp1->get_pixel(43, 25), 255, 0, 0, 255, 2));

        // Large negative ox + fractional 1.5x zoom (tile_w = 15.0px -> 7.5px red / 7.5px blue).
        pl.set_ox(-1500);
        vp.set_ox(0);
        pl.set_zoom_x(1.5f);
        pl.set_zoom_y(1.5f);
        gfx.update();
        auto sp2 = gfx.snap_to_bitmap();
        CHECK(near_color(sp2->get_pixel(39, 25), 255, 0, 0, 255, 2));
        CHECK(near_color(sp2->get_pixel(46, 25), 0, 0, 255, 255, 2));
        CHECK(near_color(sp2->get_pixel(54, 25), 255, 0, 0, 255, 2));

        pl.dispose();
        vp.dispose();
    }

    // 3. Viewport#tone + Viewport#color + Viewport#flash(color & nil) + Tilemap#flash_data tone.
    {
        Viewport vp(&gfx, 0, 0, 64, 64);
        Bitmap white_bmp(64, 64, &backend);
        white_bmp.fill_rect(0, 0, 64, 64, Color(200, 100, 50, 255));
        Sprite s(&gfx, &vp);
        s.set_bitmap(&white_bmp);

        // Viewport flash(nil, 2) hides the entire viewport for 2 frames then restores it.
        vp.flash(nullptr, 2);
        backend.begin_frame();
        gfx.render_scene();
        backend.end_frame();
        CHECK(near_color(gfx.snap_to_bitmap()->get_pixel(10, 10), 0, 0, 0, 255, 0));
        gfx.update();  // elapsed=1 (still hidden)
        CHECK(near_color(gfx.snap_to_bitmap()->get_pixel(10, 10), 0, 0, 0, 255, 0));
        gfx.update();  // elapsed=2 -> cleared -> visible again
        CHECK(near_color(gfx.snap_to_bitmap()->get_pixel(10, 10), 200, 100, 50, 255, 2));

        // Viewport flash(Color, 4) decays over 4 frames on top of Viewport#tone.
        vp.set_tone(Tone(-100, 0, 0, 0));
        vp.flash(Color(0, 0, 255, 200), 4);
        backend.begin_frame();
        gfx.render_scene();
        backend.end_frame();
        const Color c_flash0 = gfx.snap_to_bitmap()->get_pixel(10, 10);
        CHECK(c_flash0.blue() > 200);
        for (int i = 0; i < 4; ++i) gfx.update();
        const Color c_after = gfx.snap_to_bitmap()->get_pixel(10, 10);
        CHECK(near_color(c_after, 100, 100, 50, 255, 3));

        // Tilemap#flash_data inside a viewport darkened to black by Viewport#tone(-255,-255,-255,0).
        s.dispose();
        Table flash_tbl(2, 2);
        flash_tbl.set(0, 0, 0x0FFF);
        Tilemap tm(&gfx, &vp);
        tm.set_flash_data(&flash_tbl);
        vp.set_tone(Tone(-255, -255, -255, 0));
        backend.begin_frame();
        gfx.render_scene();
        backend.end_frame();
        CHECK(near_color(gfx.snap_to_bitmap()->get_pixel(16, 16), 0, 0, 0, 255, 2));
        tm.dispose();
        vp.dispose();
    }

    // 4. Tilemap 3-frame autotile smoothness (no double-frame stutter) + pattern 43 symmetry.
    {
        Bitmap at3(288, 128, &backend);  // 3 frames x 96x128
        at3.fill_rect(0, 0, 96, 128, Color(255, 0, 0, 255));
        at3.fill_rect(96, 0, 96, 128, Color(0, 255, 0, 255));
        at3.fill_rect(192, 0, 96, 128, Color(0, 0, 255, 255));
        Table md(2, 1, 1);
        md.set(0, 0, 0, 48);      // pattern 0
        md.set(1, 0, 0, 48 + 43); // pattern 43 (right dead-end cap)
        Tilemap tm(&gfx);
        tm.set_autotile(0, &at3);
        tm.set_map_data(&md);

        // Observe 6 full animation frames (0,1,2,0,1,2): colors must cycle R,G,B,R,G,B!
        const int expect_rgb[6][3] = {
            {255, 0, 0}, {0, 255, 0}, {0, 0, 255},
            {255, 0, 0}, {0, 255, 0}, {0, 0, 255},
        };
        for (int step = 0; step < 6; ++step) {
            backend.begin_frame();
            gfx.render_scene();
            backend.end_frame();
            auto snap = gfx.snap_to_bitmap();
            CHECK(near_color(snap->get_pixel(16, 16), expect_rgb[step][0],
                             expect_rgb[step][1], expect_rgb[step][2], 255, 2));
            for (int tick = 0; tick < 16; ++tick) gfx.update();
        }
        tm.dispose();
    }

    // 5. Graphics.transition(0) immediate unfreeze + colored mask + 3DS TEV planner pixel accuracy.
    {
        Bitmap red_bg(160, 128, &backend);
        red_bg.fill_rect(0, 0, 160, 128, Color(255, 0, 0, 255));
        Bitmap green_bg(160, 128, &backend);
        green_bg.fill_rect(0, 0, 160, 128, Color(0, 255, 0, 255));
        Sprite s(&gfx);
        s.set_bitmap(&red_bg);
        gfx.update();
        gfx.freeze();
        s.set_bitmap(&green_bg);
        // transition(0) must unfreeze AND render live scene immediately so snap_to_bitmap sees green.
        gfx.transition(0, nullptr, 40);
        CHECK(!gfx.is_frozen() && !gfx.is_transitioning());
        CHECK(near_color(gfx.snap_to_bitmap()->get_pixel(40, 40), 0, 255, 0, 255, 2));
        s.dispose();

        // Exhaustively verify PICA200 6-stage TEV transition planner against RGSS1 float formula.
        const std::uint32_t vagues[] = {1, 8, 20, 40, 100, 180, 255};
        const float progresses[] = {0.0f, 0.125f, 0.25f, 0.5f, 0.75f, 0.875f, 1.0f};
        const std::uint8_t masks[][3] = {
            {0, 0, 0}, {64, 64, 64}, {128, 128, 128}, {192, 192, 192}, {255, 255, 255},
            {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {200, 120, 40},
        };
        for (std::uint32_t v_u8 : vagues) {
            const float v = static_cast<float>(v_u8) / 255.0f;
            for (float p : progresses) {
                const TransitionTevPlan plan = plan_transition_tev(p, v_u8);
                CHECK(plan.stage_count >= 1 && plan.stage_count <= TransitionTevPlan::kMaxAlphaStages);
                for (const auto& rgb : masks) {
                    const int tev_a = static_cast<int>(
                        simulate_transition_tev_alpha(rgb[0], rgb[1], rgb[2], plan));
                    if (p == 0.0f) {
                        CHECK(tev_a == 255);
                    } else if (p == 1.0f) {
                        CHECK(tev_a == 0);
                    }
                    const float lum = (0.299f * rgb[0] + 0.587f * rgb[1] + 0.114f * rgb[2]) / 255.0f;
                    const bool is_gray = (rgb[0] == rgb[1] && rgb[1] == rgb[2]);
                    const float eps = is_gray ? (2.0f / 255.0f) : (3.0f / 255.0f);
                    const auto ref_alpha = [&](float l) -> int {
                        const float reveal = std::clamp((p * (1.0f + v) - l) / v, 0.0f, 1.0f);
                        return static_cast<int>(std::lround((1.0f - reveal) * 255.0f));
                    };
                    const int lo = ref_alpha(lum - eps) - 2;
                    const int hi = ref_alpha(lum + eps) + 2;
                    CHECK(tev_a >= lo && tev_a <= hi);
                }
            }
        }
    }

    // 6. Multi-page TEX_PICA PackedPageBatchVisitor: 4 pages decoded/synced in ONE single pass.
    {
        platform::host::GraphicsHeadlessBackend small_backend(4 * 256);
        CHECK(small_backend.init(32, 8));
        pal::TexPicaHeader hdr{32, 8, 4, 4, 1, 8, 8, pal::PixelFormat::RGBA8888, 0};
        std::vector<pal::TexPageDesc> descs(4);
        std::vector<std::vector<std::uint8_t>> payloads(4);
        for (int i = 0; i < 4; ++i) {
            std::vector<std::uint8_t> rgba(8 * 8 * 4);
            for (int p = 0; p < 64; ++p) {
                rgba[p * 4 + 0] = static_cast<std::uint8_t>(40 + i * 60);
                rgba[p * 4 + 1] = static_cast<std::uint8_t>(220 - i * 40);
                rgba[p * 4 + 2] = static_cast<std::uint8_t>(30 + i * 50);
                rgba[p * 4 + 3] = 255;
            }
            payloads[i].resize(256);
            CHECK(pica::swizzle_rgba_region_to_pica(rgba.data(), 32, 0, 0, 8, 8,
                                                    payloads[i].data(), 8, 8,
                                                    pal::PixelFormat::RGBA8888));
            descs[i] = {8, 8, 8, 8, 256};
        }
        int single_calls = 0;
        int batch_calls = 0;
        auto single_loader = [&](std::size_t idx) -> Bitmap::PackedPageData {
            ++single_calls;
            auto buf = std::make_shared<std::vector<std::uint8_t>>(payloads.at(idx));
            return {std::shared_ptr<const std::uint8_t>(buf, buf->data()), buf->size()};
        };
        auto batch_visitor = [&](const std::size_t* indices, std::size_t count,
                                 const Bitmap::PackedPageCallback& on_page) -> bool {
            ++batch_calls;
            for (std::size_t k = 0; k < count; ++k) {
                const auto& data = payloads.at(indices[k]);
                if (!on_page(indices[k], data.data(), data.size())) return false;
            }
            return true;
        };

        auto bmp = Bitmap::from_tex_pica(hdr, descs, {}, &small_backend, single_loader, batch_visitor);
        CHECK(bmp != nullptr);
        if (bmp) {
            // Syncing all 4 cold pages uses 1 batch call and 0 single-page calls!
            bmp->sync_to_backend(small_backend);
            CHECK(batch_calls == 1 && single_calls == 0);

            // Multi-page raw_data() / decode_region() uses 1 batch call (headless doesn't expose packed ptr).
            const auto full = bmp->raw_data();
            CHECK(full.size() == 32 * 8 * 4);
            CHECK(batch_calls == 2 && single_calls == 0);
            CHECK(full[(0 * 32 + 2) * 4 + 0] == 40);
            CHECK(full[(0 * 32 + 26) * 4 + 0] == 220);

            // Single-page get_pixel still uses single_loader directly without batch overhead.
            CHECK(near_color(bmp->get_pixel(18, 4), 160, 140, 130, 255, 0));
            CHECK(single_calls == 1 && batch_calls == 2);
            bmp->dispose();
        }
    }
}

void test_visual_fidelity_effects_hardening() {
    // 1. Bitmap#blur: uniform preservation + impulse spread + premultiplied alpha RGB safety.
    {
        Bitmap bmp(9, 9);
        bmp.fill_rect(0, 0, 9, 9, Color(0, 0, 0, 0));
        bmp.set_pixel(4, 4, Color(200, 100, 50, 255));
        bmp.blur();
        // Center and 8 neighbors share premultiplied RGB (200,100,50) with alpha ~255/9 = 28.
        CHECK(near_color(bmp.get_pixel(4, 4), 200, 100, 50, 28, 1));
        CHECK(near_color(bmp.get_pixel(3, 3), 200, 100, 50, 28, 1));
        CHECK(near_color(bmp.get_pixel(5, 5), 200, 100, 50, 28, 1));
        CHECK(near_color(bmp.get_pixel(0, 0), 0, 0, 0, 0, 0));

        // Uniform opaque bitmap remains bit-exact after blur.
        Bitmap solid(8, 8);
        solid.fill_rect(0, 0, 8, 8, Color(42, 137, 211, 255));
        solid.blur();
        CHECK(near_color(solid.get_pixel(0, 0), 42, 137, 211, 255, 0));
        CHECK(near_color(solid.get_pixel(4, 4), 42, 137, 211, 255, 0));
    }

    // 2. Bitmap#radial_blur: NaN/zero-angle safety + rotational smearing around center.
    {
        Bitmap bmp(17, 17);
        bmp.clear();
        bmp.fill_rect(8, 2, 1, 13, Color(240, 80, 40, 255));  // vertical spoke through center
        bmp.radial_blur(std::numeric_limits<double>::quiet_NaN(), 8);
        CHECK(near_color(bmp.get_pixel(8, 8), 240, 80, 40, 255, 0));
        bmp.radial_blur(0.0, 8);
        CHECK(near_color(bmp.get_pixel(8, 8), 240, 80, 40, 255, 0));
        bmp.radial_blur(60.0, 12);
        // Center stays bright opaque; off-axis pixels adjacent to top of spoke pick up rotational smear.
        CHECK(near_color(bmp.get_pixel(8, 8), 240, 80, 40, 255, 2));
        CHECK(bmp.get_pixel(10, 3).alpha() > 0.0);
        CHECK(bmp.get_pixel(6, 3).alpha() > 0.0);
    }

    // 3. Bitmap#gradient_fill_rect: horizontal, vertical, alpha, 1x1, and clipped negative origin.
    {
        Bitmap bmp(16, 16);
        bmp.clear();
        bmp.gradient_fill_rect(0, 0, 16, 4, Color(0, 0, 255, 255), Color(255, 0, 0, 55), false);
        CHECK(near_color(bmp.get_pixel(0, 1), 0, 0, 255, 255, 1));
        CHECK(near_color(bmp.get_pixel(15, 1), 255, 0, 0, 55, 1));
        CHECK(bmp.get_pixel(7, 1).red() > 100.0 && bmp.get_pixel(7, 1).blue() > 100.0);

        bmp.gradient_fill_rect(0, 4, 4, 12, Color(0, 255, 0, 255), Color(0, 0, 255, 255), true);
        CHECK(near_color(bmp.get_pixel(1, 4), 0, 255, 0, 255, 1));
        CHECK(near_color(bmp.get_pixel(1, 15), 0, 0, 255, 255, 1));

        // 1x1 gradient does not divide by zero.
        bmp.gradient_fill_rect(10, 10, 1, 1, Color(12, 34, 56, 200), Color(99, 99, 99, 255), false);
        CHECK(near_color(bmp.get_pixel(10, 10), 12, 34, 56, 200, 0));

        // Clipped negative-origin rect interpolates from true logical start.
        bmp.gradient_fill_rect(-4, 8, 9, 2, Color(0, 0, 0, 255), Color(200, 0, 0, 255), false);
        CHECK(near_color(bmp.get_pixel(0, 8), 100, 0, 0, 255, 2));
        CHECK(near_color(bmp.get_pixel(4, 8), 200, 0, 0, 255, 1));
    }

    // 4. Font#outline / out_color / shadow: single-pass max-coverage prevents 8x alpha compounding.
    {
        Bitmap bmp(64, 32);
        bmp.clear();
        bmp.font().size = 16;
        bmp.font().color = Color(255, 255, 255, 255);
        bmp.font().outline = true;
        bmp.font().out_color = Color(0, 0, 200, 128);  // 50% alpha blue outline
        bmp.font().shadow = false;
        bmp.draw_text(4, 4, 56, 24, "HI", 0);

        int outline_pixels = 0;
        int overblended_outline_pixels = 0;
        for (std::int32_t y = 0; y < 32; ++y) {
            for (std::int32_t x = 0; x < 64; ++x) {
                const Color p = bmp.get_pixel(x, y);
                if (p.alpha() > 10.0 && p.blue() > 150.0 && p.red() < 20.0) {
                    ++outline_pixels;
                    // Pure outline pixels must stay near out_color.alpha (128), NOT ~254 from 8x overdraw!
                    if (p.alpha() > 140.0) {
                        ++overblended_outline_pixels;
                    }
                }
            }
        }
        CHECK(outline_pixels > 10);
        CHECK(overblended_outline_pixels == 0);

        // With both outline AND shadow enabled, dark shadow peeks beyond (+2,+2) of outline.
        Bitmap bmp_sh(64, 32);
        bmp_sh.clear();
        bmp_sh.font().size = 16;
        bmp_sh.font().color = Color(255, 255, 255, 255);
        bmp_sh.font().outline = true;
        bmp_sh.font().out_color = Color(0, 0, 200, 255);
        bmp_sh.font().shadow = true;
        bmp_sh.draw_text(4, 4, 56, 24, "HI", 0);
        int pure_shadow_pixels = 0;
        for (std::int32_t y = 0; y < 32; ++y) {
            for (std::int32_t x = 0; x < 64; ++x) {
                const Color p = bmp_sh.get_pixel(x, y);
                if (p.alpha() > 40.0 && p.red() < 10.0 && p.green() < 10.0 && p.blue() < 10.0) {
                    ++pure_shadow_pixels;
                }
            }
        }
        CHECK(pure_shadow_pixels > 0);
    }

    // 5. Sprite#wave_* pixel-level horizontal displacement & Graphics.transition edge cases.
    {
        platform::host::GraphicsHeadlessBackend backend;
        CHECK(backend.init(64, 64));
        GraphicsContext gfx(backend, 64, 64);

        Bitmap stripe(8, 32, &backend);
        stripe.fill_rect(0, 0, 8, 32, Color(255, 40, 40, 255));
        Sprite sp(&gfx);
        sp.set_bitmap(&stripe);
        sp.set_x(28.0f);
        sp.set_y(16.0f);
        sp.set_wave_amp(10.0f);
        sp.set_wave_length(32.0f);
        sp.set_wave_phase(0.0f);
        gfx.update();

        auto snap_wave = gfx.snap_to_bitmap();
        CHECK(snap_wave != nullptr);
        if (snap_wave) {
            // Around y = 16 + 8 (quarter wavelength, sin(+pi/2) = +1): shifted right (~x=38).
            // Around y = 16 + 24 (three-quarter wavelength, sin(3pi/2) = -1): shifted left (~x=18).
            CHECK(snap_wave->get_pixel(40, 24).red() > 200.0);
            CHECK(snap_wave->get_pixel(20, 40).red() > 200.0);
            CHECK(snap_wave->get_pixel(20, 24).red() < 10.0);
        }

        // Custom-mask Graphics.transition edge cases: vague=0 (clamped to 1), vague=255,
        // progress 0..1, and disposed mask mid-transition graceful fallback.
        Bitmap frozen_bg(64, 64, &backend);
        frozen_bg.fill_rect(0, 0, 64, 64, Color(220, 20, 20, 255));  // red
        Bitmap live_bg(64, 64, &backend);
        live_bg.fill_rect(0, 0, 64, 64, Color(20, 220, 40, 255));    // green
        Bitmap grad_mask(64, 64, &backend);
        grad_mask.gradient_fill_rect(0, 0, 64, 64, Color(0, 0, 0, 255), Color(255, 255, 255, 255), false);

        sp.set_wave_amp(0.0f);
        sp.set_x(0.0f);
        sp.set_y(0.0f);
        sp.set_bitmap(&frozen_bg);
        gfx.freeze();
        sp.set_bitmap(&live_bg);

        // vague=0 must clamp cleanly to 1 (sharp wipe): at progress 0.5 left side is live green, right is frozen red.
        gfx.transition(2, &grad_mask, 0);
        gfx.update();  // progress = 0.5
        auto mid_sharp = gfx.snap_to_bitmap();
        CHECK(mid_sharp != nullptr);
        if (mid_sharp) {
            CHECK(mid_sharp->get_pixel(8, 32).green() > 200.0);
            CHECK(mid_sharp->get_pixel(56, 32).red() > 200.0);
        }
        // Dispose mask mid-transition -> final update must NOT crash and must finish cleanly on live green!
        grad_mask.dispose();
        gfx.update();  // progress = 1.0
        auto end_sharp = gfx.snap_to_bitmap();
        CHECK(end_sharp != nullptr && !gfx.is_transitioning());
        if (end_sharp) {
            CHECK(near_color(end_sharp->get_pixel(56, 32), 20, 220, 40, 255, 2));
        }

        // vague=255 soft wipe + TEV planner boundary parity at p=0.0 and p=1.0.
        for (std::uint32_t v_edge : {0U, 1U, 255U}) {
            const auto plan0 = plan_transition_tev(0.0f, v_edge);
            const auto plan1 = plan_transition_tev(1.0f, v_edge);
            CHECK(simulate_transition_tev_alpha(0, 0, 0, plan0) == 255);
            CHECK(simulate_transition_tev_alpha(255, 255, 255, plan0) == 255);
            CHECK(simulate_transition_tev_alpha(0, 0, 0, plan1) == 0);
            CHECK(simulate_transition_tev_alpha(255, 255, 255, plan1) == 0);
        }

        backend.shutdown();
    }
}

}  // namespace

int main() {
    test_swizzle_and_etc1();
    test_image_decoders();
    test_bitmap_ops_and_text();
    test_2d_paged_mega_and_cow();
    test_packed_blit_regions();
    test_scene_graph_pixels();
    test_lru_eviction();
    test_tex_pica_release_and_eviction_reload();
    test_rgss1_graphics_audit();
    test_tilemap_flash_and_sprite_pattern();
    test_turbo_mode_frame_skip();
    test_rgss1_wave_plane_viewport_transition_and_batch();
    test_visual_fidelity_effects_hardening();

    if (g_failures > 0) {
        std::cerr << "GRAPHICS TESTS FAILED: " << g_failures << " assertion(s) failed\n";
        return 1;
    }
    std::cout << "PASS: all PocketXP M2 graphics tests succeeded\n";
    return 0;
}
