// SPDX-License-Identifier: MIT
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "pocketxp/pal/audio.hpp"
#include "pocketxp/pal/graphics.hpp"
#include "pocketxp/pal/input.hpp"
#include "pocketxp/pal/ruby_vm.hpp"
#include "pocketxp/rgss/color.hpp"
#include "pocketxp/rgss/font.hpp"
#include "pocketxp/rgss/rect.hpp"
#include "pocketxp/rgss/table.hpp"
#include "pocketxp/rgss/tone.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* expr, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s (%s)\n", message, expr);
        ++g_failures;
    }
}

std::uint32_t read_u32_le(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::int32_t read_i32_le(const std::uint8_t* p) {
    const std::uint32_t bits = read_u32_le(p);
    std::int32_t v = 0;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

std::int16_t read_i16_le(const std::uint8_t* p) {
    const std::uint16_t bits = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8));
    std::int16_t v = 0;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

double read_f64_le(const std::uint8_t* p) {
    std::uint64_t bits = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        bits |= static_cast<std::uint64_t>(p[i]) << (i * 8);
    }
    double v = 0.0;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

// Compile-time interface conformance checks for all PAL contracts.
class NullGraphics final : public pocketxp::pal::IGraphicsBackend {
public:
    bool init(std::uint32_t, std::uint32_t) override { return true; }
    void shutdown() override {}
    void begin_frame() override {}
    void end_frame() override {}
    void present() override {}
    pocketxp::pal::TextureHandle create_texture(const pocketxp::pal::BitmapDesc&,
                                                const void*,
                                                std::size_t) override {
        return {};
    }
    bool update_texture_region(pocketxp::pal::TextureHandle,
                               const pocketxp::pal::ViewportRect&,
                               const void*,
                               std::size_t,
                               std::uint32_t) override {
        return false;
    }
    void destroy_texture(pocketxp::pal::TextureHandle) override {}
    void draw_quad(const pocketxp::pal::SpriteDrawCmd&) override {}
    void set_viewport(const pocketxp::pal::ViewportRect&) override {}
    void set_scissor(bool, const pocketxp::pal::ViewportRect&) override {}
    void freeze_screen() override {}
    void draw_transition(pocketxp::pal::TextureHandle, float, std::uint32_t) override {}
    bool snap_to_rgba(std::vector<std::uint8_t>&, std::uint32_t&, std::uint32_t&) override {
        return false;
    }
    pocketxp::pal::GraphicsMetrics metrics() const override { return {}; }
    void set_virtual_resolution(std::uint32_t, std::uint32_t) override {}
};

class NullAudio final : public pocketxp::pal::IAudioBackend {
public:
    bool init() override { return true; }
    void shutdown() override {}
    void update(double) override {}
    bool play_stream(pocketxp::pal::AudioTrackKind,
                     const std::string&,
                     const pocketxp::pal::AudioPlayParams&) override {
        return false;
    }
    bool play_adpcm_stream(pocketxp::pal::AudioTrackKind,
                           const pocketxp::pal::AdpcmStreamHeader&,
                           const void*,
                           std::size_t,
                           const pocketxp::pal::AudioPlayParams&) override {
        return false;
    }
    void stop(pocketxp::pal::AudioTrackKind) override {}
    void fade(pocketxp::pal::AudioTrackKind, std::uint32_t) override {}
    void set_volume(pocketxp::pal::AudioTrackKind, int) override {}
    void set_pitch(pocketxp::pal::AudioTrackKind, int) override {}
    std::uint64_t position_samples(pocketxp::pal::AudioTrackKind) const override { return 0; }
    bool is_playing(pocketxp::pal::AudioTrackKind) const override { return false; }
    void stop_all_se() override {}
    void pause_all() override {}
    void resume_all() override {}
    bool load_se_cache(const std::string&) override { return false; }
    void clear_se_cache() override {}
};

class NullInput final : public pocketxp::pal::IInputBackend {
public:
    bool init() override { return true; }
    void shutdown() override {}
    void update() override {}
    bool press(pocketxp::pal::Button) const override { return false; }
    bool trigger(pocketxp::pal::Button) const override { return false; }
    bool repeat(pocketxp::pal::Button) const override { return false; }
    int dir4() const override { return 0; }
    int dir8() const override { return 0; }
    bool pressex(std::uint32_t) const override { return false; }
    bool triggerex(std::uint32_t) const override { return false; }
    bool repeatex(std::uint32_t) const override { return false; }
    bool release(pocketxp::pal::Button) const override { return false; }
    bool releaseex(std::uint32_t) const override { return false; }
    std::uint64_t time_us(std::uint32_t) const override { return 0; }
    pocketxp::pal::PointerState pointer() const override { return {}; }
    void set_touch_mouse_mode(pocketxp::pal::TouchMouseMode) override {}
    pocketxp::pal::TouchMouseMode touch_mouse_mode() const override {
        return pocketxp::pal::TouchMouseMode::Absolute;
    }
    void set_virtual_resolution(std::uint32_t, std::uint32_t) override {}
    bool request_text_input(const std::string&,
                            const std::string&,
                            std::size_t,
                            std::string&) override {
        return false;
    }
};

class NullRubyVm final : public pocketxp::pal::IRubyVm {
public:
    bool init(int, char**) override { return true; }
    void shutdown() override {}
    pocketxp::pal::RubyEvalResult eval(const std::string&,
                                         const std::string&,
                                         int) override {
        return {};
    }
    pocketxp::pal::RubyEvalResult eval_file(const std::string&) override { return {}; }
    void add_load_path(const std::string&) override {}
    void run_gc() override {}
    bool initialized() const override { return false; }
};

void test_pal_contracts() {
    using namespace pocketxp::pal;
    check(static_cast<std::uint8_t>(PixelFormat::ETC1) == 0, "ETC1 == 0", "PXP pixel format");
    check(static_cast<std::uint8_t>(PixelFormat::ETC1A4) == 1, "ETC1A4 == 1", "PXP pixel format");
    check(static_cast<std::uint8_t>(PixelFormat::RGBA5551) == 2, "RGBA5551 == 2", "PXP pixel format");
    check(static_cast<std::uint8_t>(PixelFormat::RGBA4444) == 3, "RGBA4444 == 3", "PXP pixel format");
    check(static_cast<std::uint8_t>(PixelFormat::RGBA8888) == 4, "RGBA8888 == 4", "PXP pixel format");

    check(static_cast<std::uint8_t>(BlendType::Normal) == 0, "Normal == 0", "BlendType");
    check(static_cast<std::uint8_t>(BlendType::Additive) == 1, "Additive == 1", "BlendType");
    check(static_cast<std::uint8_t>(BlendType::Subtractive) == 2, "Subtractive == 2", "BlendType");

    TextureHandle h0{};
    TextureHandle h1{42};
    check(!h0.valid() && !static_cast<bool>(h0), "empty handle invalid", "TextureHandle");
    check(h1.valid() && static_cast<bool>(h1) && h1 != h0, "nonzero handle valid", "TextureHandle");

    // Verify 2D texture pagination grid fields for wide strips & tall tilesets.
    TexPicaHeader hdr{};
    hdr.orig_width = 45000;
    hdr.orig_height = 2048;
    hdr.page_stride_x = TexPicaHeader::kMaxPageDimension;
    hdr.page_stride_y = TexPicaHeader::kMaxPageDimension;
    hdr.page_cols = 44;
    hdr.page_rows = 2;
    hdr.page_count = static_cast<std::uint16_t>(hdr.page_cols * hdr.page_rows);
    TilemapPage page{};
    page.col = 43;
    page.row = 1;
    page.src_x_offset = 43u * hdr.page_stride_x;
    page.src_y_offset = 1u * hdr.page_stride_y;
    check(hdr.page_count == 88 && page.src_x_offset == 44032u && page.src_y_offset == 1024u,
          "2D pagination grid", "TexPicaHeader/TilemapPage 2D grid");

    NullGraphics gfx;
    NullAudio audio;
    NullInput input;
    NullRubyVm vm;
    check(gfx.init(640, 480), "gfx.init", "NullGraphics");
    check(audio.init(), "audio.init", "NullAudio");
    check(input.init(), "input.init", "NullInput");
    check(vm.init(0, nullptr), "vm.init", "NullRubyVm");
}

void test_table() {
    using pocketxp::rgss::Table;

    Table empty;
    check(empty.dims() == 1 && empty.xsize() == 0 && empty.ysize() == 1 && empty.zsize() == 1,
          "empty dims", "Default Table shape");
    check(empty.total_elements() == 0, "empty total", "Default Table element count");
    const auto empty_bytes = empty.dump_bytes();
    check(empty_bytes.size() == 20, "empty dump == 20 bytes", "Empty Table wire size");
    Table empty_loaded;
    check(Table::load_bytes(empty_bytes, empty_loaded) && empty_loaded == empty,
          "empty round-trip", "Empty Table load");

    Table neg(-5, -2, -1);
    check(neg.dims() == 3 && neg.xsize() == 0 && neg.ysize() == 0 && neg.zsize() == 0,
          "neg sizes clamped to 0", "Table negative clamp");

    Table t3(3, 2, 2);
    check(t3.dims() == 3 && t3.total_elements() == 12, "3D total", "Table 3D shape");
    check(!t3.in_bounds(-1, 0, 0) && !t3.in_bounds(3, 0, 0) && !t3.in_bounds(0, 2, 0) &&
              !t3.in_bounds(0, 0, 2),
          "out of bounds check", "Table::in_bounds");
    check(!t3.set(3, 0, 0, 99) && t3.get(3, 0, 0) == 0, "OOB set/get", "Table OOB access");

    // Fill with distinct values including int16 extremes.
    std::int16_t seq = -3;
    for (std::int32_t z = 0; z < 2; ++z) {
        for (std::int32_t y = 0; y < 2; ++y) {
            for (std::int32_t x = 0; x < 3; ++x) {
                check(t3.set(x, y, z, seq), "t3.set", "Table::set in bounds");
                ++seq;
            }
        }
    }
    check(t3.set(0, 0, 0, std::numeric_limits<std::int16_t>::min()), "min int16", "Table min");
    check(t3.set(2, 1, 1, std::numeric_limits<std::int16_t>::max()), "max int16", "Table max");

    const auto bytes = t3.dump_bytes();
    check(bytes.size() == 20 + 12 * 2, "3D dump size", "Table wire size");
    check(read_i32_le(bytes.data() + 0) == 3, "header dims", "Table wire dims");
    check(read_i32_le(bytes.data() + 4) == 3, "header xsize", "Table wire xsize");
    check(read_i32_le(bytes.data() + 8) == 2, "header ysize", "Table wire ysize");
    check(read_i32_le(bytes.data() + 12) == 2, "header zsize", "Table wire zsize");
    check(read_i32_le(bytes.data() + 16) == 12, "header total", "Table wire total");
    check(read_i16_le(bytes.data() + 20) == std::numeric_limits<std::int16_t>::min(),
          "elem[0] == INT16_MIN", "Table wire payload[0]");
    check(read_i16_le(bytes.data() + 20 + 11 * 2) == std::numeric_limits<std::int16_t>::max(),
          "elem[11] == INT16_MAX", "Table wire payload[11]");
    // Verify X-fastest layout: (x=1, y=0, z=0) -> index 1; (x=0, y=1, z=0) -> index 3; (x=0, y=0, z=1) -> index 6.
    check(read_i16_le(bytes.data() + 20 + 1 * 2) == t3.get(1, 0, 0), "X stride", "Table X-fastest");
    check(read_i16_le(bytes.data() + 20 + 3 * 2) == t3.get(0, 1, 0), "Y stride", "Table Y stride");
    check(read_i16_le(bytes.data() + 20 + 6 * 2) == t3.get(0, 0, 1), "Z stride", "Table Z stride");

    Table t3_loaded;
    check(Table::load_bytes(bytes, t3_loaded) && t3_loaded == t3,
          "3D round-trip", "Table load_bytes");

    // Resize preserving overlapping cells and zero-filling new cells.
    Table r(2, 2);
    r.set(0, 0, 10);
    r.set(1, 0, 20);
    r.set(0, 1, 30);
    r.set(1, 1, 40);
    r.resize(3, 3, 2);
    check(r.dims() == 3 && r.xsize() == 3 && r.ysize() == 3 && r.zsize() == 2,
          "resize shape", "Table grow shape");
    check(r.get(0, 0, 0) == 10 && r.get(1, 1, 0) == 40, "resize preserved", "Table grow preserve");
    check(r.get(2, 0, 0) == 0 && r.get(0, 2, 0) == 0 && r.get(0, 0, 1) == 0,
          "resize zero-fill", "Table grow zero-fill");
    r.resize(1);
    check(r.dims() == 1 && r.xsize() == 1 && r.ysize() == 1 && r.zsize() == 1 && r.get(0) == 10,
          "resize shrink 1D", "Table shrink");

    // 1D resize preservation, growth zero-fill, bounds, negative clamp.
    Table t1(5);
    for (std::int32_t x = 0; x < 5; ++x) {
        check(t1.set(x, static_cast<std::int16_t>(x + 1)), "t1.set", "Table 1D set");
    }
    check(t1.dims() == 1 && t1.xsize() == 5 && t1.ysize() == 1 && t1.zsize() == 1,
          "1D shape", "Table 1D shape");
    check(t1.in_bounds(0) && t1.in_bounds(4) && !t1.in_bounds(5) && !t1.in_bounds(-1),
          "1D bounds", "Table 1D bounds");
    check(!t1.set(5, 99) && !t1.set(-1, 99) && t1.get(5) == 0 && t1.get(-1) == 0,
          "1D OOB access", "Table 1D OOB");
    t1.resize(3);
    check(t1.dims() == 1 && t1.xsize() == 3 && t1.get(0) == 1 && t1.get(1) == 2 &&
              t1.get(2) == 3,
          "1D shrink preserves prefix", "Table 1D shrink");
    t1.resize(6);
    check(t1.xsize() == 6 && t1.ysize() == 1 && t1.zsize() == 1 && t1.get(2) == 3 &&
              t1.get(3) == 0 && t1.get(5) == 0,
          "1D grow zero-fills", "Table 1D grow");
    t1.resize(-4);
    check(t1.dims() == 1 && t1.xsize() == 0 && t1.total_elements() == 0 && t1.get(0) == 0,
          "1D negative resize", "Table 1D negative clamp");

    // 2D resize preservation, bounds and zero-fill.
    Table t2(3, 2);
    for (std::int32_t y = 0; y < 2; ++y) {
        for (std::int32_t x = 0; x < 3; ++x) {
            check(t2.set(x, y, static_cast<std::int16_t>(x + y * 10 + 1)), "t2.set",
                  "Table 2D set");
        }
    }
    check(t2.dims() == 2 && t2.xsize() == 3 && t2.ysize() == 2 && t2.zsize() == 1,
          "2D shape", "Table 2D shape");
    check(t2.in_bounds(2, 1) && !t2.in_bounds(3, 0) && !t2.in_bounds(0, 2) &&
              !t2.in_bounds(0, 0, 1) && !t2.in_bounds(-1, 0),
          "2D bounds", "Table 2D bounds");
    check(!t2.set(3, 0, 99) && !t2.set(0, 2, 99) && t2.get(3, 0) == 0 && t2.get(0, 2) == 0,
          "2D OOB access", "Table 2D OOB");
    t2.resize(2, 3);
    check(t2.dims() == 2 && t2.xsize() == 2 && t2.ysize() == 3 && t2.zsize() == 1,
          "2D grow shape", "Table 2D grow shape");
    check(t2.get(0, 0) == 1 && t2.get(1, 0) == 2 && t2.get(0, 1) == 11 && t2.get(1, 1) == 12 &&
              t2.get(0, 2) == 0 && t2.get(1, 2) == 0,
          "2D grow preserves overlap", "Table 2D grow preserve");
    t2.resize(4, 1);
    check(t2.xsize() == 4 && t2.ysize() == 1 && t2.total_elements() == 4 && t2.get(0, 0) == 1 &&
              t2.get(1, 0) == 2 && t2.get(2, 0) == 0 && t2.get(3, 0) == 0,
          "2D shrink to 1 row", "Table 2D shrink");
    // 2D wire round-trip preserves dims and shape.
    Table t2_loaded;
    check(Table::load_bytes(t2.dump_bytes(), t2_loaded) && t2_loaded == t2,
          "2D round-trip", "Table 2D wire");

    // Malformed payloads must fail without mutating out.
    Table sentinel(2);
    sentinel.set(0, 77);
    sentinel.set(1, 88);
    check(!Table::load_bytes(nullptr, 20, sentinel), "null rejected", "Table null");
    check(!Table::load_bytes(bytes.data(), 19, sentinel), "short header rejected", "Table short hdr");
    check(!Table::load_bytes(bytes.data(), bytes.size() - 2, sentinel),
          "truncated payload rejected", "Table short payload");

    auto bad_extra = bytes;
    bad_extra.push_back(0);
    check(!Table::load_bytes(bad_extra, sentinel), "extra bytes rejected", "Table trailing");

    auto bad_dims = bytes;
    bad_dims[0] = 4;
    check(!Table::load_bytes(bad_dims, sentinel), "dims=4 rejected", "Table bad dims");

    auto bad_1d = empty_bytes;
    bad_1d[8] = 2;  // ysize = 2 while dims = 1
    check(!Table::load_bytes(bad_1d, sentinel), "1D ysize!=1 rejected", "Table bad 1D");

    auto bad_total = bytes;
    bad_total[16] = 11;  // mismatch total_elements
    check(!Table::load_bytes(bad_total, sentinel), "bad total rejected", "Table mismatch total");

    check(sentinel.dims() == 1 && sentinel.xsize() == 2 && sentinel.get(0) == 77 &&
              sentinel.get(1) == 88,
          "sentinel untouched", "Table load failure safety");
}

void test_color() {
    using pocketxp::rgss::Color;

    Color def;
    check(def.red() == 0.0 && def.green() == 0.0 && def.blue() == 0.0 && def.alpha() == 0.0,
          "default Color", "Color default ctor");

    Color c3(10.5, 20.25, 30.75);
    check(c3.alpha() == 255.0, "default alpha == 255", "Color 3-arg ctor");

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    Color clamped(-10.0, 300.0, nan, inf);
    check(clamped.red() == 0.0 && clamped.green() == 255.0 && clamped.blue() == 0.0 &&
              clamped.alpha() == 255.0,
          "Color clamping", "Color clamp bounds");

    clamped.set(12.5, 64.0, 192.25, 128.5);
    const auto bytes = clamped.dump_bytes();
    check(bytes.size() == 32, "Color dump size", "Color wire size");
    check(read_f64_le(bytes.data() + 0) == 12.5, "red wire", "Color wire red");
    check(read_f64_le(bytes.data() + 8) == 64.0, "green wire", "Color wire green");
    check(read_f64_le(bytes.data() + 16) == 192.25, "blue wire", "Color wire blue");
    check(read_f64_le(bytes.data() + 24) == 128.5, "alpha wire", "Color wire alpha");

    Color loaded;
    check(Color::load_bytes(bytes, loaded) && loaded == clamped,
          "Color round-trip", "Color load_bytes");

    // Out-of-range wire doubles get clamped on load.
    auto oob = bytes;
    const double neg = -99.0;
    const double big = 999.0;
    std::memcpy(oob.data() + 0, &neg, sizeof(neg));
    std::memcpy(oob.data() + 8, &big, sizeof(big));
    Color oob_loaded;
    check(Color::load_bytes(oob, oob_loaded) && oob_loaded.red() == 0.0 &&
              oob_loaded.green() == 255.0,
          "Color load clamps", "Color wire clamping");

    Color sentinel(1.0, 2.0, 3.0, 4.0);
    check(!Color::load_bytes(nullptr, 32, sentinel), "null rejected", "Color null");
    check(!Color::load_bytes(bytes.data(), 31, sentinel), "short rejected", "Color short");
    check(sentinel == Color(1.0, 2.0, 3.0, 4.0), "sentinel untouched", "Color load safety");

    // Marshal 4.8 wire edge cases: NaN, infinities and negative values clamp on load.
    {
        const double neg_inf = -std::numeric_limits<double>::infinity();
        auto edge = bytes;
        std::memcpy(edge.data() + 0, &inf, sizeof(inf));
        std::memcpy(edge.data() + 8, &neg, sizeof(neg));
        std::memcpy(edge.data() + 16, &nan, sizeof(nan));
        std::memcpy(edge.data() + 24, &neg_inf, sizeof(neg_inf));
        Color edge_loaded;
        check(Color::load_bytes(edge, edge_loaded) && edge_loaded.red() == 255.0 &&
                  edge_loaded.green() == 0.0 && edge_loaded.blue() == 0.0 &&
                  edge_loaded.alpha() == 0.0,
              "Color wire special values clamp", "Color Marshal edge values");
        Color neg_all(-1.0, -0.5, -255.0, -0.001);
        check(neg_all.red() == 0.0 && neg_all.green() == 0.0 && neg_all.blue() == 0.0 &&
                  neg_all.alpha() == 0.0,
              "Color negative clamp", "Color negative values");
    }
}

void test_tone() {
    using pocketxp::rgss::Tone;

    Tone def;
    check(def.red() == 0.0 && def.green() == 0.0 && def.blue() == 0.0 && def.gray() == 0.0,
          "default Tone", "Tone default ctor");

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    Tone clamped(-300.0, 300.0, nan, -10.0);
    check(clamped.red() == -255.0 && clamped.green() == 255.0 && clamped.blue() == 0.0 &&
              clamped.gray() == 0.0,
          "Tone clamping low", "Tone clamp bounds");
    clamped.set_gray(inf);
    check(clamped.gray() == 255.0, "Tone gray +inf", "Tone gray upper clamp");

    Tone t(-64.5, 0.0, 128.25, 200.75);
    const auto bytes = t.dump_bytes();
    check(bytes.size() == 32, "Tone dump size", "Tone wire size");
    check(read_f64_le(bytes.data() + 0) == -64.5, "red wire", "Tone wire red");
    check(read_f64_le(bytes.data() + 8) == 0.0, "green wire", "Tone wire green");
    check(read_f64_le(bytes.data() + 16) == 128.25, "blue wire", "Tone wire blue");
    check(read_f64_le(bytes.data() + 24) == 200.75, "gray wire", "Tone wire gray");

    Tone loaded;
    check(Tone::load_bytes(bytes, loaded) && loaded == t, "Tone round-trip", "Tone load_bytes");

    Tone sentinel(5.0, -5.0, 10.0, 20.0);
    check(!Tone::load_bytes(nullptr, 32, sentinel), "null rejected", "Tone null");
    check(!Tone::load_bytes(bytes.data(), 16, sentinel), "short rejected", "Tone short");
    check(sentinel == Tone(5.0, -5.0, 10.0, 20.0), "sentinel untouched", "Tone load safety");

    // Marshal 4.8 wire edge cases: out-of-range / NaN / infinite doubles clamp on load.
    {
        const double neg_big = -1000.0;
        const double pos_big = 1000.0;
        const double neg_inf = -std::numeric_limits<double>::infinity();
        auto edge = bytes;
        std::memcpy(edge.data() + 0, &neg_big, sizeof(neg_big));
        std::memcpy(edge.data() + 8, &pos_big, sizeof(pos_big));
        std::memcpy(edge.data() + 16, &nan, sizeof(nan));
        std::memcpy(edge.data() + 24, &neg_inf, sizeof(neg_inf));
        Tone edge_loaded;
        check(Tone::load_bytes(edge, edge_loaded) && edge_loaded.red() == -255.0 &&
                  edge_loaded.green() == 255.0 && edge_loaded.blue() == 0.0 &&
                  edge_loaded.gray() == 0.0,
              "Tone wire special values clamp", "Tone Marshal edge values");
        auto edge_hi = bytes;
        std::memcpy(edge_hi.data() + 24, &inf, sizeof(inf));
        Tone hi_loaded;
        check(Tone::load_bytes(edge_hi, hi_loaded) && hi_loaded.gray() == 255.0,
              "Tone wire +inf clamp", "Tone Marshal +inf");
    }
}

void test_rect() {
    using pocketxp::rgss::Rect;

    Rect def;
    check(def.x == 0 && def.y == 0 && def.width == 0 && def.height == 0 && def.is_empty(),
          "default Rect", "Rect default ctor");

    Rect r(-12, 34, 640, 480);
    check(!r.is_empty(), "non-empty Rect", "Rect::is_empty");
    const auto bytes = r.dump_bytes();
    check(bytes.size() == 16, "Rect dump size", "Rect wire size");
    check(read_i32_le(bytes.data() + 0) == -12, "x wire", "Rect wire x");
    check(read_i32_le(bytes.data() + 4) == 34, "y wire", "Rect wire y");
    check(read_i32_le(bytes.data() + 8) == 640, "width wire", "Rect wire width");
    check(read_i32_le(bytes.data() + 12) == 480, "height wire", "Rect wire height");

    Rect loaded;
    check(Rect::load_bytes(bytes, loaded) && loaded == r, "Rect round-trip", "Rect load_bytes");

    r.empty();
    check(r == Rect(0, 0, 0, 0) && r.is_empty(), "Rect::empty clears", "Rect::empty");

    Rect extremes(std::numeric_limits<std::int32_t>::min(),
                  std::numeric_limits<std::int32_t>::max(),
                  0,
                  -1);
    check(extremes.is_empty(), "negative height empty", "Rect negative is_empty");
    Rect extremes_loaded;
    check(Rect::load_bytes(extremes.dump_bytes(), extremes_loaded) && extremes_loaded == extremes,
          "Rect int32 extremes", "Rect extreme round-trip");

    Rect sentinel(1, 2, 3, 4);
    check(!Rect::load_bytes(nullptr, 16, sentinel), "null rejected", "Rect null");
    check(!Rect::load_bytes(bytes.data(), 15, sentinel), "short rejected", "Rect short");
    check(sentinel == Rect(1, 2, 3, 4), "sentinel untouched", "Rect load safety");

    // Marshal 4.8 edge cases: zero/negative dimensions are empty, negative coords round-trip.
    check(Rect(0, 0, 0, 0).is_empty(), "zero rect empty", "Rect zero size");
    check(Rect(5, 5, 0, 10).is_empty(), "zero width empty", "Rect zero width");
    check(Rect(5, 5, 10, 0).is_empty(), "zero height empty", "Rect zero height");
    check(Rect(5, 5, -3, 10).is_empty(), "negative width empty", "Rect negative width");
    check(!Rect(0, 0, 1, 1).is_empty(), "1x1 not empty", "Rect 1x1");
    Rect neg_coords(-100, -200, 50, 25);
    Rect neg_loaded;
    check(Rect::load_bytes(neg_coords.dump_bytes(), neg_loaded) && neg_loaded == neg_coords &&
              !neg_loaded.is_empty(),
          "negative coords round-trip", "Rect negative coords");
    Rect neg_size(10, 20, -5, -6);
    Rect neg_size_loaded;
    check(Rect::load_bytes(neg_size.dump_bytes(), neg_size_loaded) &&
              neg_size_loaded == neg_size && neg_size_loaded.is_empty(),
          "negative size round-trip", "Rect negative size wire");
}

void test_font() {
    using pocketxp::rgss::Color;
    using pocketxp::rgss::Font;

    Font::reset_defaults();
    Font f1;
    check(f1.names.size() == 1 && f1.names[0] == "Sans", "default name", "Font default_name");
    check(f1.size == 22, "default size", "Font default_size");
    check(!f1.bold && !f1.italic && !f1.shadow && !f1.outline, "default flags", "Font flags");
    check(f1.color == Color(255.0, 255.0, 255.0, 255.0), "default color", "Font color");
    check(f1.out_color == Color(0.0, 0.0, 0.0, 128.0), "default out_color", "Font out_color");

    Font::default_name = {"Mono", "Sans"};
    Font::default_size = 18;
    Font::default_bold = true;
    Font::default_italic = true;
    Font::default_shadow = true;
    Font::default_outline = true;
    Font::default_color = Color(200.0, 150.0, 100.0, 255.0);
    Font::default_out_color = Color(10.0, 20.0, 30.0, 200.0);

    Font f2;
    check(f2.names.size() == 2 && f2.names[0] == "Mono" && f2.size == 18 && f2.bold && f2.italic &&
              f2.shadow && f2.outline && f2.color == Font::default_color &&
              f2.out_color == Font::default_out_color,
          "updated defaults", "Font picks up static defaults");
    check(f1.size == 22 && !f1.bold, "existing Font unchanged", "Font instance independence");

    Font::reset_defaults();
    Font f3;
    check(f3 == f1, "reset_defaults", "Font reset_defaults");
    check(Font::default_name.size() == 1 && Font::default_name[0] == "Sans" &&
              Font::default_size == 22 && !Font::default_bold && !Font::default_italic &&
              !Font::default_shadow && !Font::default_outline,
          "defaults restored", "Font defaults after reset");

    // Copy construction/assignment deep-copies names and leaves original untouched.
    Font clone = f3;
    check(clone == f3 && !(clone != f3), "copy ctor equal", "Font copy ctor");
    clone.names.push_back("Mono");
    clone.size = 33;
    clone.bold = true;
    clone.italic = true;
    clone.shadow = true;
    clone.outline = true;
    clone.color = Color(1.0, 2.0, 3.0, 4.0);
    clone.out_color = Color(5.0, 6.0, 7.0, 8.0);
    check(clone != f3 && f3.names.size() == 1 && f3.names[0] == "Sans" && f3.size == 22 &&
              !f3.bold && !f3.italic && !f3.shadow && !f3.outline &&
              f3.color == Color(255.0, 255.0, 255.0, 255.0) &&
              f3.out_color == Color(0.0, 0.0, 0.0, 128.0),
          "clone mutation isolated", "Font copy isolation");
    check(Font::default_name.size() == 1 && Font::default_name[0] == "Sans",
          "static defaults untouched", "Font static default isolation");

    Font assigned;
    assigned = clone;
    check(assigned == clone, "copy assign equal", "Font copy assignment");
    assigned.names[0] = "Changed";
    check(assigned != clone && clone.names[0] == "Sans", "copy assign isolation",
          "Font assignment deep copy");

    // Two-argument constructor sets names/size and inherits current defaults.
    Font::reset_defaults();
    Font::default_bold = true;
    Font::default_shadow = true;
    Font::default_color = Color(9.0, 8.0, 7.0, 6.0);
    Font custom({"Serif", "Mono"}, 16);
    check(custom.names.size() == 2 && custom.names[0] == "Serif" && custom.names[1] == "Mono" &&
              custom.size == 16 && custom.bold && !custom.italic && custom.shadow &&
              !custom.outline && custom.color == Color(9.0, 8.0, 7.0, 6.0) &&
              custom.out_color == Color(0.0, 0.0, 0.0, 128.0),
          "two-arg ctor", "Font two-arg ctor");
    Font::reset_defaults();
}

}  // namespace

int main() {
    test_pal_contracts();
    test_table();
    test_color();
    test_tone();
    test_rect();
    test_font();

    if (g_failures > 0) {
        std::fprintf(stderr, "RGSS value tests failed with %d error(s).\n", g_failures);
        return 1;
    }

    std::printf("PASS: PAL contracts and RGSS1 value type tests\n");
    return 0;
}
