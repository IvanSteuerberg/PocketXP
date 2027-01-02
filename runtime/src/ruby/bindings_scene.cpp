// SPDX-License-Identifier: MIT
#include "ruby_internal.hpp"

#include <algorithm>
#include <array>
#include <vector>

namespace pocketxp::ruby::detail {
namespace {

// Tracks live scene wrappers so EngineRuntime destruction can safely detach
// raw pointers before GC finalizes Ruby objects.
std::vector<rgss::Viewport*> g_live_viewports;
std::vector<rgss::Drawable*> g_live_drawables;

template <typename T>
void track_ptr(std::vector<T*>& vec, T* p) {
    if (p) vec.push_back(p);
}

template <typename T>
void untrack_ptr(std::vector<T*>& vec, T* p) {
    auto it = std::find(vec.begin(), vec.end(), p);
    if (it != vec.end()) {
        vec.erase(it);
    }
}

struct ViewportWrap {
    std::unique_ptr<rgss::Viewport> vp;
    VALUE rect_proxy = Qnil;
    VALUE color_proxy = Qnil;
    VALUE tone_proxy = Qnil;
};

struct SpriteWrap {
    std::unique_ptr<rgss::Sprite> sprite;
    VALUE viewport_val = Qnil;
    VALUE bitmap_val = Qnil;
    VALUE src_rect_proxy = Qnil;
    VALUE color_proxy = Qnil;
    VALUE tone_proxy = Qnil;
    VALUE pattern_val = Qnil;
    std::int32_t pattern_opacity = 255;
    std::int32_t pattern_blend_type = 0;
    std::int32_t pattern_scroll_x = 0;
    std::int32_t pattern_scroll_y = 0;
    double pattern_zoom_x = 1.0;
    double pattern_zoom_y = 1.0;
    bool pattern_tile = true;
};

struct PlaneWrap {
    std::unique_ptr<rgss::Plane> plane;
    VALUE viewport_val = Qnil;
    VALUE bitmap_val = Qnil;
    VALUE color_proxy = Qnil;
    VALUE tone_proxy = Qnil;
};

struct TilemapWrap {
    std::unique_ptr<rgss::Tilemap> tilemap;
    VALUE viewport_val = Qnil;
    VALUE tileset_val = Qnil;
    VALUE map_data_val = Qnil;
    VALUE priorities_val = Qnil;
    VALUE flash_data_val = Qnil;
    VALUE autotiles_proxy = Qnil;
    std::array<VALUE, rgss::Tilemap::kAutotileCount> autotile_vals{};
    TilemapWrap() { autotile_vals.fill(Qnil); }
};

struct AutotilesWrap {
    VALUE tilemap_val = Qnil;
};

struct WindowWrap {
    std::unique_ptr<rgss::Window> window;
    VALUE viewport_val = Qnil;
    VALUE windowskin_val = Qnil;
    VALUE contents_val = Qnil;
    VALUE cursor_rect_proxy = Qnil;
};

void vp_mark(void* ptr) {
    auto* w = static_cast<ViewportWrap*>(ptr);
    if (!w) return;
    if (!NIL_P(w->rect_proxy)) rb_gc_mark(w->rect_proxy);
    if (!NIL_P(w->color_proxy)) rb_gc_mark(w->color_proxy);
    if (!NIL_P(w->tone_proxy)) rb_gc_mark(w->tone_proxy);
}
void vp_free(void* ptr) {
    auto* w = static_cast<ViewportWrap*>(ptr);
    if (w) {
        if (w->vp) untrack_ptr(g_live_viewports, w->vp.get());
        delete w;
    }
}

void sprite_mark(void* ptr) {
    auto* w = static_cast<SpriteWrap*>(ptr);
    if (!w) return;
    if (!NIL_P(w->viewport_val)) rb_gc_mark(w->viewport_val);
    if (!NIL_P(w->bitmap_val)) rb_gc_mark(w->bitmap_val);
    if (!NIL_P(w->src_rect_proxy)) rb_gc_mark(w->src_rect_proxy);
    if (!NIL_P(w->color_proxy)) rb_gc_mark(w->color_proxy);
    if (!NIL_P(w->tone_proxy)) rb_gc_mark(w->tone_proxy);
    if (!NIL_P(w->pattern_val)) rb_gc_mark(w->pattern_val);
}
void sprite_free(void* ptr) {
    auto* w = static_cast<SpriteWrap*>(ptr);
    if (w) {
        if (w->sprite) untrack_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->sprite.get()));
        delete w;
    }
}

void plane_mark(void* ptr) {
    auto* w = static_cast<PlaneWrap*>(ptr);
    if (!w) return;
    if (!NIL_P(w->viewport_val)) rb_gc_mark(w->viewport_val);
    if (!NIL_P(w->bitmap_val)) rb_gc_mark(w->bitmap_val);
    if (!NIL_P(w->color_proxy)) rb_gc_mark(w->color_proxy);
    if (!NIL_P(w->tone_proxy)) rb_gc_mark(w->tone_proxy);
}
void plane_free(void* ptr) {
    auto* w = static_cast<PlaneWrap*>(ptr);
    if (w) {
        if (w->plane) untrack_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->plane.get()));
        delete w;
    }
}

void tilemap_mark(void* ptr) {
    auto* w = static_cast<TilemapWrap*>(ptr);
    if (!w) return;
    if (!NIL_P(w->viewport_val)) rb_gc_mark(w->viewport_val);
    if (!NIL_P(w->tileset_val)) rb_gc_mark(w->tileset_val);
    if (!NIL_P(w->map_data_val)) rb_gc_mark(w->map_data_val);
    if (!NIL_P(w->priorities_val)) rb_gc_mark(w->priorities_val);
    if (!NIL_P(w->flash_data_val)) rb_gc_mark(w->flash_data_val);
    if (!NIL_P(w->autotiles_proxy)) rb_gc_mark(w->autotiles_proxy);
    for (VALUE av : w->autotile_vals) {
        if (!NIL_P(av)) rb_gc_mark(av);
    }
}
void tilemap_free(void* ptr) {
    auto* w = static_cast<TilemapWrap*>(ptr);
    if (w) {
        if (w->tilemap) untrack_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->tilemap.get()));
        delete w;
    }
}

void autotiles_mark(void* ptr) {
    auto* w = static_cast<AutotilesWrap*>(ptr);
    if (w && !NIL_P(w->tilemap_val)) rb_gc_mark(w->tilemap_val);
}
void autotiles_free(void* ptr) { delete static_cast<AutotilesWrap*>(ptr); }

void window_mark(void* ptr) {
    auto* w = static_cast<WindowWrap*>(ptr);
    if (!w) return;
    if (!NIL_P(w->viewport_val)) rb_gc_mark(w->viewport_val);
    if (!NIL_P(w->windowskin_val)) rb_gc_mark(w->windowskin_val);
    if (!NIL_P(w->contents_val)) rb_gc_mark(w->contents_val);
    if (!NIL_P(w->cursor_rect_proxy)) rb_gc_mark(w->cursor_rect_proxy);
}
void window_free(void* ptr) {
    auto* w = static_cast<WindowWrap*>(ptr);
    if (w) {
        if (w->window) untrack_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->window.get()));
        delete w;
    }
}

const rb_data_type_t kSpriteDataType = {
    "PocketXP::Sprite", {sprite_mark, sprite_free, nullptr, nullptr, {nullptr}},
    nullptr, nullptr, RUBY_TYPED_FREE_IMMEDIATELY,
};
const rb_data_type_t kPlaneDataType = {
    "PocketXP::Plane", {plane_mark, plane_free, nullptr, nullptr, {nullptr}},
    nullptr, nullptr, RUBY_TYPED_FREE_IMMEDIATELY,
};
const rb_data_type_t kTilemapDataType = {
    "PocketXP::Tilemap", {tilemap_mark, tilemap_free, nullptr, nullptr, {nullptr}},
    nullptr, nullptr, RUBY_TYPED_FREE_IMMEDIATELY,
};
const rb_data_type_t kAutotilesDataType = {
    "PocketXP::TilemapAutotiles", {autotiles_mark, autotiles_free, nullptr, nullptr, {nullptr}},
    nullptr, nullptr, RUBY_TYPED_FREE_IMMEDIATELY,
};
const rb_data_type_t kWindowDataType = {
    "PocketXP::Window", {window_mark, window_free, nullptr, nullptr, {nullptr}},
    nullptr, nullptr, RUBY_TYPED_FREE_IMMEDIATELY,
};

}  // namespace

