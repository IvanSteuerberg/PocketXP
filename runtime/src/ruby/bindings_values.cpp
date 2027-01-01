// SPDX-License-Identifier: MIT
#include "ruby_internal.hpp"

#include <cstdio>
#include <cstring>

namespace pocketxp::ruby::detail {
namespace {

// --- GC mark/free/size callbacks --------------------------------------------

void table_mark(void* ptr) {
    auto* w = static_cast<TableWrap*>(ptr);
    if (w && !NIL_P(w->owner)) {
        rb_gc_mark(w->owner);
    }
}
void table_free(void* ptr) { delete static_cast<TableWrap*>(ptr); }
std::size_t table_memsize(const void* ptr) {
    const auto* w = static_cast<const TableWrap*>(ptr);
    return sizeof(TableWrap) + (w ? w->owned.total_elements() * sizeof(std::int16_t) : 0);
}

void color_mark(void* ptr) {
    auto* w = static_cast<ColorWrap*>(ptr);
    if (w && !NIL_P(w->owner)) {
        rb_gc_mark(w->owner);
    }
}
void color_free(void* ptr) { delete static_cast<ColorWrap*>(ptr); }
std::size_t color_memsize(const void*) { return sizeof(ColorWrap); }

void tone_mark(void* ptr) {
    auto* w = static_cast<ToneWrap*>(ptr);
    if (w && !NIL_P(w->owner)) {
        rb_gc_mark(w->owner);
    }
}
void tone_free(void* ptr) { delete static_cast<ToneWrap*>(ptr); }
std::size_t tone_memsize(const void*) { return sizeof(ToneWrap); }

void rect_mark(void* ptr) {
    auto* w = static_cast<RectWrap*>(ptr);
    if (w && !NIL_P(w->owner)) {
        rb_gc_mark(w->owner);
    }
}
void rect_free(void* ptr) { delete static_cast<RectWrap*>(ptr); }
std::size_t rect_memsize(const void*) { return sizeof(RectWrap); }

void font_mark(void* ptr) {
    auto* w = static_cast<FontWrap*>(ptr);
    if (!w) return;
    if (!NIL_P(w->owner)) rb_gc_mark(w->owner);
    if (!NIL_P(w->color_proxy)) rb_gc_mark(w->color_proxy);
    if (!NIL_P(w->out_color_proxy)) rb_gc_mark(w->out_color_proxy);
}
void font_free(void* ptr) { delete static_cast<FontWrap*>(ptr); }
std::size_t font_memsize(const void*) { return sizeof(FontWrap); }

}  // namespace

const rb_data_type_t kTableDataType = {
    "PocketXP::Table",
    {table_mark, table_free, table_memsize, nullptr, {nullptr}},
    nullptr,
    nullptr,
    RUBY_TYPED_FREE_IMMEDIATELY,
};

const rb_data_type_t kColorDataType = {
    "PocketXP::Color",
    {color_mark, color_free, color_memsize, nullptr, {nullptr}},
    nullptr,
    nullptr,
    RUBY_TYPED_FREE_IMMEDIATELY,
};

const rb_data_type_t kToneDataType = {
    "PocketXP::Tone",
    {tone_mark, tone_free, tone_memsize, nullptr, {nullptr}},
    nullptr,
    nullptr,
    RUBY_TYPED_FREE_IMMEDIATELY,
};

const rb_data_type_t kRectDataType = {
    "PocketXP::Rect",
    {rect_mark, rect_free, rect_memsize, nullptr, {nullptr}},
    nullptr,
    nullptr,
    RUBY_TYPED_FREE_IMMEDIATELY,
};

const rb_data_type_t kFontDataType = {
    "PocketXP::Font",
    {font_mark, font_free, font_memsize, nullptr, {nullptr}},
    nullptr,
    nullptr,
    RUBY_TYPED_FREE_IMMEDIATELY,
};

// --- Wrappers & extractors --------------------------------------------------

VALUE wrap_table(const rgss::Table& t) {
    auto* w = new TableWrap();
    w->owned = t;
    w->ptr = &w->owned;
    return TypedData_Wrap_Struct(classes().cTable, &kTableDataType, w);
}

VALUE wrap_color(const rgss::Color& c) {
    auto* w = new ColorWrap();
    w->owned = c;
    w->ptr = &w->owned;
    return TypedData_Wrap_Struct(classes().cColor, &kColorDataType, w);
}

VALUE wrap_color_proxy(rgss::Color* ptr, VALUE owner) {
    auto* w = new ColorWrap();
    w->ptr = ptr;
    w->owner = owner;
    return TypedData_Wrap_Struct(classes().cColor, &kColorDataType, w);
}

VALUE wrap_tone(const rgss::Tone& t) {
    auto* w = new ToneWrap();
    w->owned = t;
    w->ptr = &w->owned;
    return TypedData_Wrap_Struct(classes().cTone, &kToneDataType, w);
}

VALUE wrap_tone_proxy(rgss::Tone* ptr, VALUE owner) {
    auto* w = new ToneWrap();
    w->ptr = ptr;
    w->owner = owner;
    return TypedData_Wrap_Struct(classes().cTone, &kToneDataType, w);
}

VALUE wrap_rect(const rgss::Rect& r) {
    auto* w = new RectWrap();
    w->owned = r;
    w->ptr = &w->owned;
    return TypedData_Wrap_Struct(classes().cRect, &kRectDataType, w);
}

VALUE wrap_rect_proxy(rgss::Rect* ptr, VALUE owner) {
    auto* w = new RectWrap();
    w->ptr = ptr;
    w->owner = owner;
    return TypedData_Wrap_Struct(classes().cRect, &kRectDataType, w);
}

VALUE wrap_font(const rgss::Font& f) {
    auto* w = new FontWrap();
    w->owned = f;
    w->ptr = &w->owned;
    return TypedData_Wrap_Struct(classes().cFont, &kFontDataType, w);
}

VALUE wrap_font_proxy(rgss::Font* ptr, VALUE owner) {
    auto* w = new FontWrap();
    w->ptr = ptr;
    w->owner = owner;
    return TypedData_Wrap_Struct(classes().cFont, &kFontDataType, w);
}

TableWrap* get_table_wrap(VALUE obj) {
    TableWrap* w = nullptr;
    TypedData_Get_Struct(obj, TableWrap, &kTableDataType, w);
    return w;
}

ColorWrap* get_color_wrap(VALUE obj) {
    ColorWrap* w = nullptr;
    TypedData_Get_Struct(obj, ColorWrap, &kColorDataType, w);
    return w;
}

ToneWrap* get_tone_wrap(VALUE obj) {
    ToneWrap* w = nullptr;
    TypedData_Get_Struct(obj, ToneWrap, &kToneDataType, w);
    return w;
}

RectWrap* get_rect_wrap(VALUE obj) {
    RectWrap* w = nullptr;
    TypedData_Get_Struct(obj, RectWrap, &kRectDataType, w);
    return w;
}

FontWrap* get_font_wrap(VALUE obj) {
    FontWrap* w = nullptr;
    TypedData_Get_Struct(obj, FontWrap, &kFontDataType, w);
    return w;
}

namespace {

// --- Helper for font names <-> Ruby String or Array<String> -----------------

std::vector<std::string> parse_font_names(VALUE v) {
    std::vector<std::string> out;
    if (TYPE(v) == T_ARRAY) {
        const long n = RARRAY_LEN(v);
        out.reserve(static_cast<std::size_t>(n));
        for (long i = 0; i < n; ++i) {
            out.push_back(rb_value_to_utf8_string(rb_ary_entry(v, i)));
        }
        if (out.empty()) {
            out.push_back("Sans");
        }
    } else {
        out.push_back(rb_value_to_utf8_string(v));
    }
    return out;
}

VALUE font_names_to_rb(const std::vector<std::string>& names) {
    if (names.size() == 1) {
        VALUE s = rb_str_new(names[0].data(), static_cast<long>(names[0].size()));
        rb_enc_associate(s, rb_utf8_encoding());
        return s;
    }
    VALUE arr = rb_ary_new_capa(static_cast<long>(names.size()));
    for (const auto& n : names) {
        VALUE s = rb_str_new(n.data(), static_cast<long>(n.size()));
        rb_enc_associate(s, rb_utf8_encoding());
        rb_ary_push(arr, s);
    }
    return arr;
}

// ============================================================================
// Table
// ============================================================================

VALUE table_alloc(VALUE klass) {
    auto* w = new TableWrap();
    w->ptr = &w->owned;
    return TypedData_Wrap_Struct(klass, &kTableDataType, w);
}

VALUE table_initialize(int argc, VALUE* argv, VALUE self) {
    auto* w = get_table_wrap(self);
    if (argc < 1 || argc > 3) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1..3)", argc);
    }
    const std::int32_t x = rb_to_i32(argv[0]);
    if (argc == 1) {
        *w->get() = rgss::Table(x);
    } else if (argc == 2) {
        *w->get() = rgss::Table(x, rb_to_i32(argv[1]));
    } else {
        *w->get() = rgss::Table(x, rb_to_i32(argv[1]), rb_to_i32(argv[2]));
    }
    return self;
}

