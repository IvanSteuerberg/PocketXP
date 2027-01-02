// SPDX-License-Identifier: MIT
#pragma once

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wcpp"
#endif

#include <ruby.h>
#include <ruby/encoding.h>

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

// ruby/subst.h and ruby/internal/memory.h redirect snprintf/vsnprintf/memcpy/memmove,
// which breaks qualified std::snprintf / std::memcpy calls in C++17.
#ifdef snprintf
#undef snprintf
#endif
#ifdef vsnprintf
#undef vsnprintf
#endif
#ifdef memcpy
#undef memcpy
#endif
#ifdef memmove
#undef memmove
#endif

#include <cstdint>
#include <string>
#include <vector>

#include "pocketxp/ruby/engine.hpp"

namespace pocketxp::ruby::detail {

struct RubyClasses {
    VALUE cTable = Qnil;
    VALUE cColor = Qnil;
    VALUE cTone = Qnil;
    VALUE cRect = Qnil;
    VALUE cFont = Qnil;
    VALUE cBitmap = Qnil;
    VALUE cViewport = Qnil;
    VALUE cSprite = Qnil;
    VALUE cPlane = Qnil;
    VALUE cTilemap = Qnil;
    VALUE cAutotiles = Qnil;
    VALUE cWindow = Qnil;
    VALUE mGraphics = Qnil;
    VALUE mAudio = Qnil;
    VALUE mInput = Qnil;
    VALUE mSystem = Qnil;
    VALUE cWin32API = Qnil;
    VALUE eRGSSError = Qnil;
    VALUE eRGSSReset = Qnil;
    VALUE eMaxFrames = Qnil;
    VALUE mPocketXP = Qnil;
    VALUE mPxpVfs = Qnil;
    VALUE hSystemConfig = Qnil;
};

RubyClasses& classes() noexcept;
EngineRuntime* active_engine() noexcept;
EngineRuntime* require_engine();
void set_active_engine(EngineRuntime* engine) noexcept;
void retag_valid_utf8_strings(VALUE val);

// --- Value wrappers (standalone or live proxy pinned to owner VALUE) --------

struct TableWrap {
    rgss::Table owned;
    rgss::Table* ptr = nullptr;
    VALUE owner = Qnil;

    rgss::Table* get() noexcept { return ptr ? ptr : &owned; }
    const rgss::Table* get() const noexcept { return ptr ? ptr : &owned; }
};

struct ColorWrap {
    rgss::Color owned;
    rgss::Color* ptr = nullptr;
    VALUE owner = Qnil;

    rgss::Color* get() noexcept { return ptr ? ptr : &owned; }
    const rgss::Color* get() const noexcept { return ptr ? ptr : &owned; }
};

struct ToneWrap {
    rgss::Tone owned;
    rgss::Tone* ptr = nullptr;
    VALUE owner = Qnil;

    rgss::Tone* get() noexcept { return ptr ? ptr : &owned; }
    const rgss::Tone* get() const noexcept { return ptr ? ptr : &owned; }
};

struct RectWrap {
    rgss::Rect owned;
    rgss::Rect* ptr = nullptr;
    VALUE owner = Qnil;

    rgss::Rect* get() noexcept { return ptr ? ptr : &owned; }
    const rgss::Rect* get() const noexcept { return ptr ? ptr : &owned; }
};

struct FontWrap {
    rgss::Font owned;
    rgss::Font* ptr = nullptr;
    VALUE owner = Qnil;
    VALUE color_proxy = Qnil;
    VALUE out_color_proxy = Qnil;