const rb_data_type_t kViewportDataType = {
    "PocketXP::Viewport", {vp_mark, vp_free, nullptr, nullptr, {nullptr}},
    nullptr, nullptr, RUBY_TYPED_FREE_IMMEDIATELY,
};

rgss::Viewport* get_optional_viewport(VALUE obj) {
    if (NIL_P(obj)) {
        return nullptr;
    }
    ViewportWrap* w = nullptr;
    TypedData_Get_Struct(obj, ViewportWrap, &kViewportDataType, w);
    if (!w || !w->vp || w->vp->disposed()) {
        raise_disposed("Viewport");
    }
    return w->vp.get();
}

void detach_all_scene_objects_for_context(rgss::GraphicsContext*) {
    for (auto* vp : g_live_viewports) {
        if (vp) vp->dispose();
    }
    for (auto* d : g_live_drawables) {
        if (d) d->dispose();
    }
    g_live_viewports.clear();
    g_live_drawables.clear();
}

namespace {

rgss::Viewport* check_vp(VALUE self, ViewportWrap** out_w = nullptr) {
    ViewportWrap* w = nullptr;
    TypedData_Get_Struct(self, ViewportWrap, &kViewportDataType, w);
    if (!w || !w->vp || w->vp->disposed()) raise_disposed("Viewport");
    if (out_w) *out_w = w;
    return w->vp.get();
}

rgss::Sprite* check_sprite(VALUE self, SpriteWrap** out_w = nullptr) {
    SpriteWrap* w = nullptr;
    TypedData_Get_Struct(self, SpriteWrap, &kSpriteDataType, w);
    if (!w || !w->sprite || w->sprite->disposed()) raise_disposed("Sprite");
    if (out_w) *out_w = w;
    return w->sprite.get();
}

rgss::Plane* check_plane(VALUE self, PlaneWrap** out_w = nullptr) {
    PlaneWrap* w = nullptr;
    TypedData_Get_Struct(self, PlaneWrap, &kPlaneDataType, w);
    if (!w || !w->plane || w->plane->disposed()) raise_disposed("Plane");
    if (out_w) *out_w = w;
    return w->plane.get();
}

rgss::Tilemap* check_tilemap(VALUE self, TilemapWrap** out_w = nullptr) {
    TilemapWrap* w = nullptr;
    TypedData_Get_Struct(self, TilemapWrap, &kTilemapDataType, w);
    if (!w || !w->tilemap || w->tilemap->disposed()) raise_disposed("Tilemap");
    if (out_w) *out_w = w;
    return w->tilemap.get();
}

rgss::Window* check_window(VALUE self, WindowWrap** out_w = nullptr) {
    WindowWrap* w = nullptr;
    TypedData_Get_Struct(self, WindowWrap, &kWindowDataType, w);
    if (!w || !w->window || w->window->disposed()) raise_disposed("Window");
    if (out_w) *out_w = w;
    return w->window.get();
}

rgss::Bitmap* get_optional_bitmap(VALUE v) {
    if (NIL_P(v)) return nullptr;
    return check_bitmap_not_disposed(v);
}

rgss::Table* get_optional_table(VALUE v) {
    if (NIL_P(v)) return nullptr;
    return get_table_wrap(v)->get();
}

// ============================================================================
// Viewport
// ============================================================================

VALUE vp_alloc(VALUE klass) {
    return TypedData_Wrap_Struct(klass, &kViewportDataType, new ViewportWrap());
}

VALUE vp_initialize(int argc, VALUE* argv, VALUE self) {
    ViewportWrap* w = nullptr;
    TypedData_Get_Struct(self, ViewportWrap, &kViewportDataType, w);
    EngineRuntime* eng = require_engine();
    auto* ctx = &eng->graphics_context();
    if (argc == 0) {
        w->vp = std::make_unique<rgss::Viewport>(
            ctx, 0, 0, static_cast<std::int32_t>(ctx->width()),
            static_cast<std::int32_t>(ctx->height()));
    } else if (argc == 1) {
        w->vp = std::make_unique<rgss::Viewport>(ctx, *get_rect_wrap(argv[0])->get());
    } else if (argc == 4) {
        w->vp = std::make_unique<rgss::Viewport>(
            ctx, rb_to_i32(argv[0]), rb_to_i32(argv[1]), rb_to_i32(argv[2]), rb_to_i32(argv[3]));
    } else {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 0, 1, or 4)", argc);
    }
    track_ptr(g_live_viewports, w->vp.get());
    return self;
}

VALUE vp_dispose(VALUE self) {
    ViewportWrap* w = nullptr;
    TypedData_Get_Struct(self, ViewportWrap, &kViewportDataType, w);
    if (w && w->vp) {
        untrack_ptr(g_live_viewports, w->vp.get());
        w->vp->dispose();
    }
    return Qnil;
}
VALUE vp_disposed_p(VALUE self) {
    ViewportWrap* w = nullptr;
    TypedData_Get_Struct(self, ViewportWrap, &kViewportDataType, w);
    return (!w || !w->vp || w->vp->disposed()) ? Qtrue : Qfalse;
}
VALUE vp_flash(VALUE self, VALUE color, VALUE duration) {
    auto* vp = check_vp(self);
    if (NIL_P(color)) {
        vp->flash(nullptr, rb_to_i32(duration));
    } else {
        vp->flash(get_color_wrap(color)->get(), rb_to_i32(duration));
    }
    return Qnil;
}
VALUE vp_update(VALUE self) { check_vp(self)->update(); return Qnil; }
VALUE vp_rect(VALUE self) {
    ViewportWrap* w = nullptr;
    auto* vp = check_vp(self, &w);
    return wrap_rect(vp->rect());
}
VALUE vp_set_rect(VALUE self, VALUE v) { check_vp(self)->set_rect(*get_rect_wrap(v)->get()); return v; }
VALUE vp_visible(VALUE self) { return check_vp(self)->visible() ? Qtrue : Qfalse; }
VALUE vp_set_visible(VALUE self, VALUE v) { check_vp(self)->set_visible(rb_to_bool(v)); return v; }
VALUE vp_z(VALUE self) { return INT2NUM(check_vp(self)->z()); }
VALUE vp_set_z(VALUE self, VALUE v) { check_vp(self)->set_z(rb_to_i32(v)); return v; }
VALUE vp_ox(VALUE self) { return INT2NUM(check_vp(self)->ox()); }
VALUE vp_set_ox(VALUE self, VALUE v) { check_vp(self)->set_ox(rb_to_i32(v)); return v; }
VALUE vp_oy(VALUE self) { return INT2NUM(check_vp(self)->oy()); }
VALUE vp_set_oy(VALUE self, VALUE v) { check_vp(self)->set_oy(rb_to_i32(v)); return v; }
VALUE vp_color(VALUE self) {
    ViewportWrap* w = nullptr;
    auto* vp = check_vp(self, &w);
    if (NIL_P(w->color_proxy)) w->color_proxy = wrap_color_proxy(&vp->color(), self);
    return w->color_proxy;
}
VALUE vp_set_color(VALUE self, VALUE v) { check_vp(self)->set_color(*get_color_wrap(v)->get()); return v; }
VALUE vp_tone(VALUE self) {
    ViewportWrap* w = nullptr;
    auto* vp = check_vp(self, &w);
    if (NIL_P(w->tone_proxy)) w->tone_proxy = wrap_tone_proxy(&vp->tone(), self);
    return w->tone_proxy;
}
VALUE vp_set_tone(VALUE self, VALUE v) { check_vp(self)->set_tone(*get_tone_wrap(v)->get()); return v; }