VALUE table_initialize_copy(VALUE self, VALUE orig) {
    auto* dst = get_table_wrap(self);
    auto* src = get_table_wrap(orig);
    dst->owner = Qnil;
    dst->owned = *src->get();
    dst->ptr = &dst->owned;
    return self;
}

VALUE table_xsize(VALUE self) { return INT2NUM(get_table_wrap(self)->get()->xsize()); }
VALUE table_ysize(VALUE self) { return INT2NUM(get_table_wrap(self)->get()->ysize()); }
VALUE table_zsize(VALUE self) { return INT2NUM(get_table_wrap(self)->get()->zsize()); }

VALUE table_resize(int argc, VALUE* argv, VALUE self) {
    auto* t = get_table_wrap(self)->get();
    if (argc < 1 || argc > 3) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1..3)", argc);
    }
    if (argc == 1) {
        t->resize(rb_to_i32(argv[0]));
    } else if (argc == 2) {
        t->resize(rb_to_i32(argv[0]), rb_to_i32(argv[1]));
    } else {
        t->resize(rb_to_i32(argv[0]), rb_to_i32(argv[1]), rb_to_i32(argv[2]));
    }
    return self;
}

VALUE table_aref(int argc, VALUE* argv, VALUE self) {
    auto* t = get_table_wrap(self)->get();
    if (argc < 1 || argc > 3) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1..3)", argc);
    }
    const std::int32_t x = rb_to_i32(argv[0]);
    const std::int32_t y = (argc >= 2) ? rb_to_i32(argv[1]) : 0;
    const std::int32_t z = (argc >= 3) ? rb_to_i32(argv[2]) : 0;
    if (!t->in_bounds(x, y, z)) {
        return Qnil;
    }
    return INT2NUM(t->get(x, y, z));
}