    rgss::Font* get() noexcept { return ptr ? ptr : &owned; }
    const rgss::Font* get() const noexcept { return ptr ? ptr : &owned; }
};

struct BitmapWrap {
    std::unique_ptr<rgss::Bitmap> bmp;
    VALUE font_proxy = Qnil;
};

// TypedData descriptors (defined in bindings_values.cpp / bindings_bitmap.cpp).
extern const rb_data_type_t kTableDataType;
extern const rb_data_type_t kColorDataType;
extern const rb_data_type_t kToneDataType;
extern const rb_data_type_t kRectDataType;
extern const rb_data_type_t kFontDataType;
extern const rb_data_type_t kBitmapDataType;
extern const rb_data_type_t kViewportDataType;

// Wrapping helpers.
VALUE wrap_table(const rgss::Table& t);
VALUE wrap_color(const rgss::Color& c);
VALUE wrap_color_proxy(rgss::Color* ptr, VALUE owner);
VALUE wrap_tone(const rgss::Tone& t);
VALUE wrap_tone_proxy(rgss::Tone* ptr, VALUE owner);
VALUE wrap_rect(const rgss::Rect& r);
VALUE wrap_rect_proxy(rgss::Rect* ptr, VALUE owner);
VALUE wrap_font(const rgss::Font& f);
VALUE wrap_font_proxy(rgss::Font* ptr, VALUE owner);
VALUE wrap_bitmap(std::unique_ptr<rgss::Bitmap> bmp);

// Safe extractors (raise TypeError on mismatch).
TableWrap* get_table_wrap(VALUE obj);
ColorWrap* get_color_wrap(VALUE obj);
ToneWrap* get_tone_wrap(VALUE obj);
RectWrap* get_rect_wrap(VALUE obj);
FontWrap* get_font_wrap(VALUE obj);
BitmapWrap* get_bitmap_wrap(VALUE obj);
rgss::Bitmap* check_bitmap_not_disposed(VALUE obj);
rgss::Viewport* get_optional_viewport(VALUE obj);

// Value conversion helpers.
std::string rb_value_to_utf8_string(VALUE v);
std::string rb_value_to_bytes(VALUE v);
VALUE load_rgss_marshal(VALUE source);
bool rb_to_bool(VALUE v) noexcept;
double rb_to_double(VALUE v);
std::int32_t rb_to_i32(VALUE v);
VALUE json_to_rb_value(const config::JsonValue& v);
void populate_system_config_hash(VALUE hash, const config::MkxpConfig& cfg);

// Checks if `obj` is a Bitmap / Table / etc. and validates not disposed.
[[noreturn]] void raise_disposed(const char* class_name);

// Resolves a logical VFS path, falling back to an extensionless packed
// TEX_PICA or AUD_ADPCM entry when given an image or audio extension.
std::string resolve_vfs_packed_alias(EngineRuntime& eng, const std::string& path);

// Defines all bindings (called idempotently during bind_engine).
void init_value_bindings();
void init_bitmap_bindings();
void init_scene_bindings();
void init_module_bindings();

// Refreshes per-engine Ruby globals/constants (CFG, System::CONFIG).
void refresh_engine_globals(EngineRuntime* engine);

// Detaches all live scene drawables/viewports bound to `ctx` so C++ destruction is safe.
void detach_all_scene_objects_for_context(rgss::GraphicsContext* ctx);

// Clears cached Win32API/graphics module transient Ruby state on engine rebind.
void reset_module_bindings_state();

// Notes that advance_frame() already polled input for the current frame so an
// immediate Ruby Input.update preserves trigger?/release? edges.
void mark_input_auto_updated() noexcept;

// Safe RAII GC pause guard for large boot Marshal.load and Scripts.rxdata batches.
// Restores exact prior GC state on scope exit (or explicit restore() before rb_jump_tag).
class GcPauseGuard {
public:
    explicit GcPauseGuard(bool enable = true) noexcept;
    ~GcPauseGuard();

    GcPauseGuard(const GcPauseGuard&) = delete;
    GcPauseGuard& operator=(const GcPauseGuard&) = delete;

    void restore() noexcept;
    bool paused() const noexcept { return should_reenable_; }

private:
    bool should_reenable_ = false;
};

// Ruby 3.1 cxxanyargs.hpp requires compile-time arity literals and enforces exact signatures.
#define pxp_define_method(klass, name, fn, argc) rb_define_method((klass), (name), (fn), argc)
#define pxp_define_singleton_method(obj, name, fn, argc) rb_define_singleton_method((obj), (name), (fn), argc)
#define pxp_define_module_function(mod, name, fn, argc) rb_define_module_function((mod), (name), (fn), argc)
#define pxp_define_global_function(name, fn, argc) rb_define_global_function((name), (fn), argc)
#define pxp_define_alloc_func(klass, fn) rb_define_alloc_func((klass), (fn))

}  // namespace pocketxp::ruby::detail