// ============================================================================
// Sprite
// ============================================================================

VALUE sprite_alloc(VALUE klass) {
    return TypedData_Wrap_Struct(klass, &kSpriteDataType, new SpriteWrap());
}
VALUE sprite_initialize(int argc, VALUE* argv, VALUE self) {
    if (argc > 1) rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 0..1)", argc);
    SpriteWrap* w = nullptr;
    TypedData_Get_Struct(self, SpriteWrap, &kSpriteDataType, w);
    EngineRuntime* eng = require_engine();
    VALUE vp_val = (argc == 1) ? argv[0] : Qnil;
    rgss::Viewport* vp = get_optional_viewport(vp_val);
    w->viewport_val = vp_val;
    w->sprite = std::make_unique<rgss::Sprite>(&eng->graphics_context(), vp);
    track_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->sprite.get()));
    return self;
}
VALUE sprite_dispose(VALUE self) {
    SpriteWrap* w = nullptr;
    TypedData_Get_Struct(self, SpriteWrap, &kSpriteDataType, w);
    if (w && w->sprite) {
        untrack_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->sprite.get()));
        w->sprite->dispose();
    }
    return Qnil;
}
VALUE sprite_disposed_p(VALUE self) {
    SpriteWrap* w = nullptr;
    TypedData_Get_Struct(self, SpriteWrap, &kSpriteDataType, w);
    return (!w || !w->sprite || w->sprite->disposed()) ? Qtrue : Qfalse;
}
VALUE sprite_flash(VALUE self, VALUE color, VALUE duration) {
    auto* s = check_sprite(self);
    if (NIL_P(color)) s->flash(nullptr, rb_to_i32(duration));
    else s->flash(get_color_wrap(color)->get(), rb_to_i32(duration));
    return Qnil;
}
VALUE sprite_update(VALUE self) { check_sprite(self)->update(); return Qnil; }
VALUE sprite_width(VALUE self) { return INT2NUM(check_sprite(self)->width()); }
VALUE sprite_height(VALUE self) { return INT2NUM(check_sprite(self)->height()); }
VALUE sprite_viewport(VALUE self) {
    SpriteWrap* w = nullptr;
    check_sprite(self, &w);
    return w->viewport_val;
}
VALUE sprite_set_viewport(VALUE self, VALUE v) {
    SpriteWrap* w = nullptr;
    auto* s = check_sprite(self, &w);
    s->set_viewport(get_optional_viewport(v));
    w->viewport_val = v;
    return v;
}
VALUE sprite_bitmap(VALUE self) {
    SpriteWrap* w = nullptr;
    check_sprite(self, &w);
    return w->bitmap_val;
}
VALUE sprite_set_bitmap(VALUE self, VALUE v) {
    SpriteWrap* w = nullptr;
    auto* s = check_sprite(self, &w);
    s->set_bitmap(get_optional_bitmap(v));
    w->bitmap_val = v;
    return v;
}
VALUE sprite_src_rect(VALUE self) {
    SpriteWrap* w = nullptr;
    auto* s = check_sprite(self, &w);
    if (NIL_P(w->src_rect_proxy)) w->src_rect_proxy = wrap_rect_proxy(&s->src_rect(), self);
    return w->src_rect_proxy;
}
VALUE sprite_set_src_rect(VALUE self, VALUE v) { check_sprite(self)->set_src_rect(*get_rect_wrap(v)->get()); return v; }
VALUE sprite_visible(VALUE self) { return check_sprite(self)->visible() ? Qtrue : Qfalse; }
VALUE sprite_set_visible(VALUE self, VALUE v) { check_sprite(self)->set_visible(rb_to_bool(v)); return v; }
VALUE sprite_x(VALUE self) { return DBL2NUM(check_sprite(self)->x()); }
VALUE sprite_set_x(VALUE self, VALUE v) { check_sprite(self)->set_x(static_cast<float>(rb_to_double(v))); return v; }
VALUE sprite_y(VALUE self) { return DBL2NUM(check_sprite(self)->y()); }
VALUE sprite_set_y(VALUE self, VALUE v) { check_sprite(self)->set_y(static_cast<float>(rb_to_double(v))); return v; }
VALUE sprite_z(VALUE self) { return INT2NUM(check_sprite(self)->z()); }
VALUE sprite_set_z(VALUE self, VALUE v) { check_sprite(self)->set_z(rb_to_i32(v)); return v; }
VALUE sprite_ox(VALUE self) { return DBL2NUM(check_sprite(self)->ox()); }
VALUE sprite_set_ox(VALUE self, VALUE v) { check_sprite(self)->set_ox(static_cast<float>(rb_to_double(v))); return v; }
VALUE sprite_oy(VALUE self) { return DBL2NUM(check_sprite(self)->oy()); }
VALUE sprite_set_oy(VALUE self, VALUE v) { check_sprite(self)->set_oy(static_cast<float>(rb_to_double(v))); return v; }
VALUE sprite_zoom_x(VALUE self) { return DBL2NUM(check_sprite(self)->zoom_x()); }
VALUE sprite_set_zoom_x(VALUE self, VALUE v) { check_sprite(self)->set_zoom_x(static_cast<float>(rb_to_double(v))); return v; }
VALUE sprite_zoom_y(VALUE self) { return DBL2NUM(check_sprite(self)->zoom_y()); }
VALUE sprite_set_zoom_y(VALUE self, VALUE v) { check_sprite(self)->set_zoom_y(static_cast<float>(rb_to_double(v))); return v; }
VALUE sprite_angle(VALUE self) { return DBL2NUM(check_sprite(self)->angle()); }
VALUE sprite_set_angle(VALUE self, VALUE v) { check_sprite(self)->set_angle(static_cast<float>(rb_to_double(v))); return v; }
VALUE sprite_mirror(VALUE self) { return check_sprite(self)->mirror() ? Qtrue : Qfalse; }
VALUE sprite_set_mirror(VALUE self, VALUE v) { check_sprite(self)->set_mirror(rb_to_bool(v)); return v; }
VALUE sprite_bush_depth(VALUE self) { return INT2NUM(check_sprite(self)->bush_depth()); }
VALUE sprite_set_bush_depth(VALUE self, VALUE v) { check_sprite(self)->set_bush_depth(rb_to_i32(v)); return v; }
VALUE sprite_bush_opacity(VALUE self) { return INT2NUM(check_sprite(self)->bush_opacity()); }
VALUE sprite_set_bush_opacity(VALUE self, VALUE v) {
    check_sprite(self)->set_bush_opacity(static_cast<std::uint8_t>(std::clamp<std::int32_t>(rb_to_i32(v), 0, 255)));
    return v;
}
VALUE sprite_opacity(VALUE self) { return INT2NUM(check_sprite(self)->opacity()); }
VALUE sprite_set_opacity(VALUE self, VALUE v) { check_sprite(self)->set_opacity(rb_to_i32(v)); return v; }
VALUE sprite_blend_type(VALUE self) { return INT2NUM(static_cast<int>(check_sprite(self)->blend_type())); }
VALUE sprite_set_blend_type(VALUE self, VALUE v) {
    const int b = static_cast<int>(std::clamp<std::int32_t>(rb_to_i32(v), 0, 2));
    check_sprite(self)->set_blend_type(static_cast<pal::BlendType>(b));
    return v;
}
VALUE sprite_color(VALUE self) {
    SpriteWrap* w = nullptr;
    auto* s = check_sprite(self, &w);
    if (NIL_P(w->color_proxy)) w->color_proxy = wrap_color_proxy(&s->color(), self);
    return w->color_proxy;
}
VALUE sprite_set_color(VALUE self, VALUE v) { check_sprite(self)->set_color(*get_color_wrap(v)->get()); return v; }
VALUE sprite_tone(VALUE self) {
    SpriteWrap* w = nullptr;
    auto* s = check_sprite(self, &w);
    if (NIL_P(w->tone_proxy)) w->tone_proxy = wrap_tone_proxy(&s->tone(), self);
    return w->tone_proxy;
}
VALUE sprite_set_tone(VALUE self, VALUE v) { check_sprite(self)->set_tone(*get_tone_wrap(v)->get()); return v; }
VALUE sprite_wave_amp(VALUE self) { return DBL2NUM(check_sprite(self)->wave_amp()); }
VALUE sprite_set_wave_amp(VALUE self, VALUE v) { check_sprite(self)->set_wave_amp(static_cast<float>(rb_to_double(v))); return v; }
VALUE sprite_wave_length(VALUE self) { return DBL2NUM(check_sprite(self)->wave_length()); }
VALUE sprite_set_wave_length(VALUE self, VALUE v) { check_sprite(self)->set_wave_length(static_cast<float>(rb_to_double(v))); return v; }
VALUE sprite_wave_speed(VALUE self) { return DBL2NUM(check_sprite(self)->wave_speed()); }
VALUE sprite_set_wave_speed(VALUE self, VALUE v) { check_sprite(self)->set_wave_speed(static_cast<float>(rb_to_double(v))); return v; }
VALUE sprite_wave_phase(VALUE self) { return DBL2NUM(check_sprite(self)->wave_phase()); }
VALUE sprite_set_wave_phase(VALUE self, VALUE v) { check_sprite(self)->set_wave_phase(static_cast<float>(rb_to_double(v))); return v; }