VALUE table_aset(int argc, VALUE* argv, VALUE self) {
    auto* t = get_table_wrap(self)->get();
    if (argc < 2 || argc > 4) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 2..4)", argc);
    }
    const std::int32_t x = rb_to_i32(argv[0]);
    const std::int32_t y = (argc >= 3) ? rb_to_i32(argv[1]) : 0;
    const std::int32_t z = (argc >= 4) ? rb_to_i32(argv[2]) : 0;
    const VALUE val = argv[argc - 1];
    const auto v = static_cast<std::int16_t>(NUM2INT(val));
    t->set(x, y, z, v);
    return val;
}

VALUE table_dump(int argc, VALUE* argv, VALUE self) {
    (void)argc;
    (void)argv;
    const auto bytes = get_table_wrap(self)->get()->dump_bytes();
    return rb_str_new(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<long>(bytes.size()));
}

VALUE table_load(VALUE klass, VALUE str) {
    (void)klass;
    StringValue(str);
    rgss::Table t;
    if (!rgss::Table::load_bytes(reinterpret_cast<const std::uint8_t*>(RSTRING_PTR(str)),
                                 static_cast<std::size_t>(RSTRING_LEN(str)), t)) {
        rb_raise(rb_eArgError, "invalid Table marshal data");
    }
    return wrap_table(t);
}

VALUE table_eq(VALUE self, VALUE other) {
    if (!rb_obj_is_kind_of(other, classes().cTable)) {
        return Qfalse;
    }
    return (*get_table_wrap(self)->get() == *get_table_wrap(other)->get()) ? Qtrue : Qfalse;
}

// ============================================================================
// Color
// ============================================================================

VALUE color_alloc(VALUE klass) {
    auto* w = new ColorWrap();
    w->ptr = &w->owned;
    return TypedData_Wrap_Struct(klass, &kColorDataType, w);
}

VALUE color_initialize(int argc, VALUE* argv, VALUE self) {
    auto* c = get_color_wrap(self)->get();
    if (argc == 0) {
        *c = rgss::Color();
    } else if (argc == 3 || argc == 4) {
        c->set(rb_to_double(argv[0]), rb_to_double(argv[1]), rb_to_double(argv[2]),
               argc == 4 ? rb_to_double(argv[3]) : 255.0);
    } else {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 0, 3, or 4)", argc);
    }
    return self;
}

VALUE color_initialize_copy(VALUE self, VALUE orig) {
    auto* dst = get_color_wrap(self);
    auto* src = get_color_wrap(orig);
    dst->owner = Qnil;
    dst->owned = *src->get();
    dst->ptr = &dst->owned;
    return self;
}

VALUE color_set(int argc, VALUE* argv, VALUE self) {
    auto* c = get_color_wrap(self)->get();
    if (argc == 1 && rb_obj_is_kind_of(argv[0], classes().cColor)) {
        *c = *get_color_wrap(argv[0])->get();
    } else if (argc == 3 || argc == 4) {
        c->set(rb_to_double(argv[0]), rb_to_double(argv[1]), rb_to_double(argv[2]),
               argc == 4 ? rb_to_double(argv[3]) : 255.0);
    } else {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1, 3, or 4)", argc);
    }
    return self;
}

VALUE color_red(VALUE self) { return DBL2NUM(get_color_wrap(self)->get()->red()); }
VALUE color_green(VALUE self) { return DBL2NUM(get_color_wrap(self)->get()->green()); }
VALUE color_blue(VALUE self) { return DBL2NUM(get_color_wrap(self)->get()->blue()); }
VALUE color_alpha(VALUE self) { return DBL2NUM(get_color_wrap(self)->get()->alpha()); }
VALUE color_set_red(VALUE self, VALUE v) { get_color_wrap(self)->get()->set_red(rb_to_double(v)); return v; }
VALUE color_set_green(VALUE self, VALUE v) { get_color_wrap(self)->get()->set_green(rb_to_double(v)); return v; }
VALUE color_set_blue(VALUE self, VALUE v) { get_color_wrap(self)->get()->set_blue(rb_to_double(v)); return v; }
VALUE color_set_alpha(VALUE self, VALUE v) { get_color_wrap(self)->get()->set_alpha(rb_to_double(v)); return v; }

