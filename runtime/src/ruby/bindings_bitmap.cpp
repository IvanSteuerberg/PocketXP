// SPDX-License-Identifier: MIT
#include "ruby_internal.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

namespace pocketxp::ruby::detail {
namespace {

// Tracks live Bitmap wrappers so EngineRuntime shutdown detaches GPU backend
// pointers before the backend is destroyed and before Ruby GC finalizes them.
std::vector<rgss::Bitmap*> g_live_bitmaps;

void track_bitmap(rgss::Bitmap* bmp) {
    if (bmp) g_live_bitmaps.push_back(bmp);
}

void untrack_bitmap(rgss::Bitmap* bmp) {
    if (!bmp) return;
    auto it = std::find(g_live_bitmaps.begin(), g_live_bitmaps.end(), bmp);
    if (it != g_live_bitmaps.end()) {
        g_live_bitmaps.erase(it);
    }
}

void bitmap_mark(void* ptr) {
    auto* w = static_cast<BitmapWrap*>(ptr);
    if (w && !NIL_P(w->font_proxy)) {
        rb_gc_mark(w->font_proxy);
    }
}

void bitmap_free(void* ptr) {
    auto* w = static_cast<BitmapWrap*>(ptr);
    if (w) {
        if (w->bmp) untrack_bitmap(w->bmp.get());
        delete w;
    }
}

std::size_t bitmap_memsize(const void* ptr) {
    const auto* w = static_cast<const BitmapWrap*>(ptr);
    if (!w || !w->bmp || w->bmp->disposed()) {
        return sizeof(BitmapWrap);
    }
    return sizeof(BitmapWrap) +
           static_cast<std::size_t>(w->bmp->width()) *
               static_cast<std::size_t>(w->bmp->height()) * 4U;
}

}  // namespace

const rb_data_type_t kBitmapDataType = {
    "PocketXP::Bitmap",
    {bitmap_mark, bitmap_free, bitmap_memsize, nullptr, {nullptr}},
    nullptr,
    nullptr,
    RUBY_TYPED_FREE_IMMEDIATELY,
};

VALUE wrap_bitmap(std::unique_ptr<rgss::Bitmap> bmp) {
    auto* w = new BitmapWrap();
    w->bmp = std::move(bmp);
    track_bitmap(w->bmp.get());
    return TypedData_Wrap_Struct(classes().cBitmap, &kBitmapDataType, w);
}

BitmapWrap* get_bitmap_wrap(VALUE obj) {
    BitmapWrap* w = nullptr;
    TypedData_Get_Struct(obj, BitmapWrap, &kBitmapDataType, w);
    return w;
}

rgss::Bitmap* check_bitmap_not_disposed(VALUE obj) {
    auto* w = get_bitmap_wrap(obj);
    if (!w || !w->bmp || w->bmp->disposed()) {
        raise_disposed("Bitmap");
    }
    return w->bmp.get();
}

namespace {

VALUE bitmap_alloc(VALUE klass) {
    auto* w = new BitmapWrap();
    return TypedData_Wrap_Struct(klass, &kBitmapDataType, w);
}

VALUE bitmap_initialize(int argc, VALUE* argv, VALUE self) {
    auto* w = get_bitmap_wrap(self);
    EngineRuntime* eng = require_engine();

    if (argc == 1) {
        const std::string path = rb_value_to_utf8_string(argv[0]);
        std::string err;
        auto bmp = eng->resolve_bitmap(path, &err);
        if (!bmp) {
            rb_syserr_fail(ENOENT, path.c_str());
        }
        if (w->bmp) untrack_bitmap(w->bmp.get());
        w->bmp = std::move(bmp);
        track_bitmap(w->bmp.get());
        w->font_proxy = Qnil;
        return self;
    }
    if (argc == 2) {
        const std::int32_t width = rb_to_i32(argv[0]);
        const std::int32_t height = rb_to_i32(argv[1]);
        if (width <= 0 || height <= 0) {
            rb_raise(classes().eRGSSError, "failed to create bitmap (%dx%d)",
                     static_cast<int>(width), static_cast<int>(height));
        }
        if (w->bmp) untrack_bitmap(w->bmp.get());
        w->bmp = std::make_unique<rgss::Bitmap>(width, height, &eng->graphics_backend());
        track_bitmap(w->bmp.get());
        w->font_proxy = Qnil;
        return self;
    }
    rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1 or 2)", argc);
}

VALUE bitmap_initialize_copy(VALUE self, VALUE orig) {
    auto* src = check_bitmap_not_disposed(orig);
    auto* dst_w = get_bitmap_wrap(self);
    EngineRuntime* eng = active_engine();
    const auto bytes = src->raw_data();
    if (dst_w->bmp) untrack_bitmap(dst_w->bmp.get());
    dst_w->bmp = rgss::Bitmap::from_rgba(
        bytes.data(),
        static_cast<std::uint32_t>(src->width()),
        static_cast<std::uint32_t>(src->height()),
        eng ? &eng->graphics_backend() : nullptr);
    if (!dst_w->bmp) {
        rb_raise(classes().eRGSSError, "failed to clone bitmap");
    }
    track_bitmap(dst_w->bmp.get());
    dst_w->bmp->set_font(src->font());
    dst_w->font_proxy = Qnil;
    return self;
}

VALUE bitmap_width(VALUE self) { return INT2NUM(check_bitmap_not_disposed(self)->width()); }
VALUE bitmap_height(VALUE self) { return INT2NUM(check_bitmap_not_disposed(self)->height()); }
VALUE bitmap_rect(VALUE self) { return wrap_rect(check_bitmap_not_disposed(self)->rect()); }

VALUE bitmap_dispose(VALUE self) {
    auto* w = get_bitmap_wrap(self);
    if (w && w->bmp) {
        untrack_bitmap(w->bmp.get());
        w->bmp->dispose();
    }
    return Qnil;
}

VALUE bitmap_disposed_p(VALUE self) {
    auto* w = get_bitmap_wrap(self);
    return (!w || !w->bmp || w->bmp->disposed()) ? Qtrue : Qfalse;
}

VALUE bitmap_blt(int argc, VALUE* argv, VALUE self) {
    auto* dst = check_bitmap_not_disposed(self);
    if (argc < 4 || argc > 5) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 4 or 5)", argc);
    }
    const std::int32_t x = rb_to_i32(argv[0]);
    const std::int32_t y = rb_to_i32(argv[1]);
    const auto* src = check_bitmap_not_disposed(argv[2]);
    const auto* src_rect = get_rect_wrap(argv[3])->get();
    const std::int32_t opacity = (argc >= 5) ? rb_to_i32(argv[4]) : 255;
    dst->blt(x, y, *src, *src_rect, opacity);
    return Qnil;
}