// Extended RGSS1 runtime API Sprite pattern extension accessors (stored & GC-marked cleanly).
VALUE sprite_pattern(VALUE self) { SpriteWrap* w = nullptr; check_sprite(self, &w); return w->pattern_val; }
VALUE sprite_set_pattern(VALUE self, VALUE v) {
    SpriteWrap* w = nullptr;
    check_sprite(self, &w);
    if (!NIL_P(v)) (void)check_bitmap_not_disposed(v);
    w->pattern_val = v;
    return v;
}
VALUE sprite_pattern_opacity(VALUE self) { SpriteWrap* w = nullptr; check_sprite(self, &w); return INT2NUM(w->pattern_opacity); }
VALUE sprite_set_pattern_opacity(VALUE self, VALUE v) {
    SpriteWrap* w = nullptr;
    check_sprite(self, &w);
    w->pattern_opacity = std::clamp<std::int32_t>(rb_to_i32(v), 0, 255);
    return v;
}
VALUE sprite_pattern_blend_type(VALUE self) { SpriteWrap* w = nullptr; check_sprite(self, &w); return INT2NUM(w->pattern_blend_type); }
VALUE sprite_set_pattern_blend_type(VALUE self, VALUE v) {
    SpriteWrap* w = nullptr;
    check_sprite(self, &w);
    w->pattern_blend_type = std::clamp<std::int32_t>(rb_to_i32(v), 0, 2);
    return v;
}
VALUE sprite_pattern_scroll_x(VALUE self) { SpriteWrap* w = nullptr; check_sprite(self, &w); return INT2NUM(w->pattern_scroll_x); }
VALUE sprite_set_pattern_scroll_x(VALUE self, VALUE v) { SpriteWrap* w = nullptr; check_sprite(self, &w); w->pattern_scroll_x = rb_to_i32(v); return v; }
VALUE sprite_pattern_scroll_y(VALUE self) { SpriteWrap* w = nullptr; check_sprite(self, &w); return INT2NUM(w->pattern_scroll_y); }
VALUE sprite_set_pattern_scroll_y(VALUE self, VALUE v) { SpriteWrap* w = nullptr; check_sprite(self, &w); w->pattern_scroll_y = rb_to_i32(v); return v; }
VALUE sprite_pattern_zoom_x(VALUE self) { SpriteWrap* w = nullptr; check_sprite(self, &w); return DBL2NUM(w->pattern_zoom_x); }
VALUE sprite_set_pattern_zoom_x(VALUE self, VALUE v) { SpriteWrap* w = nullptr; check_sprite(self, &w); w->pattern_zoom_x = rb_to_double(v); return v; }
VALUE sprite_pattern_zoom_y(VALUE self) { SpriteWrap* w = nullptr; check_sprite(self, &w); return DBL2NUM(w->pattern_zoom_y); }
VALUE sprite_set_pattern_zoom_y(VALUE self, VALUE v) { SpriteWrap* w = nullptr; check_sprite(self, &w); w->pattern_zoom_y = rb_to_double(v); return v; }
VALUE sprite_pattern_tile(VALUE self) { SpriteWrap* w = nullptr; check_sprite(self, &w); return w->pattern_tile ? Qtrue : Qfalse; }
VALUE sprite_set_pattern_tile(VALUE self, VALUE v) { SpriteWrap* w = nullptr; check_sprite(self, &w); w->pattern_tile = rb_to_bool(v); return v; }

// ============================================================================
// Plane
// ============================================================================

VALUE plane_alloc(VALUE klass) {
    return TypedData_Wrap_Struct(klass, &kPlaneDataType, new PlaneWrap());
}
VALUE plane_initialize(int argc, VALUE* argv, VALUE self) {
    if (argc > 1) rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 0..1)", argc);
    PlaneWrap* w = nullptr;
    TypedData_Get_Struct(self, PlaneWrap, &kPlaneDataType, w);
    EngineRuntime* eng = require_engine();
    VALUE vp_val = (argc == 1) ? argv[0] : Qnil;
    rgss::Viewport* vp = get_optional_viewport(vp_val);
    w->viewport_val = vp_val;
    w->plane = std::make_unique<rgss::Plane>(&eng->graphics_context(), vp);
    track_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->plane.get()));
    return self;
}
VALUE plane_dispose(VALUE self) {
    PlaneWrap* w = nullptr;
    TypedData_Get_Struct(self, PlaneWrap, &kPlaneDataType, w);
    if (w && w->plane) {
        untrack_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->plane.get()));
        w->plane->dispose();
    }
    return Qnil;
}
VALUE plane_disposed_p(VALUE self) {
    PlaneWrap* w = nullptr;
    TypedData_Get_Struct(self, PlaneWrap, &kPlaneDataType, w);
    return (!w || !w->plane || w->plane->disposed()) ? Qtrue : Qfalse;
}
VALUE plane_viewport(VALUE self) { PlaneWrap* w = nullptr; check_plane(self, &w); return w->viewport_val; }
VALUE plane_set_viewport(VALUE self, VALUE v) {
    PlaneWrap* w = nullptr;
    auto* p = check_plane(self, &w);
    p->set_viewport(get_optional_viewport(v));
    w->viewport_val = v;
    return v;
}
VALUE plane_bitmap(VALUE self) { PlaneWrap* w = nullptr; check_plane(self, &w); return w->bitmap_val; }
VALUE plane_set_bitmap(VALUE self, VALUE v) {
    PlaneWrap* w = nullptr;
    auto* p = check_plane(self, &w);
    p->set_bitmap(get_optional_bitmap(v));
    w->bitmap_val = v;
    return v;
}
VALUE plane_z(VALUE self) { return INT2NUM(check_plane(self)->z()); }
VALUE plane_set_z(VALUE self, VALUE v) { check_plane(self)->set_z(rb_to_i32(v)); return v; }
VALUE plane_visible(VALUE self) { return check_plane(self)->visible() ? Qtrue : Qfalse; }
VALUE plane_set_visible(VALUE self, VALUE v) { check_plane(self)->set_visible(rb_to_bool(v)); return v; }
VALUE plane_ox(VALUE self) { return INT2NUM(check_plane(self)->ox()); }
VALUE plane_set_ox(VALUE self, VALUE v) { check_plane(self)->set_ox(rb_to_i32(v)); return v; }
VALUE plane_oy(VALUE self) { return INT2NUM(check_plane(self)->oy()); }
VALUE plane_set_oy(VALUE self, VALUE v) { check_plane(self)->set_oy(rb_to_i32(v)); return v; }
VALUE plane_zoom_x(VALUE self) { return DBL2NUM(check_plane(self)->zoom_x()); }
VALUE plane_set_zoom_x(VALUE self, VALUE v) { check_plane(self)->set_zoom_x(static_cast<float>(rb_to_double(v))); return v; }
VALUE plane_zoom_y(VALUE self) { return DBL2NUM(check_plane(self)->zoom_y()); }
VALUE plane_set_zoom_y(VALUE self, VALUE v) { check_plane(self)->set_zoom_y(static_cast<float>(rb_to_double(v))); return v; }
VALUE plane_opacity(VALUE self) { return INT2NUM(check_plane(self)->opacity()); }
VALUE plane_set_opacity(VALUE self, VALUE v) { check_plane(self)->set_opacity(rb_to_i32(v)); return v; }
VALUE plane_blend_type(VALUE self) { return INT2NUM(static_cast<int>(check_plane(self)->blend_type())); }
VALUE plane_set_blend_type(VALUE self, VALUE v) {
    check_plane(self)->set_blend_type(static_cast<pal::BlendType>(std::clamp<std::int32_t>(rb_to_i32(v), 0, 2)));
    return v;
}
VALUE plane_color(VALUE self) {
    PlaneWrap* w = nullptr;
    auto* p = check_plane(self, &w);
    if (NIL_P(w->color_proxy)) w->color_proxy = wrap_color_proxy(&p->color(), self);
    return w->color_proxy;
}
VALUE plane_set_color(VALUE self, VALUE v) { check_plane(self)->set_color(*get_color_wrap(v)->get()); return v; }
VALUE plane_tone(VALUE self) {
    PlaneWrap* w = nullptr;
    auto* p = check_plane(self, &w);
    if (NIL_P(w->tone_proxy)) w->tone_proxy = wrap_tone_proxy(&p->tone(), self);
    return w->tone_proxy;
}
VALUE plane_set_tone(VALUE self, VALUE v) { check_plane(self)->set_tone(*get_tone_wrap(v)->get()); return v; }