VALUE color_eq(VALUE self, VALUE other) {
    if (!rb_obj_is_kind_of(other, classes().cColor)) {
        return Qfalse;
    }
    return (*get_color_wrap(self)->get() == *get_color_wrap(other)->get()) ? Qtrue : Qfalse;
}

VALUE color_to_s(VALUE self) {
    const auto* c = get_color_wrap(self)->get();
    char buf[128];
    std::snprintf(buf, sizeof(buf), "(%.6f, %.6f, %.6f, %.6f)",
                  c->red(), c->green(), c->blue(), c->alpha());
    return rb_str_new_cstr(buf);
}

VALUE color_dump(int argc, VALUE* argv, VALUE self) {
    (void)argc;
    (void)argv;
    const auto bytes = get_color_wrap(self)->get()->dump_bytes();
    return rb_str_new(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<long>(bytes.size()));
}

VALUE color_load(VALUE klass, VALUE str) {
    (void)klass;
    StringValue(str);
    rgss::Color c;
    if (!rgss::Color::load_bytes(reinterpret_cast<const std::uint8_t*>(RSTRING_PTR(str)),
                                 static_cast<std::size_t>(RSTRING_LEN(str)), c)) {
        rb_raise(rb_eArgError, "invalid Color marshal data");
    }
    return wrap_color(c);
}

// ============================================================================
// Tone
// ============================================================================

VALUE tone_alloc(VALUE klass) {
    auto* w = new ToneWrap();
    w->ptr = &w->owned;
    return TypedData_Wrap_Struct(klass, &kToneDataType, w);
}

VALUE tone_initialize(int argc, VALUE* argv, VALUE self) {
    auto* t = get_tone_wrap(self)->get();
    if (argc == 0) {
        *t = rgss::Tone();
    } else if (argc == 3 || argc == 4) {
        t->set(rb_to_double(argv[0]), rb_to_double(argv[1]), rb_to_double(argv[2]),
               argc == 4 ? rb_to_double(argv[3]) : 0.0);
    } else {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 0, 3, or 4)", argc);
    }
    return self;
}

VALUE tone_initialize_copy(VALUE self, VALUE orig) {
    auto* dst = get_tone_wrap(self);
    auto* src = get_tone_wrap(orig);
    dst->owner = Qnil;
    dst->owned = *src->get();
    dst->ptr = &dst->owned;
    return self;
}

VALUE tone_set(int argc, VALUE* argv, VALUE self) {
    auto* t = get_tone_wrap(self)->get();
    if (argc == 1 && rb_obj_is_kind_of(argv[0], classes().cTone)) {
        *t = *get_tone_wrap(argv[0])->get();
    } else if (argc == 3 || argc == 4) {
        t->set(rb_to_double(argv[0]), rb_to_double(argv[1]), rb_to_double(argv[2]),
               argc == 4 ? rb_to_double(argv[3]) : 0.0);
    } else {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1, 3, or 4)", argc);
    }
    return self;
}

VALUE tone_red(VALUE self) { return DBL2NUM(get_tone_wrap(self)->get()->red()); }
VALUE tone_green(VALUE self) { return DBL2NUM(get_tone_wrap(self)->get()->green()); }
VALUE tone_blue(VALUE self) { return DBL2NUM(get_tone_wrap(self)->get()->blue()); }
VALUE tone_gray(VALUE self) { return DBL2NUM(get_tone_wrap(self)->get()->gray()); }
VALUE tone_set_red(VALUE self, VALUE v) { get_tone_wrap(self)->get()->set_red(rb_to_double(v)); return v; }
VALUE tone_set_green(VALUE self, VALUE v) { get_tone_wrap(self)->get()->set_green(rb_to_double(v)); return v; }
VALUE tone_set_blue(VALUE self, VALUE v) { get_tone_wrap(self)->get()->set_blue(rb_to_double(v)); return v; }
VALUE tone_set_gray(VALUE self, VALUE v) { get_tone_wrap(self)->get()->set_gray(rb_to_double(v)); return v; }

VALUE tone_eq(VALUE self, VALUE other) {
    if (!rb_obj_is_kind_of(other, classes().cTone)) {
        return Qfalse;
    }
    return (*get_tone_wrap(self)->get() == *get_tone_wrap(other)->get()) ? Qtrue : Qfalse;
}