VALUE bitmap_stretch_blt(int argc, VALUE* argv, VALUE self) {
    auto* dst = check_bitmap_not_disposed(self);
    if (argc < 3 || argc > 4) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 3 or 4)", argc);
    }
    const auto* dest_rect = get_rect_wrap(argv[0])->get();
    const auto* src = check_bitmap_not_disposed(argv[1]);
    const auto* src_rect = get_rect_wrap(argv[2])->get();
    const std::int32_t opacity = (argc >= 4) ? rb_to_i32(argv[3]) : 255;
    dst->stretch_blt(*dest_rect, *src, *src_rect, opacity);
    return Qnil;
}

VALUE bitmap_fill_rect(int argc, VALUE* argv, VALUE self) {
    auto* bmp = check_bitmap_not_disposed(self);
    if (argc == 2) {
        const auto* r = get_rect_wrap(argv[0])->get();
        const auto* c = get_color_wrap(argv[1])->get();
        bmp->fill_rect(*r, *c);
        return Qnil;
    }
    if (argc == 5) {
        const auto* c = get_color_wrap(argv[4])->get();
        bmp->fill_rect(rb_to_i32(argv[0]), rb_to_i32(argv[1]),
                       rb_to_i32(argv[2]), rb_to_i32(argv[3]), *c);
        return Qnil;
    }
    rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 2 or 5)", argc);
}