// ============================================================================
// Tilemap & Autotiles proxy
// ============================================================================

VALUE autotiles_aref(VALUE self, VALUE idx) {
    AutotilesWrap* aw = nullptr;
    TypedData_Get_Struct(self, AutotilesWrap, &kAutotilesDataType, aw);
    TilemapWrap* tw = nullptr;
    check_tilemap(aw->tilemap_val, &tw);
    const std::int32_t i = rb_to_i32(idx);
    if (i < 0 || i >= static_cast<std::int32_t>(rgss::Tilemap::kAutotileCount)) return Qnil;
    return tw->autotile_vals[static_cast<std::size_t>(i)];
}
VALUE autotiles_aset(VALUE self, VALUE idx, VALUE bmp_val) {
    AutotilesWrap* aw = nullptr;
    TypedData_Get_Struct(self, AutotilesWrap, &kAutotilesDataType, aw);
    TilemapWrap* tw = nullptr;
    auto* tm = check_tilemap(aw->tilemap_val, &tw);
    const std::int32_t i = rb_to_i32(idx);
    if (i < 0 || i >= static_cast<std::int32_t>(rgss::Tilemap::kAutotileCount)) return bmp_val;
    tm->set_autotile(static_cast<std::size_t>(i), get_optional_bitmap(bmp_val));
    tw->autotile_vals[static_cast<std::size_t>(i)] = bmp_val;
    return bmp_val;
}
VALUE autotiles_size(VALUE) { return INT2NUM(static_cast<int>(rgss::Tilemap::kAutotileCount)); }

VALUE tilemap_alloc(VALUE klass) {
    return TypedData_Wrap_Struct(klass, &kTilemapDataType, new TilemapWrap());
}
VALUE tilemap_initialize(int argc, VALUE* argv, VALUE self) {
    if (argc > 1) rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 0..1)", argc);
    TilemapWrap* w = nullptr;
    TypedData_Get_Struct(self, TilemapWrap, &kTilemapDataType, w);
    EngineRuntime* eng = require_engine();
    VALUE vp_val = (argc == 1) ? argv[0] : Qnil;
    rgss::Viewport* vp = get_optional_viewport(vp_val);
    w->viewport_val = vp_val;
    w->tilemap = std::make_unique<rgss::Tilemap>(&eng->graphics_context(), vp);
    track_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->tilemap.get()));
    return self;
}
VALUE tilemap_dispose(VALUE self) {
    TilemapWrap* w = nullptr;
    TypedData_Get_Struct(self, TilemapWrap, &kTilemapDataType, w);
    if (w && w->tilemap) {
        untrack_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->tilemap.get()));
        w->tilemap->dispose();
    }
    return Qnil;
}
VALUE tilemap_disposed_p(VALUE self) {
    TilemapWrap* w = nullptr;
    TypedData_Get_Struct(self, TilemapWrap, &kTilemapDataType, w);
    return (!w || !w->tilemap || w->tilemap->disposed()) ? Qtrue : Qfalse;
}
VALUE tilemap_update(VALUE self) { check_tilemap(self)->update(); return Qnil; }
VALUE tilemap_viewport(VALUE self) { TilemapWrap* w = nullptr; check_tilemap(self, &w); return w->viewport_val; }
VALUE tilemap_tileset(VALUE self) { TilemapWrap* w = nullptr; check_tilemap(self, &w); return w->tileset_val; }
VALUE tilemap_set_tileset(VALUE self, VALUE v) {
    TilemapWrap* w = nullptr;
    auto* tm = check_tilemap(self, &w);
    tm->set_tileset(get_optional_bitmap(v));
    w->tileset_val = v;
    return v;
}
VALUE tilemap_autotiles(VALUE self) {
    TilemapWrap* w = nullptr;
    check_tilemap(self, &w);
    if (NIL_P(w->autotiles_proxy)) {
        auto* aw = new AutotilesWrap();
        aw->tilemap_val = self;
        w->autotiles_proxy = TypedData_Wrap_Struct(classes().cAutotiles, &kAutotilesDataType, aw);
    }
    return w->autotiles_proxy;
}
VALUE tilemap_map_data(VALUE self) { TilemapWrap* w = nullptr; check_tilemap(self, &w); return w->map_data_val; }
VALUE tilemap_set_map_data(VALUE self, VALUE v) {
    TilemapWrap* w = nullptr;
    auto* tm = check_tilemap(self, &w);
    tm->set_map_data(get_optional_table(v));
    w->map_data_val = v;
    return v;
}
VALUE tilemap_priorities(VALUE self) { TilemapWrap* w = nullptr; check_tilemap(self, &w); return w->priorities_val; }
VALUE tilemap_set_priorities(VALUE self, VALUE v) {
    TilemapWrap* w = nullptr;
    auto* tm = check_tilemap(self, &w);
    tm->set_priorities(get_optional_table(v));
    w->priorities_val = v;
    return v;
}
VALUE tilemap_flash_data(VALUE self) { TilemapWrap* w = nullptr; check_tilemap(self, &w); return w->flash_data_val; }
VALUE tilemap_set_flash_data(VALUE self, VALUE v) {
    TilemapWrap* w = nullptr;
    check_tilemap(self, &w);
    w->flash_data_val = v;
    return v;
}
VALUE tilemap_visible(VALUE self) { return check_tilemap(self)->visible() ? Qtrue : Qfalse; }
VALUE tilemap_set_visible(VALUE self, VALUE v) { check_tilemap(self)->set_visible(rb_to_bool(v)); return v; }
VALUE tilemap_ox(VALUE self) { return INT2NUM(check_tilemap(self)->ox()); }
VALUE tilemap_set_ox(VALUE self, VALUE v) { check_tilemap(self)->set_ox(rb_to_i32(v)); return v; }
VALUE tilemap_oy(VALUE self) { return INT2NUM(check_tilemap(self)->oy()); }
VALUE tilemap_set_oy(VALUE self, VALUE v) { check_tilemap(self)->set_oy(rb_to_i32(v)); return v; }