VALUE tone_to_s(VALUE self) {
    const auto* t = get_tone_wrap(self)->get();
    char buf[128];
    std::snprintf(buf, sizeof(buf), "(%.6f, %.6f, %.6f, %.6f)",
                  t->red(), t->green(), t->blue(), t->gray());
    return rb_str_new_cstr(buf);
}

VALUE tone_dump(int argc, VALUE* argv, VALUE self) {
    (void)argc;
    (void)argv;
    const auto bytes = get_tone_wrap(self)->get()->dump_bytes();
    return rb_str_new(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<long>(bytes.size()));
}

VALUE tone_load(VALUE klass, VALUE str) {
    (void)klass;
    StringValue(str);
    rgss::Tone t;
    if (!rgss::Tone::load_bytes(reinterpret_cast<const std::uint8_t*>(RSTRING_PTR(str)),
                                static_cast<std::size_t>(RSTRING_LEN(str)), t)) {
        rb_raise(rb_eArgError, "invalid Tone marshal data");
    }
    return wrap_tone(t);
}

// ============================================================================
// Rect
// ============================================================================

VALUE rect_alloc(VALUE klass) {
    auto* w = new RectWrap();
    w->ptr = &w->owned;
    return TypedData_Wrap_Struct(klass, &kRectDataType, w);
}

VALUE rect_initialize(int argc, VALUE* argv, VALUE self) {
    auto* r = get_rect_wrap(self)->get();
    if (argc == 0) {
        *r = rgss::Rect();
    } else if (argc == 4) {
        r->set(rb_to_i32(argv[0]), rb_to_i32(argv[1]), rb_to_i32(argv[2]), rb_to_i32(argv[3]));
    } else {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 0 or 4)", argc);
    }
    return self;
}

VALUE rect_initialize_copy(VALUE self, VALUE orig) {
    auto* dst = get_rect_wrap(self);
    auto* src = get_rect_wrap(orig);
    dst->owner = Qnil;
    dst->owned = *src->get();
    dst->ptr = &dst->owned;
    return self;
}

VALUE rect_set(int argc, VALUE* argv, VALUE self) {
    auto* r = get_rect_wrap(self)->get();
    if (argc == 1 && rb_obj_is_kind_of(argv[0], classes().cRect)) {
        *r = *get_rect_wrap(argv[0])->get();
    } else if (argc == 4) {
        r->set(rb_to_i32(argv[0]), rb_to_i32(argv[1]), rb_to_i32(argv[2]), rb_to_i32(argv[3]));
    } else {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1 or 4)", argc);
    }
    return self;
}

VALUE rect_empty(VALUE self) {
    get_rect_wrap(self)->get()->empty();
    return self;
}

VALUE rect_x(VALUE self) { return INT2NUM(get_rect_wrap(self)->get()->x); }
VALUE rect_y(VALUE self) { return INT2NUM(get_rect_wrap(self)->get()->y); }
VALUE rect_width(VALUE self) { return INT2NUM(get_rect_wrap(self)->get()->width); }
VALUE rect_height(VALUE self) { return INT2NUM(get_rect_wrap(self)->get()->height); }
VALUE rect_set_x(VALUE self, VALUE v) { get_rect_wrap(self)->get()->x = rb_to_i32(v); return v; }
VALUE rect_set_y(VALUE self, VALUE v) { get_rect_wrap(self)->get()->y = rb_to_i32(v); return v; }
VALUE rect_set_width(VALUE self, VALUE v) { get_rect_wrap(self)->get()->width = rb_to_i32(v); return v; }
VALUE rect_set_height(VALUE self, VALUE v) { get_rect_wrap(self)->get()->height = rb_to_i32(v); return v; }

VALUE rect_eq(VALUE self, VALUE other) {
    if (!rb_obj_is_kind_of(other, classes().cRect)) {
        return Qfalse;
    }
    return (*get_rect_wrap(self)->get() == *get_rect_wrap(other)->get()) ? Qtrue : Qfalse;
}

VALUE rect_to_s(VALUE self) {
    const auto* r = get_rect_wrap(self)->get();
    char buf[128];
    std::snprintf(buf, sizeof(buf), "(%d, %d, %d, %d)",
                  static_cast<int>(r->x), static_cast<int>(r->y),
                  static_cast<int>(r->width), static_cast<int>(r->height));
    return rb_str_new_cstr(buf);
}

VALUE rect_dump(int argc, VALUE* argv, VALUE self) {
    (void)argc;
    (void)argv;
    const auto bytes = get_rect_wrap(self)->get()->dump_bytes();
    return rb_str_new(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<long>(bytes.size()));
}

VALUE rect_load(VALUE klass, VALUE str) {
    (void)klass;
    StringValue(str);
    rgss::Rect r;
    if (!rgss::Rect::load_bytes(reinterpret_cast<const std::uint8_t*>(RSTRING_PTR(str)),
                                static_cast<std::size_t>(RSTRING_LEN(str)), r)) {
        rb_raise(rb_eArgError, "invalid Rect marshal data");
    }
    return wrap_rect(r);
}