VALUE bitmap_gradient_fill_rect(int argc, VALUE* argv, VALUE self) {
    auto* bmp = check_bitmap_not_disposed(self);
    if (argc == 3 || argc == 4) {
        const auto* r = get_rect_wrap(argv[0])->get();
        const auto* c1 = get_color_wrap(argv[1])->get();
        const auto* c2 = get_color_wrap(argv[2])->get();
        const bool vertical = (argc >= 4) ? rb_to_bool(argv[3]) : false;
        bmp->gradient_fill_rect(*r, *c1, *c2, vertical);
        return Qnil;
    }
    if (argc == 6 || argc == 7) {
        const auto* c1 = get_color_wrap(argv[4])->get();
        const auto* c2 = get_color_wrap(argv[5])->get();
        const bool vertical = (argc >= 7) ? rb_to_bool(argv[6]) : false;
        bmp->gradient_fill_rect(rb_to_i32(argv[0]), rb_to_i32(argv[1]),
                                rb_to_i32(argv[2]), rb_to_i32(argv[3]),
                                *c1, *c2, vertical);
        return Qnil;
    }
    rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 3, 4, 6, or 7)", argc);
}

VALUE bitmap_clear(VALUE self) {
    check_bitmap_not_disposed(self)->clear();
    return Qnil;
}

VALUE bitmap_clear_rect(int argc, VALUE* argv, VALUE self) {
    auto* bmp = check_bitmap_not_disposed(self);
    if (argc == 1) {
        bmp->clear_rect(*get_rect_wrap(argv[0])->get());
        return Qnil;
    }
    if (argc == 4) {
        bmp->clear_rect(rb_to_i32(argv[0]), rb_to_i32(argv[1]),
                        rb_to_i32(argv[2]), rb_to_i32(argv[3]));
        return Qnil;
    }
    rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1 or 4)", argc);
}

VALUE bitmap_get_pixel(VALUE self, VALUE x, VALUE y) {
    return wrap_color(check_bitmap_not_disposed(self)->get_pixel(rb_to_i32(x), rb_to_i32(y)));
}

VALUE bitmap_set_pixel(VALUE self, VALUE x, VALUE y, VALUE color) {
    check_bitmap_not_disposed(self)->set_pixel(
        rb_to_i32(x), rb_to_i32(y), *get_color_wrap(color)->get());
    return color;
}

VALUE bitmap_hue_change(VALUE self, VALUE hue) {
    check_bitmap_not_disposed(self)->hue_change(rb_to_double(hue));
    return Qnil;
}

VALUE bitmap_blur(VALUE self) {
    check_bitmap_not_disposed(self)->blur();
    return Qnil;
}

VALUE bitmap_radial_blur(VALUE self, VALUE angle, VALUE division) {
    check_bitmap_not_disposed(self)->radial_blur(rb_to_double(angle), rb_to_i32(division));
    return Qnil;
}

VALUE bitmap_draw_text(int argc, VALUE* argv, VALUE self) {
    auto* bmp = check_bitmap_not_disposed(self);
    EngineRuntime* eng = active_engine();
    rgss::FontManager* fm = eng ? &eng->font_manager() : nullptr;

    if (argc == 2 || argc == 3) {
        const auto* r = get_rect_wrap(argv[0])->get();
        const std::string text = rb_value_to_utf8_string(argv[1]);
        const std::int32_t align = (argc >= 3) ? rb_to_i32(argv[2]) : 0;
        bmp->draw_text(*r, text, align, fm);
        return Qnil;
    }
    if (argc == 5 || argc == 6) {
        const std::string text = rb_value_to_utf8_string(argv[4]);
        const std::int32_t align = (argc >= 6) ? rb_to_i32(argv[5]) : 0;
        bmp->draw_text(rb_to_i32(argv[0]), rb_to_i32(argv[1]),
                       rb_to_i32(argv[2]), rb_to_i32(argv[3]),
                       text, align, fm);
        return Qnil;
    }
    rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 2, 3, 5, or 6)", argc);
}