// ============================================================================
// Window
// ============================================================================

VALUE window_alloc(VALUE klass) {
    return TypedData_Wrap_Struct(klass, &kWindowDataType, new WindowWrap());
}
VALUE window_initialize(int argc, VALUE* argv, VALUE self) {
    if (argc > 1) rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 0..1)", argc);
    WindowWrap* w = nullptr;
    TypedData_Get_Struct(self, WindowWrap, &kWindowDataType, w);
    EngineRuntime* eng = require_engine();
    VALUE vp_val = (argc == 1) ? argv[0] : Qnil;
    rgss::Viewport* vp = get_optional_viewport(vp_val);
    w->viewport_val = vp_val;
    w->window = std::make_unique<rgss::Window>(&eng->graphics_context(), vp);
    track_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->window.get()));
    return self;
}
VALUE window_dispose(VALUE self) {
    WindowWrap* w = nullptr;
    TypedData_Get_Struct(self, WindowWrap, &kWindowDataType, w);
    if (w && w->window) {
        untrack_ptr(g_live_drawables, static_cast<rgss::Drawable*>(w->window.get()));
        w->window->dispose();
    }
    return Qnil;
}
VALUE window_disposed_p(VALUE self) {
    WindowWrap* w = nullptr;
    TypedData_Get_Struct(self, WindowWrap, &kWindowDataType, w);
    return (!w || !w->window || w->window->disposed()) ? Qtrue : Qfalse;
}
VALUE window_update(VALUE self) { check_window(self)->update(); return Qnil; }
VALUE window_viewport(VALUE self) { WindowWrap* w = nullptr; check_window(self, &w); return w->viewport_val; }
VALUE window_windowskin(VALUE self) { WindowWrap* w = nullptr; check_window(self, &w); return w->windowskin_val; }
VALUE window_set_windowskin(VALUE self, VALUE v) {
    WindowWrap* w = nullptr;
    auto* win = check_window(self, &w);
    win->set_windowskin(get_optional_bitmap(v));
    w->windowskin_val = v;
    return v;
}
VALUE window_contents(VALUE self) { WindowWrap* w = nullptr; check_window(self, &w); return w->contents_val; }
VALUE window_set_contents(VALUE self, VALUE v) {
    WindowWrap* w = nullptr;
    auto* win = check_window(self, &w);
    win->set_contents(get_optional_bitmap(v));
    w->contents_val = v;
    return v;
}
VALUE window_stretch(VALUE self) { return check_window(self)->stretch() ? Qtrue : Qfalse; }
VALUE window_set_stretch(VALUE self, VALUE v) { check_window(self)->set_stretch(rb_to_bool(v)); return v; }
VALUE window_cursor_rect(VALUE self) {
    WindowWrap* w = nullptr;
    auto* win = check_window(self, &w);
    if (NIL_P(w->cursor_rect_proxy)) w->cursor_rect_proxy = wrap_rect_proxy(&win->cursor_rect(), self);
    return w->cursor_rect_proxy;
}
VALUE window_set_cursor_rect(VALUE self, VALUE v) { check_window(self)->set_cursor_rect(*get_rect_wrap(v)->get()); return v; }
VALUE window_active(VALUE self) { return check_window(self)->active() ? Qtrue : Qfalse; }
VALUE window_set_active(VALUE self, VALUE v) { check_window(self)->set_active(rb_to_bool(v)); return v; }
VALUE window_visible(VALUE self) { return check_window(self)->visible() ? Qtrue : Qfalse; }
VALUE window_set_visible(VALUE self, VALUE v) { check_window(self)->set_visible(rb_to_bool(v)); return v; }
VALUE window_pause(VALUE self) { return check_window(self)->pause() ? Qtrue : Qfalse; }
VALUE window_set_pause(VALUE self, VALUE v) { check_window(self)->set_pause(rb_to_bool(v)); return v; }
VALUE window_x(VALUE self) { return INT2NUM(check_window(self)->x()); }
VALUE window_set_x(VALUE self, VALUE v) { check_window(self)->set_x(rb_to_i32(v)); return v; }
VALUE window_y(VALUE self) { return INT2NUM(check_window(self)->y()); }
VALUE window_set_y(VALUE self, VALUE v) { check_window(self)->set_y(rb_to_i32(v)); return v; }
VALUE window_width(VALUE self) { return INT2NUM(check_window(self)->width()); }
VALUE window_set_width(VALUE self, VALUE v) { check_window(self)->set_width(rb_to_i32(v)); return v; }
VALUE window_height(VALUE self) { return INT2NUM(check_window(self)->height()); }
VALUE window_set_height(VALUE self, VALUE v) { check_window(self)->set_height(rb_to_i32(v)); return v; }
VALUE window_z(VALUE self) { return INT2NUM(check_window(self)->z()); }
VALUE window_set_z(VALUE self, VALUE v) { check_window(self)->set_z(rb_to_i32(v)); return v; }
VALUE window_ox(VALUE self) { return INT2NUM(check_window(self)->ox()); }
VALUE window_set_ox(VALUE self, VALUE v) { check_window(self)->set_ox(rb_to_i32(v)); return v; }
VALUE window_oy(VALUE self) { return INT2NUM(check_window(self)->oy()); }
VALUE window_set_oy(VALUE self, VALUE v) { check_window(self)->set_oy(rb_to_i32(v)); return v; }
VALUE window_opacity(VALUE self) { return INT2NUM(check_window(self)->opacity()); }
VALUE window_set_opacity(VALUE self, VALUE v) { check_window(self)->set_opacity(rb_to_i32(v)); return v; }
VALUE window_back_opacity(VALUE self) { return INT2NUM(check_window(self)->back_opacity()); }
VALUE window_set_back_opacity(VALUE self, VALUE v) { check_window(self)->set_back_opacity(rb_to_i32(v)); return v; }
VALUE window_contents_opacity(VALUE self) { return INT2NUM(check_window(self)->contents_opacity()); }
VALUE window_set_contents_opacity(VALUE self, VALUE v) { check_window(self)->set_contents_opacity(rb_to_i32(v)); return v; }
VALUE window_openness(VALUE self) { return INT2NUM(check_window(self)->openness()); }
VALUE window_set_openness(VALUE self, VALUE v) { check_window(self)->set_openness(rb_to_i32(v)); return v; }

}  // namespace