// ============================================================================
// Font
// ============================================================================

VALUE font_alloc(VALUE klass) {
    auto* w = new FontWrap();
    w->ptr = &w->owned;
    return TypedData_Wrap_Struct(klass, &kFontDataType, w);
}

VALUE font_initialize(int argc, VALUE* argv, VALUE self) {
    auto* f = get_font_wrap(self)->get();
    if (argc > 2) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 0..2)", argc);
    }
    *f = rgss::Font();
    if (argc >= 1) {
        f->names = parse_font_names(argv[0]);
    }
    if (argc >= 2) {
        f->size = rb_to_i32(argv[1]);
    }
    return self;
}

VALUE font_initialize_copy(VALUE self, VALUE orig) {
    auto* dst = get_font_wrap(self);
    auto* src = get_font_wrap(orig);
    dst->owner = Qnil;
    dst->owned = *src->get();
    dst->ptr = &dst->owned;
    dst->color_proxy = Qnil;
    dst->out_color_proxy = Qnil;
    return self;
}

VALUE font_name(VALUE self) { return font_names_to_rb(get_font_wrap(self)->get()->names); }
VALUE font_set_name(VALUE self, VALUE v) {
    get_font_wrap(self)->get()->names = parse_font_names(v);
    return v;
}
VALUE font_size(VALUE self) { return INT2NUM(get_font_wrap(self)->get()->size); }
VALUE font_set_size(VALUE self, VALUE v) { get_font_wrap(self)->get()->size = rb_to_i32(v); return v; }
VALUE font_bold(VALUE self) { return get_font_wrap(self)->get()->bold ? Qtrue : Qfalse; }
VALUE font_set_bold(VALUE self, VALUE v) { get_font_wrap(self)->get()->bold = rb_to_bool(v); return v; }
VALUE font_italic(VALUE self) { return get_font_wrap(self)->get()->italic ? Qtrue : Qfalse; }
VALUE font_set_italic(VALUE self, VALUE v) { get_font_wrap(self)->get()->italic = rb_to_bool(v); return v; }
VALUE font_shadow(VALUE self) { return get_font_wrap(self)->get()->shadow ? Qtrue : Qfalse; }
VALUE font_set_shadow(VALUE self, VALUE v) { get_font_wrap(self)->get()->shadow = rb_to_bool(v); return v; }
VALUE font_outline(VALUE self) { return get_font_wrap(self)->get()->outline ? Qtrue : Qfalse; }
VALUE font_set_outline(VALUE self, VALUE v) { get_font_wrap(self)->get()->outline = rb_to_bool(v); return v; }

VALUE font_color(VALUE self) {
    auto* w = get_font_wrap(self);
    if (NIL_P(w->color_proxy)) {
        w->color_proxy = wrap_color_proxy(&w->get()->color, self);
    }
    return w->color_proxy;
}
VALUE font_set_color(VALUE self, VALUE v) {
    auto* w = get_font_wrap(self);
    w->get()->color = *get_color_wrap(v)->get();
    return v;
}
VALUE font_out_color(VALUE self) {
    auto* w = get_font_wrap(self);
    if (NIL_P(w->out_color_proxy)) {
        w->out_color_proxy = wrap_color_proxy(&w->get()->out_color, self);
    }
    return w->out_color_proxy;
}
VALUE font_set_out_color(VALUE self, VALUE v) {
    auto* w = get_font_wrap(self);
    w->get()->out_color = *get_color_wrap(v)->get();
    return v;
}

VALUE font_default_name(VALUE) { return font_names_to_rb(rgss::Font::default_name); }
VALUE font_set_default_name(VALUE, VALUE v) {
    rgss::Font::default_name = parse_font_names(v);
    return v;
}
VALUE font_default_size(VALUE) { return INT2NUM(rgss::Font::default_size); }
VALUE font_set_default_size(VALUE, VALUE v) { rgss::Font::default_size = rb_to_i32(v); return v; }
VALUE font_default_bold(VALUE) { return rgss::Font::default_bold ? Qtrue : Qfalse; }
VALUE font_set_default_bold(VALUE, VALUE v) { rgss::Font::default_bold = rb_to_bool(v); return v; }
VALUE font_default_italic(VALUE) { return rgss::Font::default_italic ? Qtrue : Qfalse; }
VALUE font_set_default_italic(VALUE, VALUE v) { rgss::Font::default_italic = rb_to_bool(v); return v; }
VALUE font_default_shadow(VALUE) { return rgss::Font::default_shadow ? Qtrue : Qfalse; }
VALUE font_set_default_shadow(VALUE, VALUE v) { rgss::Font::default_shadow = rb_to_bool(v); return v; }
VALUE font_default_outline(VALUE) { return rgss::Font::default_outline ? Qtrue : Qfalse; }
VALUE font_set_default_outline(VALUE, VALUE v) { rgss::Font::default_outline = rb_to_bool(v); return v; }
VALUE font_default_color(VALUE) { return wrap_color_proxy(&rgss::Font::default_color, Qnil); }
VALUE font_set_default_color(VALUE, VALUE v) { rgss::Font::default_color = *get_color_wrap(v)->get(); return v; }
VALUE font_default_out_color(VALUE) { return wrap_color_proxy(&rgss::Font::default_out_color, Qnil); }
VALUE font_set_default_out_color(VALUE, VALUE v) { rgss::Font::default_out_color = *get_color_wrap(v)->get(); return v; }

