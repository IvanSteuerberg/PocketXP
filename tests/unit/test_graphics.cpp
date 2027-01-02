// SPDX-License-Identifier: MIT
#include <png.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <utility>
#include <string>
#include <vector>

#include "host/graphics_headless.hpp"
#include "image_decode.hpp"
#include "pocketxp/rgss/bitmap.hpp"
#include "pocketxp/rgss/pica_swizzle.hpp"
#include "pocketxp/rgss/scene.hpp"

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

    if (g_failures > 0) {
        std::cerr << "GRAPHICS TESTS FAILED: " << g_failures << " assertion(s) failed\n";
        return 1;
    }
    std::cout << "PASS: all PocketXP M2 graphics tests succeeded\n";
    return 0;
}