VALUE bitmap_text_size(VALUE self, VALUE text) {
    auto* bmp = check_bitmap_not_disposed(self);
    EngineRuntime* eng = active_engine();
    rgss::FontManager* fm = eng ? &eng->font_manager() : nullptr;
    return wrap_rect(bmp->text_size(rb_value_to_utf8_string(text), fm));
}

VALUE bitmap_font(VALUE self) {
    auto* w = get_bitmap_wrap(self);
    if (!w || !w->bmp || w->bmp->disposed()) {
        raise_disposed("Bitmap");
    }
    if (NIL_P(w->font_proxy)) {
        w->font_proxy = wrap_font_proxy(&w->bmp->font(), self);
    }
    return w->font_proxy;
}

VALUE bitmap_set_font(VALUE self, VALUE font) {
    auto* bmp = check_bitmap_not_disposed(self);
    bmp->set_font(*get_font_wrap(font)->get());
    return font;
}

VALUE bitmap_raw_data(VALUE self) {
    const auto bytes = check_bitmap_not_disposed(self)->raw_data();
    return rb_str_new(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<long>(bytes.size()));
}

VALUE bitmap_set_raw_data(VALUE self, VALUE data) {
    auto* bmp = check_bitmap_not_disposed(self);
    StringValue(data);
    if (!bmp->set_raw_data(reinterpret_cast<const std::uint8_t*>(RSTRING_PTR(data)),
                           static_cast<std::size_t>(RSTRING_LEN(data)))) {
        rb_raise(rb_eArgError, "raw_data size does not match bitmap dimensions");
    }
    return data;
}

VALUE bitmap_mega_p(VALUE self) {
    return check_bitmap_not_disposed(self)->mega() ? Qtrue : Qfalse;
}

VALUE bitmap_max_size(VALUE) {
    // Internal 2D page table supports arbitrary dimensions, but we report the
    // conventional 4096 limit expected by modern tileset/bitmap wrappers.
    return INT2NUM(4096);
}

// Extended RGSS1 runtime API animated-bitmap interface (static bitmaps report a single frame).
VALUE bitmap_false(VALUE self) {
    (void)check_bitmap_not_disposed(self);
    return Qfalse;
}
VALUE bitmap_noop(int argc, VALUE* argv, VALUE self) {
    (void)argc;
    (void)argv;
    (void)check_bitmap_not_disposed(self);
    return Qnil;
}
VALUE bitmap_frame_count(VALUE self) {
    (void)check_bitmap_not_disposed(self);
    return INT2NUM(1);
}
VALUE bitmap_current_frame(VALUE self) {
    (void)check_bitmap_not_disposed(self);
    return INT2NUM(0);
}
VALUE bitmap_frame_rate(VALUE self) {
    (void)check_bitmap_not_disposed(self);
    return DBL2NUM(0.0);
}
VALUE bitmap_set_prop(VALUE self, VALUE v) {
    (void)check_bitmap_not_disposed(self);
    return v;
}

}  // namespace

void detach_all_live_bitmaps() {
    for (auto* bmp : g_live_bitmaps) {
        if (bmp) {
            bmp->detach_backend();
        }
    }
    g_live_bitmaps.clear();
}