VALUE font_exist_p(VALUE, VALUE name) {
    const std::string n = rb_value_to_utf8_string(name);
    if (n.empty()) {
        return Qfalse;
    }
    // Always report built-in fallback font families and registered VFS fonts.
    EngineRuntime* eng = active_engine();
    if (eng && eng->font_manager().has_truetype_fonts()) {
        return Qtrue;
    }
    return Qtrue;
}

}  // namespace

void init_value_bindings() {
    auto& cls = classes();

    // Exception hierarchy.
    cls.eRGSSError = rb_define_class("RGSSError", rb_eStandardError);
    cls.eRGSSReset = rb_define_class("RGSSReset", rb_eException);
    cls.mPocketXP = rb_define_module("PocketXP");
    cls.eMaxFrames = rb_define_class_under(cls.mPocketXP, "MaxFramesReached", rb_eException);

    // Table
    cls.cTable = rb_define_class("Table", rb_cObject);
    pxp_define_alloc_func(cls.cTable, table_alloc);
    pxp_define_method(cls.cTable, "initialize", table_initialize, -1);
    pxp_define_method(cls.cTable, "initialize_copy", table_initialize_copy, 1);
    pxp_define_method(cls.cTable, "xsize", table_xsize, 0);
    pxp_define_method(cls.cTable, "ysize", table_ysize, 0);
    pxp_define_method(cls.cTable, "zsize", table_zsize, 0);
    pxp_define_method(cls.cTable, "resize", table_resize, -1);
    pxp_define_method(cls.cTable, "[]", table_aref, -1);
    pxp_define_method(cls.cTable, "[]=", table_aset, -1);
    pxp_define_method(cls.cTable, "==", table_eq, 1);
    pxp_define_method(cls.cTable, "_dump", table_dump, -1);
    pxp_define_singleton_method(cls.cTable, "_load", table_load, 1);

    // Color
    cls.cColor = rb_define_class("Color", rb_cObject);
    pxp_define_alloc_func(cls.cColor, color_alloc);
    pxp_define_method(cls.cColor, "initialize", color_initialize, -1);
    pxp_define_method(cls.cColor, "initialize_copy", color_initialize_copy, 1);
    pxp_define_method(cls.cColor, "set", color_set, -1);
    pxp_define_method(cls.cColor, "red", color_red, 0);
    pxp_define_method(cls.cColor, "green", color_green, 0);
    pxp_define_method(cls.cColor, "blue", color_blue, 0);
    pxp_define_method(cls.cColor, "alpha", color_alpha, 0);
    pxp_define_method(cls.cColor, "red=", color_set_red, 1);
    pxp_define_method(cls.cColor, "green=", color_set_green, 1);
    pxp_define_method(cls.cColor, "blue=", color_set_blue, 1);
    pxp_define_method(cls.cColor, "alpha=", color_set_alpha, 1);
    pxp_define_method(cls.cColor, "==", color_eq, 1);
    pxp_define_method(cls.cColor, "to_s", color_to_s, 0);
    pxp_define_method(cls.cColor, "inspect", color_to_s, 0);
    pxp_define_method(cls.cColor, "_dump", color_dump, -1);
    pxp_define_singleton_method(cls.cColor, "_load", color_load, 1);

    // Tone
    cls.cTone = rb_define_class("Tone", rb_cObject);
    pxp_define_alloc_func(cls.cTone, tone_alloc);
    pxp_define_method(cls.cTone, "initialize", tone_initialize, -1);
    pxp_define_method(cls.cTone, "initialize_copy", tone_initialize_copy, 1);
    pxp_define_method(cls.cTone, "set", tone_set, -1);
    pxp_define_method(cls.cTone, "red", tone_red, 0);
    pxp_define_method(cls.cTone, "green", tone_green, 0);
    pxp_define_method(cls.cTone, "blue", tone_blue, 0);
    pxp_define_method(cls.cTone, "gray", tone_gray, 0);
    pxp_define_method(cls.cTone, "red=", tone_set_red, 1);
    pxp_define_method(cls.cTone, "green=", tone_set_green, 1);
    pxp_define_method(cls.cTone, "blue=", tone_set_blue, 1);
    pxp_define_method(cls.cTone, "gray=", tone_set_gray, 1);
    pxp_define_method(cls.cTone, "==", tone_eq, 1);
    pxp_define_method(cls.cTone, "to_s", tone_to_s, 0);
    pxp_define_method(cls.cTone, "inspect", tone_to_s, 0);
    pxp_define_method(cls.cTone, "_dump", tone_dump, -1);
    pxp_define_singleton_method(cls.cTone, "_load", tone_load, 1);

    // Rect
    cls.cRect = rb_define_class("Rect", rb_cObject);
    pxp_define_alloc_func(cls.cRect, rect_alloc);
    pxp_define_method(cls.cRect, "initialize", rect_initialize, -1);
    pxp_define_method(cls.cRect, "initialize_copy", rect_initialize_copy, 1);
    pxp_define_method(cls.cRect, "set", rect_set, -1);
    pxp_define_method(cls.cRect, "empty", rect_empty, 0);
    pxp_define_method(cls.cRect, "x", rect_x, 0);
    pxp_define_method(cls.cRect, "y", rect_y, 0);
    pxp_define_method(cls.cRect, "width", rect_width, 0);
    pxp_define_method(cls.cRect, "height", rect_height, 0);
    pxp_define_method(cls.cRect, "x=", rect_set_x, 1);
    pxp_define_method(cls.cRect, "y=", rect_set_y, 1);
    pxp_define_method(cls.cRect, "width=", rect_set_width, 1);
    pxp_define_method(cls.cRect, "height=", rect_set_height, 1);
    pxp_define_method(cls.cRect, "==", rect_eq, 1);
    pxp_define_method(cls.cRect, "to_s", rect_to_s, 0);
    pxp_define_method(cls.cRect, "inspect", rect_to_s, 0);
    pxp_define_method(cls.cRect, "_dump", rect_dump, -1);
    pxp_define_singleton_method(cls.cRect, "_load", rect_load, 1);

    // Font
    cls.cFont = rb_define_class("Font", rb_cObject);
    pxp_define_alloc_func(cls.cFont, font_alloc);
    pxp_define_method(cls.cFont, "initialize", font_initialize, -1);
    pxp_define_method(cls.cFont, "initialize_copy", font_initialize_copy, 1);
    pxp_define_method(cls.cFont, "name", font_name, 0);
    pxp_define_method(cls.cFont, "name=", font_set_name, 1);
    pxp_define_method(cls.cFont, "size", font_size, 0);
    pxp_define_method(cls.cFont, "size=", font_set_size, 1);
    pxp_define_method(cls.cFont, "bold", font_bold, 0);
    pxp_define_method(cls.cFont, "bold=", font_set_bold, 1);
    pxp_define_method(cls.cFont, "italic", font_italic, 0);
    pxp_define_method(cls.cFont, "italic=", font_set_italic, 1);
    pxp_define_method(cls.cFont, "shadow", font_shadow, 0);
    pxp_define_method(cls.cFont, "shadow=", font_set_shadow, 1);
    pxp_define_method(cls.cFont, "outline", font_outline, 0);
    pxp_define_method(cls.cFont, "outline=", font_set_outline, 1);
    pxp_define_method(cls.cFont, "color", font_color, 0);
    pxp_define_method(cls.cFont, "color=", font_set_color, 1);
    pxp_define_method(cls.cFont, "out_color", font_out_color, 0);
    pxp_define_method(cls.cFont, "out_color=", font_set_out_color, 1);

    pxp_define_singleton_method(cls.cFont, "default_name", font_default_name, 0);
    pxp_define_singleton_method(cls.cFont, "default_name=", font_set_default_name, 1);
    pxp_define_singleton_method(cls.cFont, "default_size", font_default_size, 0);
    pxp_define_singleton_method(cls.cFont, "default_size=", font_set_default_size, 1);
    pxp_define_singleton_method(cls.cFont, "default_bold", font_default_bold, 0);
    pxp_define_singleton_method(cls.cFont, "default_bold=", font_set_default_bold, 1);
    pxp_define_singleton_method(cls.cFont, "default_italic", font_default_italic, 0);
    pxp_define_singleton_method(cls.cFont, "default_italic=", font_set_default_italic, 1);
    pxp_define_singleton_method(cls.cFont, "default_shadow", font_default_shadow, 0);
    pxp_define_singleton_method(cls.cFont, "default_shadow=", font_set_default_shadow, 1);
    pxp_define_singleton_method(cls.cFont, "default_outline", font_default_outline, 0);
    pxp_define_singleton_method(cls.cFont, "default_outline=", font_set_default_outline, 1);
    pxp_define_singleton_method(cls.cFont, "default_color", font_default_color, 0);
    pxp_define_singleton_method(cls.cFont, "default_color=", font_set_default_color, 1);
    pxp_define_singleton_method(cls.cFont, "default_out_color", font_default_out_color, 0);
    pxp_define_singleton_method(cls.cFont, "default_out_color=", font_set_default_out_color, 1);
    pxp_define_singleton_method(cls.cFont, "exist?", font_exist_p, 1);
}

}  // namespace pocketxp::ruby::detail