void init_scene_bindings() {
    auto& cls = classes();

    // Viewport
    cls.cViewport = rb_define_class("Viewport", rb_cObject);
    pxp_define_alloc_func(cls.cViewport, vp_alloc);
    pxp_define_method(cls.cViewport, "initialize", vp_initialize, -1);
    pxp_define_method(cls.cViewport, "dispose", vp_dispose, 0);
    pxp_define_method(cls.cViewport, "disposed?", vp_disposed_p, 0);
    pxp_define_method(cls.cViewport, "flash", vp_flash, 2);
    pxp_define_method(cls.cViewport, "update", vp_update, 0);
    pxp_define_method(cls.cViewport, "rect", vp_rect, 0);
    pxp_define_method(cls.cViewport, "rect=", vp_set_rect, 1);
    pxp_define_method(cls.cViewport, "visible", vp_visible, 0);
    pxp_define_method(cls.cViewport, "visible=", vp_set_visible, 1);
    pxp_define_method(cls.cViewport, "z", vp_z, 0);
    pxp_define_method(cls.cViewport, "z=", vp_set_z, 1);
    pxp_define_method(cls.cViewport, "ox", vp_ox, 0);
    pxp_define_method(cls.cViewport, "ox=", vp_set_ox, 1);
    pxp_define_method(cls.cViewport, "oy", vp_oy, 0);
    pxp_define_method(cls.cViewport, "oy=", vp_set_oy, 1);
    pxp_define_method(cls.cViewport, "color", vp_color, 0);
    pxp_define_method(cls.cViewport, "color=", vp_set_color, 1);
    pxp_define_method(cls.cViewport, "tone", vp_tone, 0);
    pxp_define_method(cls.cViewport, "tone=", vp_set_tone, 1);

    // Sprite
    cls.cSprite = rb_define_class("Sprite", rb_cObject);
    pxp_define_alloc_func(cls.cSprite, sprite_alloc);
    pxp_define_method(cls.cSprite, "initialize", sprite_initialize, -1);
    pxp_define_method(cls.cSprite, "dispose", sprite_dispose, 0);
    pxp_define_method(cls.cSprite, "disposed?", sprite_disposed_p, 0);
    pxp_define_method(cls.cSprite, "flash", sprite_flash, 2);
    pxp_define_method(cls.cSprite, "update", sprite_update, 0);
    pxp_define_method(cls.cSprite, "width", sprite_width, 0);
    pxp_define_method(cls.cSprite, "height", sprite_height, 0);
    pxp_define_method(cls.cSprite, "viewport", sprite_viewport, 0);
    pxp_define_method(cls.cSprite, "viewport=", sprite_set_viewport, 1);
    pxp_define_method(cls.cSprite, "bitmap", sprite_bitmap, 0);
    pxp_define_method(cls.cSprite, "bitmap=", sprite_set_bitmap, 1);
    pxp_define_method(cls.cSprite, "src_rect", sprite_src_rect, 0);
    pxp_define_method(cls.cSprite, "src_rect=", sprite_set_src_rect, 1);
    pxp_define_method(cls.cSprite, "visible", sprite_visible, 0);
    pxp_define_method(cls.cSprite, "visible=", sprite_set_visible, 1);
    pxp_define_method(cls.cSprite, "x", sprite_x, 0);
    pxp_define_method(cls.cSprite, "x=", sprite_set_x, 1);
    pxp_define_method(cls.cSprite, "y", sprite_y, 0);
    pxp_define_method(cls.cSprite, "y=", sprite_set_y, 1);
    pxp_define_method(cls.cSprite, "z", sprite_z, 0);
    pxp_define_method(cls.cSprite, "z=", sprite_set_z, 1);
    pxp_define_method(cls.cSprite, "ox", sprite_ox, 0);
    pxp_define_method(cls.cSprite, "ox=", sprite_set_ox, 1);
    pxp_define_method(cls.cSprite, "oy", sprite_oy, 0);
    pxp_define_method(cls.cSprite, "oy=", sprite_set_oy, 1);
    pxp_define_method(cls.cSprite, "zoom_x", sprite_zoom_x, 0);
    pxp_define_method(cls.cSprite, "zoom_x=", sprite_set_zoom_x, 1);
    pxp_define_method(cls.cSprite, "zoom_y", sprite_zoom_y, 0);
    pxp_define_method(cls.cSprite, "zoom_y=", sprite_set_zoom_y, 1);
    pxp_define_method(cls.cSprite, "angle", sprite_angle, 0);
    pxp_define_method(cls.cSprite, "angle=", sprite_set_angle, 1);
    pxp_define_method(cls.cSprite, "mirror", sprite_mirror, 0);
    pxp_define_method(cls.cSprite, "mirror=", sprite_set_mirror, 1);
    pxp_define_method(cls.cSprite, "bush_depth", sprite_bush_depth, 0);
    pxp_define_method(cls.cSprite, "bush_depth=", sprite_set_bush_depth, 1);
    pxp_define_method(cls.cSprite, "bush_opacity", sprite_bush_opacity, 0);
    pxp_define_method(cls.cSprite, "bush_opacity=", sprite_set_bush_opacity, 1);
    pxp_define_method(cls.cSprite, "opacity", sprite_opacity, 0);
    pxp_define_method(cls.cSprite, "opacity=", sprite_set_opacity, 1);
    pxp_define_method(cls.cSprite, "blend_type", sprite_blend_type, 0);
    pxp_define_method(cls.cSprite, "blend_type=", sprite_set_blend_type, 1);
    pxp_define_method(cls.cSprite, "color", sprite_color, 0);
    pxp_define_method(cls.cSprite, "color=", sprite_set_color, 1);
    pxp_define_method(cls.cSprite, "tone", sprite_tone, 0);
    pxp_define_method(cls.cSprite, "tone=", sprite_set_tone, 1);
    pxp_define_method(cls.cSprite, "wave_amp", sprite_wave_amp, 0);
    pxp_define_method(cls.cSprite, "wave_amp=", sprite_set_wave_amp, 1);
    pxp_define_method(cls.cSprite, "wave_length", sprite_wave_length, 0);
    pxp_define_method(cls.cSprite, "wave_length=", sprite_set_wave_length, 1);
    pxp_define_method(cls.cSprite, "wave_speed", sprite_wave_speed, 0);
    pxp_define_method(cls.cSprite, "wave_speed=", sprite_set_wave_speed, 1);
    pxp_define_method(cls.cSprite, "wave_phase", sprite_wave_phase, 0);
    pxp_define_method(cls.cSprite, "wave_phase=", sprite_set_wave_phase, 1);
    pxp_define_method(cls.cSprite, "pattern", sprite_pattern, 0);
    pxp_define_method(cls.cSprite, "pattern=", sprite_set_pattern, 1);
    pxp_define_method(cls.cSprite, "pattern_opacity", sprite_pattern_opacity, 0);
    pxp_define_method(cls.cSprite, "pattern_opacity=", sprite_set_pattern_opacity, 1);
    pxp_define_method(cls.cSprite, "pattern_blend_type", sprite_pattern_blend_type, 0);
    pxp_define_method(cls.cSprite, "pattern_blend_type=", sprite_set_pattern_blend_type, 1);
    pxp_define_method(cls.cSprite, "pattern_scroll_x", sprite_pattern_scroll_x, 0);
    pxp_define_method(cls.cSprite, "pattern_scroll_x=", sprite_set_pattern_scroll_x, 1);
    pxp_define_method(cls.cSprite, "pattern_scroll_y", sprite_pattern_scroll_y, 0);
    pxp_define_method(cls.cSprite, "pattern_scroll_y=", sprite_set_pattern_scroll_y, 1);
    pxp_define_method(cls.cSprite, "pattern_zoom_x", sprite_pattern_zoom_x, 0);
    pxp_define_method(cls.cSprite, "pattern_zoom_x=", sprite_set_pattern_zoom_x, 1);
    pxp_define_method(cls.cSprite, "pattern_zoom_y", sprite_pattern_zoom_y, 0);
    pxp_define_method(cls.cSprite, "pattern_zoom_y=", sprite_set_pattern_zoom_y, 1);
    pxp_define_method(cls.cSprite, "pattern_tile", sprite_pattern_tile, 0);
    pxp_define_method(cls.cSprite, "pattern_tile=", sprite_set_pattern_tile, 1);

    // Plane
    cls.cPlane = rb_define_class("Plane", rb_cObject);
    pxp_define_alloc_func(cls.cPlane, plane_alloc);
    pxp_define_method(cls.cPlane, "initialize", plane_initialize, -1);
    pxp_define_method(cls.cPlane, "dispose", plane_dispose, 0);
    pxp_define_method(cls.cPlane, "disposed?", plane_disposed_p, 0);
    pxp_define_method(cls.cPlane, "viewport", plane_viewport, 0);
    pxp_define_method(cls.cPlane, "viewport=", plane_set_viewport, 1);
    pxp_define_method(cls.cPlane, "bitmap", plane_bitmap, 0);
    pxp_define_method(cls.cPlane, "bitmap=", plane_set_bitmap, 1);
    pxp_define_method(cls.cPlane, "z", plane_z, 0);
    pxp_define_method(cls.cPlane, "z=", plane_set_z, 1);
    pxp_define_method(cls.cPlane, "visible", plane_visible, 0);
    pxp_define_method(cls.cPlane, "visible=", plane_set_visible, 1);
    pxp_define_method(cls.cPlane, "ox", plane_ox, 0);
    pxp_define_method(cls.cPlane, "ox=", plane_set_ox, 1);
    pxp_define_method(cls.cPlane, "oy", plane_oy, 0);
    pxp_define_method(cls.cPlane, "oy=", plane_set_oy, 1);
    pxp_define_method(cls.cPlane, "zoom_x", plane_zoom_x, 0);
    pxp_define_method(cls.cPlane, "zoom_x=", plane_set_zoom_x, 1);
    pxp_define_method(cls.cPlane, "zoom_y", plane_zoom_y, 0);
    pxp_define_method(cls.cPlane, "zoom_y=", plane_set_zoom_y, 1);
    pxp_define_method(cls.cPlane, "opacity", plane_opacity, 0);
    pxp_define_method(cls.cPlane, "opacity=", plane_set_opacity, 1);
    pxp_define_method(cls.cPlane, "blend_type", plane_blend_type, 0);
    pxp_define_method(cls.cPlane, "blend_type=", plane_set_blend_type, 1);
    pxp_define_method(cls.cPlane, "color", plane_color, 0);
    pxp_define_method(cls.cPlane, "color=", plane_set_color, 1);
    pxp_define_method(cls.cPlane, "tone", plane_tone, 0);
    pxp_define_method(cls.cPlane, "tone=", plane_set_tone, 1);

    // Tilemap & Autotiles proxy
    cls.cAutotiles = rb_define_class_under(cls.mPocketXP, "TilemapAutotiles", rb_cObject);
    rb_undef_alloc_func(cls.cAutotiles);
    pxp_define_method(cls.cAutotiles, "[]", autotiles_aref, 1);
    pxp_define_method(cls.cAutotiles, "[]=", autotiles_aset, 2);
    pxp_define_method(cls.cAutotiles, "size", autotiles_size, 0);
    pxp_define_method(cls.cAutotiles, "length", autotiles_size, 0);

    cls.cTilemap = rb_define_class("Tilemap", rb_cObject);
    pxp_define_alloc_func(cls.cTilemap, tilemap_alloc);
    pxp_define_method(cls.cTilemap, "initialize", tilemap_initialize, -1);
    pxp_define_method(cls.cTilemap, "dispose", tilemap_dispose, 0);
    pxp_define_method(cls.cTilemap, "disposed?", tilemap_disposed_p, 0);
    pxp_define_method(cls.cTilemap, "update", tilemap_update, 0);
    pxp_define_method(cls.cTilemap, "viewport", tilemap_viewport, 0);
    pxp_define_method(cls.cTilemap, "tileset", tilemap_tileset, 0);
    pxp_define_method(cls.cTilemap, "tileset=", tilemap_set_tileset, 1);
    pxp_define_method(cls.cTilemap, "autotiles", tilemap_autotiles, 0);
    pxp_define_method(cls.cTilemap, "map_data", tilemap_map_data, 0);
    pxp_define_method(cls.cTilemap, "map_data=", tilemap_set_map_data, 1);
    pxp_define_method(cls.cTilemap, "priorities", tilemap_priorities, 0);
    pxp_define_method(cls.cTilemap, "priorities=", tilemap_set_priorities, 1);
    pxp_define_method(cls.cTilemap, "flash_data", tilemap_flash_data, 0);
    pxp_define_method(cls.cTilemap, "flash_data=", tilemap_set_flash_data, 1);
    pxp_define_method(cls.cTilemap, "visible", tilemap_visible, 0);
    pxp_define_method(cls.cTilemap, "visible=", tilemap_set_visible, 1);
    pxp_define_method(cls.cTilemap, "ox", tilemap_ox, 0);
    pxp_define_method(cls.cTilemap, "ox=", tilemap_set_ox, 1);
    pxp_define_method(cls.cTilemap, "oy", tilemap_oy, 0);
    pxp_define_method(cls.cTilemap, "oy=", tilemap_set_oy, 1);

    // Window
    cls.cWindow = rb_define_class("Window", rb_cObject);
    pxp_define_alloc_func(cls.cWindow, window_alloc);
    pxp_define_method(cls.cWindow, "initialize", window_initialize, -1);
    pxp_define_method(cls.cWindow, "dispose", window_dispose, 0);
    pxp_define_method(cls.cWindow, "disposed?", window_disposed_p, 0);
    pxp_define_method(cls.cWindow, "update", window_update, 0);
    pxp_define_method(cls.cWindow, "viewport", window_viewport, 0);
    pxp_define_method(cls.cWindow, "windowskin", window_windowskin, 0);
    pxp_define_method(cls.cWindow, "windowskin=", window_set_windowskin, 1);
    pxp_define_method(cls.cWindow, "contents", window_contents, 0);
    pxp_define_method(cls.cWindow, "contents=", window_set_contents, 1);
    pxp_define_method(cls.cWindow, "stretch", window_stretch, 0);
    pxp_define_method(cls.cWindow, "stretch=", window_set_stretch, 1);
    pxp_define_method(cls.cWindow, "cursor_rect", window_cursor_rect, 0);
    pxp_define_method(cls.cWindow, "cursor_rect=", window_set_cursor_rect, 1);
    pxp_define_method(cls.cWindow, "active", window_active, 0);
    pxp_define_method(cls.cWindow, "active=", window_set_active, 1);
    pxp_define_method(cls.cWindow, "visible", window_visible, 0);
    pxp_define_method(cls.cWindow, "visible=", window_set_visible, 1);
    pxp_define_method(cls.cWindow, "pause", window_pause, 0);
    pxp_define_method(cls.cWindow, "pause=", window_set_pause, 1);
    pxp_define_method(cls.cWindow, "x", window_x, 0);
    pxp_define_method(cls.cWindow, "x=", window_set_x, 1);
    pxp_define_method(cls.cWindow, "y", window_y, 0);
    pxp_define_method(cls.cWindow, "y=", window_set_y, 1);
    pxp_define_method(cls.cWindow, "width", window_width, 0);
    pxp_define_method(cls.cWindow, "width=", window_set_width, 1);
    pxp_define_method(cls.cWindow, "height", window_height, 0);
    pxp_define_method(cls.cWindow, "height=", window_set_height, 1);
    pxp_define_method(cls.cWindow, "z", window_z, 0);
    pxp_define_method(cls.cWindow, "z=", window_set_z, 1);
    pxp_define_method(cls.cWindow, "ox", window_ox, 0);
    pxp_define_method(cls.cWindow, "ox=", window_set_ox, 1);
    pxp_define_method(cls.cWindow, "oy", window_oy, 0);
    pxp_define_method(cls.cWindow, "oy=", window_set_oy, 1);
    pxp_define_method(cls.cWindow, "opacity", window_opacity, 0);
    pxp_define_method(cls.cWindow, "opacity=", window_set_opacity, 1);
    pxp_define_method(cls.cWindow, "back_opacity", window_back_opacity, 0);
    pxp_define_method(cls.cWindow, "back_opacity=", window_set_back_opacity, 1);
    pxp_define_method(cls.cWindow, "contents_opacity", window_contents_opacity, 0);
    pxp_define_method(cls.cWindow, "contents_opacity=", window_set_contents_opacity, 1);
    pxp_define_method(cls.cWindow, "openness", window_openness, 0);
    pxp_define_method(cls.cWindow, "openness=", window_set_openness, 1);
}

}  // namespace pocketxp::ruby::detail