void init_bitmap_bindings() {
    auto& cls = classes();
    cls.cBitmap = rb_define_class("Bitmap", rb_cObject);
    pxp_define_alloc_func(cls.cBitmap, bitmap_alloc);
    rb_define_singleton_method(cls.cBitmap, "max_size", bitmap_max_size, 0);
    pxp_define_method(cls.cBitmap, "initialize", bitmap_initialize, -1);
    pxp_define_method(cls.cBitmap, "initialize_copy", bitmap_initialize_copy, 1);
    pxp_define_method(cls.cBitmap, "width", bitmap_width, 0);
    pxp_define_method(cls.cBitmap, "height", bitmap_height, 0);
    pxp_define_method(cls.cBitmap, "rect", bitmap_rect, 0);
    pxp_define_method(cls.cBitmap, "dispose", bitmap_dispose, 0);
    pxp_define_method(cls.cBitmap, "disposed?", bitmap_disposed_p, 0);
    pxp_define_method(cls.cBitmap, "blt", bitmap_blt, -1);
    pxp_define_method(cls.cBitmap, "stretch_blt", bitmap_stretch_blt, -1);
    pxp_define_method(cls.cBitmap, "fill_rect", bitmap_fill_rect, -1);
    pxp_define_method(cls.cBitmap, "gradient_fill_rect", bitmap_gradient_fill_rect, -1);
    pxp_define_method(cls.cBitmap, "clear", bitmap_clear, 0);
    pxp_define_method(cls.cBitmap, "clear_rect", bitmap_clear_rect, -1);
    pxp_define_method(cls.cBitmap, "get_pixel", bitmap_get_pixel, 2);
    pxp_define_method(cls.cBitmap, "set_pixel", bitmap_set_pixel, 3);
    pxp_define_method(cls.cBitmap, "hue_change", bitmap_hue_change, 1);
    pxp_define_method(cls.cBitmap, "blur", bitmap_blur, 0);
    pxp_define_method(cls.cBitmap, "radial_blur", bitmap_radial_blur, 2);
    pxp_define_method(cls.cBitmap, "draw_text", bitmap_draw_text, -1);
    pxp_define_method(cls.cBitmap, "text_size", bitmap_text_size, 1);
    pxp_define_method(cls.cBitmap, "font", bitmap_font, 0);
    pxp_define_method(cls.cBitmap, "font=", bitmap_set_font, 1);
    pxp_define_method(cls.cBitmap, "raw_data", bitmap_raw_data, 0);
    pxp_define_method(cls.cBitmap, "raw_data=", bitmap_set_raw_data, 1);
    pxp_define_method(cls.cBitmap, "mega?", bitmap_mega_p, 0);
    pxp_define_method(cls.cBitmap, "animated?", bitmap_false, 0);
    pxp_define_method(cls.cBitmap, "playing?", bitmap_false, 0);
    pxp_define_method(cls.cBitmap, "playing", bitmap_false, 0);
    pxp_define_method(cls.cBitmap, "play", bitmap_noop, -1);
    pxp_define_method(cls.cBitmap, "stop", bitmap_noop, -1);
    pxp_define_method(cls.cBitmap, "goto_and_stop", bitmap_noop, -1);
    pxp_define_method(cls.cBitmap, "goto_and_play", bitmap_noop, -1);
    pxp_define_method(cls.cBitmap, "frame_count", bitmap_frame_count, 0);
    pxp_define_method(cls.cBitmap, "current_frame", bitmap_current_frame, 0);
    pxp_define_method(cls.cBitmap, "frame_rate", bitmap_frame_rate, 0);
    pxp_define_method(cls.cBitmap, "frame_rate=", bitmap_set_prop, 1);
    pxp_define_method(cls.cBitmap, "looping", bitmap_false, 0);
    pxp_define_method(cls.cBitmap, "looping=", bitmap_set_prop, 1);
    pxp_define_method(cls.cBitmap, "next_frame", bitmap_noop, -1);
    pxp_define_method(cls.cBitmap, "previous_frame", bitmap_noop, -1);
}

}  // namespace pocketxp::ruby::detail
