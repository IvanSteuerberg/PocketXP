// SPDX-License-Identifier: MIT
#include "ruby_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "pocketxp/input/input_manager.hpp"
#include "pocketxp/version.hpp"

#ifndef POCKETXP_VERSION_STRING
#define POCKETXP_VERSION_STRING "0.1.0"
#endif

namespace pocketxp::ruby::detail {
namespace {

std::unique_ptr<rgss::Bitmap> g_transition_mask;
bool g_input_auto_updated = false;
bool g_explicit_resize_screen = false;
bool g_ruby_screen_sync_done = false;

struct GfxDimCallArg {
    ID method_id;
};

VALUE call_gfx_dim(VALUE arg) {
    const auto* call = reinterpret_cast<const GfxDimCallArg*>(arg);
    return rb_funcall(classes().mGraphics, call->method_id, 0);
}

// Legacy RGSS1 resize shims often override Graphics.width / Graphics.height in
// Ruby without invoking the native Graphics.resize_screen (for instance when
// guarded by Ruby 1.8 checks). Sync the backing framebuffer once on first use
// so the logical game canvas fills the output without a black border.
void sync_screen_size_from_ruby(EngineRuntime& eng) {
    if (g_explicit_resize_screen || g_ruby_screen_sync_done || NIL_P(classes().mGraphics)) {
        return;
    }
    g_ruby_screen_sync_done = true;

    int state_w = 0;
    GfxDimCallArg call_w{rb_intern("width")};
    const VALUE rw = rb_protect(call_gfx_dim, reinterpret_cast<VALUE>(&call_w), &state_w);
    if (state_w != 0) {
        rb_set_errinfo(Qnil);
        return;
    }
    int state_h = 0;
    GfxDimCallArg call_h{rb_intern("height")};
    const VALUE rh = rb_protect(call_gfx_dim, reinterpret_cast<VALUE>(&call_h), &state_h);
    if (state_h != 0) {
        rb_set_errinfo(Qnil);
        return;
    }
    if (!RB_INTEGER_TYPE_P(rw) || !RB_INTEGER_TYPE_P(rh)) {
        return;
    }
    const std::int32_t w = rb_to_i32(rw);
    const std::int32_t h = rb_to_i32(rh);
    if (w < 64 || w > 4096 || h < 64 || h > 4096) {
        return;
    }
    const std::uint32_t uw = static_cast<std::uint32_t>(w);
    const std::uint32_t uh = static_cast<std::uint32_t>(h);
    if (uw != eng.graphics_context().width() || uh != eng.graphics_context().height()) {
        eng.graphics_context().resize_screen(uw, uh);
        eng.input_backend().set_virtual_resolution(uw, uh);
        eng.win32_dispatcher().host().screen_width = uw;
        eng.win32_dispatcher().host().screen_height = uh;
    }
}

std::string upper_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return s;
}

// Resolves an RGSS1 button integer, symbol, or string into a Button and/or VK code.
struct ResolvedKey {
    bool has_button = false;
    pal::Button button = pal::Button::C;
    std::uint32_t vk = 0;
};

bool is_rgss_button_code(std::int32_t code, pal::Button& out) noexcept {
    switch (code) {
        case 2: out = pal::Button::Down; return true;
        case 4: out = pal::Button::Left; return true;
        case 6: out = pal::Button::Right; return true;
        case 8: out = pal::Button::Up; return true;
        case 11: out = pal::Button::A; return true;
        case 12: out = pal::Button::B; return true;
        case 13: out = pal::Button::C; return true;
        case 14: out = pal::Button::X; return true;
        case 15: out = pal::Button::Y; return true;
        case 16: out = pal::Button::Z; return true;
        case 17: out = pal::Button::L; return true;
        case 18: out = pal::Button::R; return true;
        case 21: out = pal::Button::Shift; return true;
        case 22: out = pal::Button::Ctrl; return true;
        case 23: out = pal::Button::Alt; return true;
        case 25: out = pal::Button::F5; return true;
        case 26: out = pal::Button::F6; return true;
        case 27: out = pal::Button::F7; return true;
        case 28: out = pal::Button::F8; return true;
        case 29: out = pal::Button::F9; return true;
        default: return false;
    }
}

ResolvedKey resolve_key(VALUE v, bool prefer_vk) {
    ResolvedKey out;
    if (FIXNUM_P(v) || RB_INTEGER_TYPE_P(v)) {
        const std::int32_t code = rb_to_i32(v);
        if (!prefer_vk && is_rgss_button_code(code, out.button)) {
            out.has_button = true;
            out.vk = input::button_to_default_vk(out.button);
        } else if (!prefer_vk && code == 38) {
            out.vk = input::vk::LButton;
        } else if (!prefer_vk && code == 39) {
            out.vk = input::vk::MButton;
        } else if (!prefer_vk && code == 40) {
            out.vk = input::vk::RButton;
        } else {
            out.vk = static_cast<std::uint32_t>(code);
        }
        return out;
    }

    const std::string sym = upper_ascii(rb_value_to_utf8_string(v));
    if (sym == "DOWN") { out.has_button = true; out.button = pal::Button::Down; out.vk = input::vk::Down; }
    else if (sym == "LEFT") { out.has_button = true; out.button = pal::Button::Left; out.vk = input::vk::Left; }
    else if (sym == "RIGHT") { out.has_button = true; out.button = pal::Button::Right; out.vk = input::vk::Right; }
    else if (sym == "UP") { out.has_button = true; out.button = pal::Button::Up; out.vk = input::vk::Up; }
    else if (sym == "A") { out.has_button = true; out.button = pal::Button::A; out.vk = input::button_to_default_vk(pal::Button::A); }
    else if (sym == "B" || sym == "BACK" || sym == "CANCEL") { out.has_button = true; out.button = pal::Button::B; out.vk = input::button_to_default_vk(pal::Button::B); }
    else if (sym == "C" || sym == "ACTION" || sym == "USE") { out.has_button = true; out.button = pal::Button::C; out.vk = input::button_to_default_vk(pal::Button::C); }
    else if (sym == "X" || sym == "AUX1") { out.has_button = true; out.button = pal::Button::X; out.vk = input::button_to_default_vk(pal::Button::X); }
    else if (sym == "Y" || sym == "AUX2") { out.has_button = true; out.button = pal::Button::Y; out.vk = input::button_to_default_vk(pal::Button::Y); }
    else if (sym == "Z") { out.has_button = true; out.button = pal::Button::Z; out.vk = input::button_to_default_vk(pal::Button::Z); }
    else if (sym == "L") { out.has_button = true; out.button = pal::Button::L; out.vk = input::button_to_default_vk(pal::Button::L); }
    else if (sym == "R") { out.has_button = true; out.button = pal::Button::R; out.vk = input::button_to_default_vk(pal::Button::R); }
    else if (sym == "SHIFT") { out.has_button = true; out.button = pal::Button::Shift; out.vk = input::vk::Shift; }
    else if (sym == "CTRL" || sym == "CONTROL") { out.has_button = true; out.button = pal::Button::Ctrl; out.vk = input::vk::Control; }
    else if (sym == "ALT") { out.has_button = true; out.button = pal::Button::Alt; out.vk = input::vk::Menu; }
    else if (sym == "F5") { out.has_button = true; out.button = pal::Button::F5; out.vk = input::vk::F5; }
    else if (sym == "F6") { out.has_button = true; out.button = pal::Button::F6; out.vk = input::vk::F6; }
    else if (sym == "F7") { out.has_button = true; out.button = pal::Button::F7; out.vk = input::vk::F7; }
    else if (sym == "F8") { out.has_button = true; out.button = pal::Button::F8; out.vk = input::vk::F8; }
    else if (sym == "F9") { out.has_button = true; out.button = pal::Button::F9; out.vk = input::vk::F9; }
    else if (sym == "MOUSELEFT" || sym == "LBUTTON" || sym == "LEFTMOUSE") { out.vk = input::vk::LButton; }
    else if (sym == "MOUSERIGHT" || sym == "RBUTTON" || sym == "RIGHTMOUSE") { out.vk = input::vk::RButton; }
    else if (sym == "MOUSEMIDDLE" || sym == "MBUTTON") { out.vk = input::vk::MButton; }
    else {
        out.vk = input::symbol_to_vk(sym);
    }
    return out;
}

// ============================================================================
// Graphics module
// ============================================================================

VALUE gfx_width(VALUE) { return INT2NUM(static_cast<int>(require_engine()->graphics_context().width())); }
VALUE gfx_height(VALUE) { return INT2NUM(static_cast<int>(require_engine()->graphics_context().height())); }

VALUE gfx_update(VALUE) {
    EngineRuntime* eng = require_engine();
    sync_screen_size_from_ruby(*eng);
    if (!eng->advance_frame()) {
        rb_raise(classes().eMaxFrames, "max frames reached");
    }
    return Qnil;
}

VALUE gfx_freeze(VALUE) {
    EngineRuntime* eng = require_engine();
    sync_screen_size_from_ruby(*eng);
    eng->graphics_context().freeze();
    return Qnil;
}

VALUE gfx_transition(int argc, VALUE* argv, VALUE) {
    EngineRuntime* eng = require_engine();
    sync_screen_size_from_ruby(*eng);
    std::uint32_t duration = 8;
    std::string filename;
    std::uint32_t vague = 40;
    if (argc >= 1 && !NIL_P(argv[0])) duration = static_cast<std::uint32_t>(std::max<std::int32_t>(0, rb_to_i32(argv[0])));
    if (argc >= 2 && !NIL_P(argv[1])) filename = rb_value_to_utf8_string(argv[1]);
    if (argc >= 3 && !NIL_P(argv[2])) vague = static_cast<std::uint32_t>(std::max<std::int32_t>(1, rb_to_i32(argv[2])));

    g_transition_mask.reset();
    if (!filename.empty()) {
        g_transition_mask = eng->resolve_bitmap(filename);
    }
    eng->graphics_context().transition(duration, g_transition_mask.get(), vague);
    for (std::uint32_t i = 0; i < duration; ++i) {
        if (!eng->advance_frame()) {
            g_transition_mask.reset();
            rb_raise(classes().eMaxFrames, "max frames reached");
        }
    }
    g_transition_mask.reset();
    return Qnil;
}

VALUE gfx_snap_to_bitmap(VALUE) {
    EngineRuntime* eng = require_engine();
    sync_screen_size_from_ruby(*eng);
    auto bmp = eng->graphics_context().snap_to_bitmap();
    if (!bmp) {
        rb_raise(classes().eRGSSError, "snap_to_bitmap failed");
    }
    return wrap_bitmap(std::move(bmp));
}

VALUE gfx_resize_screen(VALUE, VALUE w, VALUE h) {
    EngineRuntime* eng = require_engine();
    g_explicit_resize_screen = true;
    g_ruby_screen_sync_done = true;
    const std::uint32_t nw = static_cast<std::uint32_t>(std::max<std::int32_t>(1, rb_to_i32(w)));
    const std::uint32_t nh = static_cast<std::uint32_t>(std::max<std::int32_t>(1, rb_to_i32(h)));
    eng->graphics_context().resize_screen(nw, nh);
    eng->input_backend().set_virtual_resolution(nw, nh);
    eng->win32_dispatcher().host().screen_width = nw;
    eng->win32_dispatcher().host().screen_height = nh;
    return Qnil;
}

VALUE gfx_frame_rate(VALUE) { return INT2NUM(static_cast<int>(require_engine()->graphics_context().frame_rate())); }
VALUE gfx_set_frame_rate(VALUE, VALUE v) {
    require_engine()->graphics_context().set_frame_rate(static_cast<std::uint32_t>(std::max<std::int32_t>(10, rb_to_i32(v))));
    return v;
}
VALUE gfx_frame_count(VALUE) { return ULL2NUM(require_engine()->graphics_context().frame_count()); }
VALUE gfx_set_frame_count(VALUE, VALUE v) {
    require_engine()->graphics_context().set_frame_count(static_cast<std::uint64_t>(std::max<long long>(0, NUM2LL(v))));
    return v;
}
VALUE gfx_frame_reset(VALUE) { require_engine()->graphics_context().frame_reset(); return Qnil; }
VALUE gfx_delta(VALUE) { return DBL2NUM(require_engine()->graphics_context().delta()); }
VALUE gfx_average_frame_rate(VALUE) { return DBL2NUM(require_engine()->graphics_context().average_frame_rate()); }
VALUE gfx_fullscreen(VALUE) { return require_engine()->fullscreen() ? Qtrue : Qfalse; }
VALUE gfx_set_fullscreen(VALUE, VALUE v) { require_engine()->set_fullscreen(rb_to_bool(v)); return v; }
VALUE gfx_show_cursor(VALUE) { return require_engine()->show_cursor() ? Qtrue : Qfalse; }
VALUE gfx_set_show_cursor(VALUE, VALUE v) { require_engine()->set_show_cursor(rb_to_bool(v)); return v; }
VALUE gfx_scale(VALUE) { return DBL2NUM(require_engine()->scale()); }
VALUE gfx_set_scale(VALUE, VALUE v) { require_engine()->set_scale(rb_to_double(v)); return v; }
VALUE gfx_center(VALUE) { return Qnil; }
VALUE gfx_screenshot(VALUE, VALUE path) {
    const std::string p = rb_value_to_utf8_string(path);
    std::string err;
    if (!require_engine()->save_screenshot(p, &err)) {
        rb_raise(rb_eRuntimeError, "screenshot failed: %s", err.c_str());
    }
    return Qtrue;
}
VALUE gfx_play_movie(int argc, VALUE* argv, VALUE) {
    (void)argc;
    (void)argv;
    if (EngineRuntime* eng = active_engine()) {
        eng->log_warning_once("graphics.play_movie", "Graphics.play_movie is not supported; ignoring");
    }
    return Qnil;
}
VALUE gfx_wait(VALUE, VALUE duration) {
    EngineRuntime* eng = require_engine();
    const std::int32_t frames = std::max<std::int32_t>(0, rb_to_i32(duration));
    for (std::int32_t i = 0; i < frames; ++i) {
        if (!eng->advance_frame()) {
            rb_raise(classes().eMaxFrames, "max frames reached");
        }
    }
    return Qnil;
}

// ============================================================================
// Audio module
// ============================================================================

VALUE audio_play_impl(pal::AudioTrackKind track, int argc, VALUE* argv) {
    if (argc < 1 || argc > 5) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1..5)", argc);
    }
    const std::string file = rb_value_to_utf8_string(argv[0]);
    const int vol = (argc >= 2 && !NIL_P(argv[1])) ? rb_to_i32(argv[1]) : 100;
    const int pitch = (argc >= 3 && !NIL_P(argv[2])) ? rb_to_i32(argv[2]) : 100;
    const std::int64_t pos = (argc >= 4 && !NIL_P(argv[3])) ? static_cast<std::int64_t>(NUM2LL(argv[3])) : 0;
    // Optional 5th arg (extended RGSS1 runtime API track index) is accepted cleanly.
    require_engine()->play_audio(track, file, vol, pitch, pos);
    return Qnil;
}

VALUE audio_bgm_play(int argc, VALUE* argv, VALUE) { return audio_play_impl(pal::AudioTrackKind::BGM, argc, argv); }
VALUE audio_bgm_stop(int argc, VALUE* argv, VALUE) {
    (void)argc; (void)argv;
    require_engine()->stop_audio(pal::AudioTrackKind::BGM);
    return Qnil;
}
VALUE audio_bgm_fade(int argc, VALUE* argv, VALUE) {
    if (argc < 1 || argc > 2) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1..2)", argc);
    }
    require_engine()->fade_audio(pal::AudioTrackKind::BGM, static_cast<std::uint32_t>(std::max<std::int32_t>(0, rb_to_i32(argv[0]))));
    return Qnil;
}
VALUE audio_bgm_pos(int argc, VALUE* argv, VALUE) {
    (void)argc; (void)argv;
    return LL2NUM(require_engine()->audio_pos_ms(pal::AudioTrackKind::BGM));
}

VALUE audio_bgs_play(int argc, VALUE* argv, VALUE) { return audio_play_impl(pal::AudioTrackKind::BGS, argc, argv); }
VALUE audio_bgs_stop(VALUE) { require_engine()->stop_audio(pal::AudioTrackKind::BGS); return Qnil; }
VALUE audio_bgs_fade(VALUE, VALUE ms) {
    require_engine()->fade_audio(pal::AudioTrackKind::BGS, static_cast<std::uint32_t>(std::max<std::int32_t>(0, rb_to_i32(ms))));
    return Qnil;
}
VALUE audio_bgs_pos(VALUE) { return LL2NUM(require_engine()->audio_pos_ms(pal::AudioTrackKind::BGS)); }

VALUE audio_me_play(int argc, VALUE* argv, VALUE) { return audio_play_impl(pal::AudioTrackKind::ME, argc, argv); }
VALUE audio_me_stop(VALUE) { require_engine()->stop_audio(pal::AudioTrackKind::ME); return Qnil; }
VALUE audio_me_fade(VALUE, VALUE ms) {
    require_engine()->fade_audio(pal::AudioTrackKind::ME, static_cast<std::uint32_t>(std::max<std::int32_t>(0, rb_to_i32(ms))));
    return Qnil;
}

VALUE audio_se_play(int argc, VALUE* argv, VALUE) { return audio_play_impl(pal::AudioTrackKind::SE, argc, argv); }
VALUE audio_se_stop(VALUE) { require_engine()->stop_audio(pal::AudioTrackKind::SE); return Qnil; }
VALUE audio_reset(VALUE) { require_engine()->reset_audio(); return Qnil; }

// ============================================================================
// Input module
// ============================================================================

VALUE input_update(VALUE) {
    if (g_input_auto_updated) {
        g_input_auto_updated = false;
        return Qnil;
    }
    require_engine()->input_backend().update();
    return Qnil;
}

VALUE input_press_p(VALUE, VALUE key) {
    auto& in = require_engine()->input_backend();
    const ResolvedKey rk = resolve_key(key, false);
    const bool hit = (rk.has_button && in.press(rk.button)) || (rk.vk != 0 && in.pressex(rk.vk));
    return hit ? Qtrue : Qfalse;
}
VALUE input_trigger_p(VALUE, VALUE key) {
    auto& in = require_engine()->input_backend();
    const ResolvedKey rk = resolve_key(key, false);
    const bool hit = (rk.has_button && in.trigger(rk.button)) || (rk.vk != 0 && in.triggerex(rk.vk));
    return hit ? Qtrue : Qfalse;
}
VALUE input_repeat_p(VALUE, VALUE key) {
    auto& in = require_engine()->input_backend();
    const ResolvedKey rk = resolve_key(key, false);
    const bool hit = (rk.has_button && in.repeat(rk.button)) || (rk.vk != 0 && in.repeatex(rk.vk));
    return hit ? Qtrue : Qfalse;
}
VALUE input_release_p(VALUE, VALUE key) {
    auto& in = require_engine()->input_backend();
    const ResolvedKey rk = resolve_key(key, false);
    const bool hit = (rk.has_button && in.release(rk.button)) || (rk.vk != 0 && in.releaseex(rk.vk));
    return hit ? Qtrue : Qfalse;
}
VALUE input_pressex_p(VALUE, VALUE key) {
    const ResolvedKey rk = resolve_key(key, true);
    return (rk.vk != 0 && require_engine()->input_backend().pressex(rk.vk)) ? Qtrue : Qfalse;
}
VALUE input_triggerex_p(VALUE, VALUE key) {
    const ResolvedKey rk = resolve_key(key, true);
    return (rk.vk != 0 && require_engine()->input_backend().triggerex(rk.vk)) ? Qtrue : Qfalse;
}
VALUE input_repeatex_p(VALUE, VALUE key) {
    const ResolvedKey rk = resolve_key(key, true);
    return (rk.vk != 0 && require_engine()->input_backend().repeatex(rk.vk)) ? Qtrue : Qfalse;
}
VALUE input_releaseex_p(VALUE, VALUE key) {
    const ResolvedKey rk = resolve_key(key, true);
    return (rk.vk != 0 && require_engine()->input_backend().releaseex(rk.vk)) ? Qtrue : Qfalse;
}
VALUE input_time_p(VALUE, VALUE key) {
    const ResolvedKey rk = resolve_key(key, false);
    return DBL2NUM(static_cast<double>(require_engine()->input_backend().time_us(rk.vk)) / 1e6);
}
VALUE input_timeex_p(VALUE, VALUE key) {
    const ResolvedKey rk = resolve_key(key, true);
    return DBL2NUM(static_cast<double>(require_engine()->input_backend().time_us(rk.vk)) / 1e6);
}
VALUE input_dir4(VALUE) { return INT2NUM(require_engine()->input_backend().dir4()); }
VALUE input_dir8(VALUE) { return INT2NUM(require_engine()->input_backend().dir8()); }
VALUE input_mouse_x(VALUE) { return INT2NUM(require_engine()->input_backend().pointer().x); }
VALUE input_mouse_y(VALUE) { return INT2NUM(require_engine()->input_backend().pointer().y); }
VALUE input_scroll_v(VALUE) { return INT2NUM(require_engine()->input_backend().pointer().scroll_v); }
VALUE input_mouse_in_window(VALUE) { return require_engine()->input_backend().pointer().in_window ? Qtrue : Qfalse; }
VALUE input_text_input(VALUE) { return require_engine()->text_input_enabled() ? Qtrue : Qfalse; }
VALUE input_set_text_input(VALUE, VALUE v) {
    require_engine()->set_text_input_enabled(rb_to_bool(v));
    return v;
}
VALUE input_gets(VALUE) {
    EngineRuntime* eng = require_engine();
    std::string text = eng->pop_text_input();
    if (text.empty()) {
        eng->input_backend().request_text_input("Input", "", 256, text);
    }
    VALUE s = rb_str_new(text.data(), static_cast<long>(text.size()));
    rb_enc_associate(s, rb_utf8_encoding());
    return s;
}
VALUE input_clipboard(VALUE) {
    const std::string& clip = require_engine()->clipboard();
    VALUE s = rb_str_new(clip.data(), static_cast<long>(clip.size()));
    rb_enc_associate(s, rb_utf8_encoding());
    return s;
}
VALUE input_set_clipboard(VALUE, VALUE v) {
    require_engine()->clipboard() = rb_value_to_utf8_string(v);
    return v;
}
VALUE input_raw_key_states(VALUE) {
    auto& in = require_engine()->input_backend();
    VALUE arr = rb_ary_new_capa(256);
    for (std::uint32_t k = 0; k < 256; ++k) {
        rb_ary_push(arr, in.pressex(k) ? Qtrue : Qfalse);
    }
    return arr;
}

// ============================================================================
// System module
// ============================================================================

VALUE sys_uptime(VALUE) { return DBL2NUM(require_engine()->uptime_seconds()); }
VALUE sys_data_directory(VALUE) {
    const std::string& dir = require_engine()->save_directory();
    VALUE s = rb_str_new(dir.data(), static_cast<long>(dir.size()));
    rb_enc_associate(s, rb_utf8_encoding());
    return s;
}
VALUE sys_user_language(VALUE) { return rb_str_new_cstr("en_US"); }
VALUE sys_user_name(VALUE) { return rb_str_new_cstr("Player"); }
VALUE sys_game_title(VALUE) {
    const std::string& title = require_engine()->window_title();
    VALUE s = rb_str_new(title.data(), static_cast<long>(title.size()));
    rb_enc_associate(s, rb_utf8_encoding());
    return s;
}
VALUE sys_set_window_title(VALUE, VALUE title) {
    require_engine()->set_window_title(rb_value_to_utf8_string(title));
    return title;
}
VALUE sys_power_state(VALUE) {
    VALUE h = rb_hash_new();
    rb_hash_aset(h, ID2SYM(rb_intern("seconds")), INT2NUM(-1));
    rb_hash_aset(h, ID2SYM(rb_intern("percent")), INT2NUM(100));
    rb_hash_aset(h, ID2SYM(rb_intern("discharging")), Qfalse);
    return h;
}
VALUE sys_false(VALUE) { return Qfalse; }
VALUE sys_is_linux(VALUE) {
#ifdef __3DS__
    return Qfalse;
#else
    return Qtrue;
#endif
}
VALUE sys_platform(VALUE) {
#ifdef __3DS__
    return rb_str_new_cstr("3ds");
#else
    return rb_str_new_cstr("linux");
#endif
}
VALUE sys_mouse_in_window(VALUE) { return require_engine()->input_backend().pointer().in_window ? Qtrue : Qfalse; }
VALUE sys_mount(int argc, VALUE* argv, VALUE) {
    if (argc < 1) rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 1+)", argc);
    const std::string path = rb_value_to_utf8_string(argv[0]);
    std::string err;
    if (!require_engine()->mount_archive_or_dir(path, &err)) {
        rb_raise(rb_eRuntimeError, "System.mount failed for %s: %s", path.c_str(), err.c_str());
    }
    return Qnil;
}
VALUE sys_reload_cache(VALUE) { return Qnil; }
VALUE sys_launch(int argc, VALUE* argv, VALUE) {
    (void)argc;
    (void)argv;
    return Qfalse;
}

// ============================================================================
// MKXP compatibility module
// ============================================================================

VALUE mkxp_puts(int argc, VALUE* argv, VALUE) {
    std::string text;
    for (int i = 0; i < argc; ++i) {
        if (i > 0) text.push_back('\n');
        text += rb_value_to_utf8_string(argv[i]);
    }
    if (EngineRuntime* eng = active_engine()) {
        eng->log_message(text);
    } else {
        std::fwrite(text.data(), 1, text.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
    }
    return Qnil;
}

VALUE mkxp_data_directory(VALUE self) { return sys_data_directory(self); }

VALUE mkxp_raw_key_states(VALUE self) { return input_raw_key_states(self); }

VALUE mkxp_desensitize(VALUE, VALUE path) {
    const std::string original = rb_value_to_utf8_string(path);
    std::string slashed = original;
    for (char& ch : slashed) {
        if (ch == '\\') ch = '/';
    }
    std::string norm;
    if (!slashed.empty() && vfs::normalize_vfs_path(slashed, norm)) {
        if (EngineRuntime* eng = active_engine()) {
            vfs::VfsEntry st{};
            if (eng->vfs().stat(norm, st) == vfs::VfsError::Ok) {
                VALUE resolved = rb_str_new(st.path.data(), static_cast<long>(st.path.size()));
                rb_enc_associate(resolved, rb_utf8_encoding());
                return resolved;
            }
        }
    }
    VALUE unchanged = rb_str_new(original.data(), static_cast<long>(original.size()));
    rb_enc_associate(unchanged, rb_utf8_encoding());
    return unchanged;
}

VALUE mkxp_launch(int argc, VALUE* argv, VALUE) {
    (void)argc;
    (void)argv;
    return Qnil;
}

// ============================================================================
// HTTPLite compatibility module (offline-safe + native JSON parser)
// ============================================================================

VALUE httplite_offline_response(int argc, VALUE* argv, VALUE) {
    (void)argc;
    (void)argv;
    VALUE h = rb_hash_new();
    rb_hash_aset(h, rb_str_new_cstr("status"), INT2NUM(0));
    rb_hash_aset(h, rb_str_new_cstr("body"), rb_str_new_cstr(""));
    rb_hash_aset(h, rb_str_new_cstr("headers"), rb_hash_new());
    return h;
}

VALUE httplite_json_parse(VALUE, VALUE str) {
    const std::string text = rb_value_to_utf8_string(str);
    config::JsonValue val;
    std::string err;
    if (!config::parse_json(text, val, &err)) {
        VALUE mHTTPLite = rb_const_get(rb_cObject, rb_intern("HTTPLite"));
        VALUE mJSON = rb_const_get(mHTTPLite, rb_intern("JSON"));
        VALUE eParserError = rb_const_get(mJSON, rb_intern("ParserError"));
        rb_raise(eParserError, "%s", err.c_str());
    }
    return json_to_rb_value(val);
}

// C-level String#[] / String#slice wrappers for Ruby 1.8 byte indexing.
// Implementing these in C (instead of a Ruby `def []`) avoids pushing an
// intermediate Ruby frame, so `$~` / `$1` / `Regexp.last_match` propagate
// directly into the caller when invoked with a Regexp (`str[/re/]`).
bool is_legacy_byte_index(VALUE idx) {
    if (FIXNUM_P(idx) || RB_INTEGER_TYPE_P(idx)) {
        return true;
    }
    VALUE mPxp = classes().mPocketXP;
    if (NIL_P(mPxp)) {
        return false;
    }
    const ID id_lb = rb_intern("LegacyByte");
    if (!rb_const_defined(mPxp, id_lb)) {
        return false;
    }
    return RTEST(rb_obj_is_kind_of(idx, rb_const_get(mPxp, id_lb)));
}

VALUE maybe_wrap_legacy_byte(VALUE result) {
    if (TYPE(result) != T_STRING) {
        return result;
    }
    VALUE mPxp = classes().mPocketXP;
    if (NIL_P(mPxp)) {
        return result;
    }
    const ID id_lb = rb_intern("LegacyByte");
    if (!rb_const_defined(mPxp, id_lb)) {
        return result;
    }
    VALUE cLB = rb_const_get(mPxp, id_lb);
    if (rb_obj_is_kind_of(result, cLB)) {
        return result;
    }
    return rb_funcall(cLB, rb_intern("__pxp_wrap"), 1, result);
}

VALUE pxp_str_aref(int argc, VALUE* argv, VALUE self) {
    VALUE result = rb_funcallv(self, rb_intern("__pxp_orig_aref"), argc, argv);
    if (argc == 1 && is_legacy_byte_index(argv[0])) {
        return maybe_wrap_legacy_byte(result);
    }
    return result;
}

VALUE pxp_str_slice(int argc, VALUE* argv, VALUE self) {
    VALUE result = rb_funcallv(self, rb_intern("__pxp_orig_slice"), argc, argv);
    if (argc == 1 && is_legacy_byte_index(argv[0])) {
        return maybe_wrap_legacy_byte(result);
    }
    return result;
}

// ============================================================================
// Win32API / MiniFFI
// ============================================================================

struct Win32ApiWrap {
    std::string dll;
    std::string func;
    std::string import_spec;
    char export_spec = 'v';
};

void win32api_free(void* ptr) { delete static_cast<Win32ApiWrap*>(ptr); }

const rb_data_type_t kWin32ApiDataType = {
    "PocketXP::Win32API", {nullptr, win32api_free, nullptr, nullptr, {nullptr}},
    nullptr, nullptr, RUBY_TYPED_FREE_IMMEDIATELY,
};

VALUE win32api_alloc(VALUE klass) {
    return TypedData_Wrap_Struct(klass, &kWin32ApiDataType, new Win32ApiWrap());
}

VALUE win32api_initialize(int argc, VALUE* argv, VALUE self) {
    if (argc < 3 || argc > 4) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 3 or 4)", argc);
    }
    Win32ApiWrap* w = nullptr;
    TypedData_Get_Struct(self, Win32ApiWrap, &kWin32ApiDataType, w);
    w->dll = rb_value_to_utf8_string(argv[0]);
    w->func = rb_value_to_utf8_string(argv[1]);
    w->import_spec.clear();
    if (TYPE(argv[2]) == T_ARRAY) {
        const long n = RARRAY_LEN(argv[2]);
        for (long i = 0; i < n; ++i) {
            const std::string s = rb_value_to_utf8_string(rb_ary_entry(argv[2], i));
            if (!s.empty()) w->import_spec.push_back(s[0]);
        }
    } else if (!NIL_P(argv[2])) {
        w->import_spec = rb_value_to_utf8_string(argv[2]);
    }
    if (argc >= 4 && !NIL_P(argv[3])) {
        const std::string ex = rb_value_to_utf8_string(argv[3]);
        w->export_spec = ex.empty() ? 'v' : ex[0];
    } else {
        w->export_spec = 'v';
    }
    return self;
}

VALUE win32api_call(int argc, VALUE* argv, VALUE self) {
    EngineRuntime* eng = require_engine();
    Win32ApiWrap* w = nullptr;
    TypedData_Get_Struct(self, Win32ApiWrap, &kWin32ApiDataType, w);

    std::vector<std::string> buffers;
    std::vector<std::pair<VALUE, std::size_t>> buffer_targets;
    std::vector<compat::Win32Arg> args;
    buffers.reserve(static_cast<std::size_t>(argc));
    args.reserve(static_cast<std::size_t>(argc));

    for (int i = 0; i < argc; ++i) {
        const char spec = (static_cast<std::size_t>(i) < w->import_spec.size())
                              ? w->import_spec[static_cast<std::size_t>(i)]
                              : 'i';
        const VALUE v = argv[i];
        if (spec == 'p' || spec == 'P') {
            if (TYPE(v) == T_STRING) {
                buffers.emplace_back(RSTRING_PTR(v), static_cast<std::size_t>(RSTRING_LEN(v)));
                buffer_targets.emplace_back(v, buffers.size() - 1);
                args.push_back(compat::Win32Arg::from_buffer(&buffers.back()));
            } else if (NIL_P(v)) {
                args.push_back(compat::Win32Arg::from_int(0));
            } else {
                args.push_back(compat::Win32Arg::from_int(NUM2LL(v)));
            }
        } else {
            if (NIL_P(v)) {
                args.push_back(compat::Win32Arg::from_int(0));
            } else if (TYPE(v) == T_STRING) {
                buffers.emplace_back(RSTRING_PTR(v), static_cast<std::size_t>(RSTRING_LEN(v)));
                args.push_back(compat::Win32Arg::from_string(buffers.back()));
            } else {
                args.push_back(compat::Win32Arg::from_int(NUM2LL(v)));
            }
        }
    }

    // Re-point mutable buffers in case vector reallocation didn't happen (reserved above).
    const compat::Win32CallResult res = eng->win32_dispatcher().dispatch(w->dll, w->func, args);

    for (const auto& target : buffer_targets) {
        const std::string& buf = buffers[target.second];
        VALUE str = target.first;
        if (!OBJ_FROZEN(str)) {
            rb_str_modify(str);
            rb_str_resize(str, static_cast<long>(buf.size()));
            if (!buf.empty()) {
                std::memcpy(RSTRING_PTR(str), buf.data(), buf.size());
            }
        }
    }

    switch (w->export_spec) {
        case 'v':
        case 'V':
            return Qnil;
        case 'p':
        case 'P':
            return rb_str_new(res.ret_str.data(), static_cast<long>(res.ret_str.size()));
        default:
            return LL2NUM(res.ret_int);
    }
}

// ============================================================================
// PocketXP::Vfs & global RGSS1 helpers
// ============================================================================

VALUE pxp_vfs_exist_p(VALUE, VALUE path) {
    EngineRuntime* eng = require_engine();
    return !resolve_vfs_packed_alias(*eng, rb_value_to_utf8_string(path)).empty() ? Qtrue : Qfalse;
}

VALUE pxp_vfs_read(VALUE, VALUE path) {
    EngineRuntime* eng = require_engine();
    const std::string p = rb_value_to_utf8_string(path);
    const std::string resolved = resolve_vfs_packed_alias(*eng, p);
    std::vector<std::uint8_t> bytes;
    if (resolved.empty() || !eng->vfs_read_bytes(resolved, bytes)) {
        rb_syserr_fail(ENOENT, p.c_str());
    }
    return rb_str_new(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<long>(bytes.size()));
}

VALUE pxp_vfs_list(int argc, VALUE* argv, VALUE) {
    const std::string prefix = (argc >= 1 && !NIL_P(argv[0])) ? rb_value_to_utf8_string(argv[0]) : "";
    const auto entries = require_engine()->vfs_list(prefix);
    VALUE arr = rb_ary_new_capa(static_cast<long>(entries.size()));
    for (const auto& e : entries) {
        VALUE s = rb_str_new(e.path.data(), static_cast<long>(e.path.size()));
        rb_enc_associate(s, rb_utf8_encoding());
        rb_ary_push(arr, s);
    }
    return arr;
}

bool is_non_ascii_valid_utf8(const char* data, long len) noexcept {
    bool has_non_ascii = false;
    long i = 0;
    while (i < len) {
        const unsigned char c0 = static_cast<unsigned char>(data[i]);
        if (c0 < 0x80U) {
            ++i;
            continue;
        }
        has_non_ascii = true;
        if (c0 >= 0xC2U && c0 <= 0xDFU) {
            if (i + 1 >= len) return false;
            const unsigned char c1 = static_cast<unsigned char>(data[i + 1]);
            if ((c1 & 0xC0U) != 0x80U) return false;
            i += 2;
        } else if (c0 >= 0xE0U && c0 <= 0xEFU) {
            if (i + 2 >= len) return false;
            const unsigned char c1 = static_cast<unsigned char>(data[i + 1]);
            const unsigned char c2 = static_cast<unsigned char>(data[i + 2]);
            if ((c1 & 0xC0U) != 0x80U || (c2 & 0xC0U) != 0x80U) return false;
            if (c0 == 0xE0U && c1 < 0xA0U) return false;  // overlong
            if (c0 == 0xEDU && c1 >= 0xA0U) return false;  // surrogate
            i += 3;
        } else if (c0 >= 0xF0U && c0 <= 0xF4U) {
            if (i + 3 >= len) return false;
            const unsigned char c1 = static_cast<unsigned char>(data[i + 1]);
            const unsigned char c2 = static_cast<unsigned char>(data[i + 2]);
            const unsigned char c3 = static_cast<unsigned char>(data[i + 3]);
            if ((c1 & 0xC0U) != 0x80U || (c2 & 0xC0U) != 0x80U || (c3 & 0xC0U) != 0x80U) return false;
            if (c0 == 0xF0U && c1 < 0x90U) return false;  // overlong
            if (c0 == 0xF4U && c1 > 0x8FU) return false;  // > U+10FFFF
            i += 4;
        } else {
            return false;
        }
    }
    return has_non_ascii;
}

constexpr std::size_t kMaxRetagDepth = 64;

struct RetagContext {
    std::unordered_set<VALUE> visited;
    std::size_t depth = 0;
};

void retag_valid_utf8_strings_impl(VALUE val, RetagContext& ctx);

int retag_hash_cb(VALUE key, VALUE value, VALUE arg) {
    auto* ctx = reinterpret_cast<RetagContext*>(arg);
    const std::size_t prev_depth = ctx->depth;
    ctx->depth = prev_depth + 1;
    retag_valid_utf8_strings_impl(key, *ctx);
    retag_valid_utf8_strings_impl(value, *ctx);
    ctx->depth = prev_depth;
    return ST_CONTINUE;
}

int retag_ivar_cb(ID, VALUE value, VALUE arg) {
    auto* ctx = reinterpret_cast<RetagContext*>(arg);
    const std::size_t prev_depth = ctx->depth;
    ctx->depth = prev_depth + 1;
    retag_valid_utf8_strings_impl(value, *ctx);
    ctx->depth = prev_depth;
    return ST_CONTINUE;
}

// Ruby 1.8 .rxdata archives omit encoding ivars on Strings, so CRuby 3.1
// Marshal.load tags them ASCII-8BIT even when they contain valid UTF-8 text.
// Scripts that split text with `scan(/./m)` then break multi-byte characters
// into invalid single bytes rendered as "??". Re-tag only non-frozen ASCII-8BIT
// strings containing valid multi-byte UTF-8 sequences; invalid binary blobs and
// Table/Color/Tone/Rect TypedData payloads stay untouched.
void retag_valid_utf8_strings_impl(VALUE val, RetagContext& ctx) {
    if (SPECIAL_CONST_P(val)) return;
    const int t = TYPE(val);
    if (t == T_STRING) {
        if (!OBJ_FROZEN(val) && rb_enc_get_index(val) == rb_ascii8bit_encindex()) {
            const char* ptr = RSTRING_PTR(val);
            const long len = RSTRING_LEN(val);
            if (ptr && len > 0 && is_non_ascii_valid_utf8(ptr, len)) {
                rb_enc_associate(val, rb_utf8_encoding());
            }
        }
        return;
    }
    if (ctx.depth >= kMaxRetagDepth) {
        return;
    }
    if (t != T_ARRAY && t != T_HASH && t != T_OBJECT && t != T_STRUCT) {
        return;
    }
    if (!ctx.visited.insert(val).second) {
        return;
    }
    const std::size_t prev_depth = ctx.depth;
    if (t == T_ARRAY) {
        ctx.depth = prev_depth + 1;
        const long n = RARRAY_LEN(val);
        for (long i = 0; i < n; ++i) {
            retag_valid_utf8_strings_impl(rb_ary_entry(val, i), ctx);
        }
        ctx.depth = prev_depth;
    } else if (t == T_HASH) {
        rb_hash_foreach(val, retag_hash_cb, reinterpret_cast<VALUE>(&ctx));
    } else if (t == T_STRUCT) {
        ctx.depth = prev_depth + 1;
        const long n = RSTRUCT_LEN(val);
        for (long i = 0; i < n; ++i) {
            retag_valid_utf8_strings_impl(RSTRUCT_GET(val, i), ctx);
        }
        ctx.depth = prev_depth;
    } else if (t == T_OBJECT) {
        rb_ivar_foreach(val, retag_ivar_cb, reinterpret_cast<VALUE>(&ctx));
    }
}

VALUE rgss_load_data(VALUE, VALUE path) {
    EngineRuntime* eng = require_engine();
    const std::string p = rb_value_to_utf8_string(path);
    std::vector<std::uint8_t> bytes;
    // Check writable save directory first (for save_data round-trips on .pxp / 3DS),
    // then fall back to the read-only VFS overlay.
    bool loaded = false;
    if (!eng->save_directory().empty() && p.find("..") == std::string::npos) {
        const std::string candidate = eng->save_directory() + "/" + p;
        std::ifstream ifs(candidate, std::ios::binary);
        if (ifs) {
            bytes.assign(std::istreambuf_iterator<char>(ifs),
                         std::istreambuf_iterator<char>());
            loaded = true;
        }
    }
    if (!loaded && !eng->vfs_read_bytes(p, bytes)) {
        rb_syserr_fail(ENOENT, p.c_str());
    }
    VALUE raw = rb_str_new(reinterpret_cast<const char*>(bytes.data()),
                           static_cast<long>(bytes.size()));
    VALUE mMarshal = rb_const_get(rb_cObject, rb_intern("Marshal"));
    VALUE result = rb_funcall(mMarshal, rb_intern("load"), 1, raw);
    detail::retag_valid_utf8_strings(result);
    return result;
}

VALUE rgss_save_data(VALUE, VALUE obj, VALUE path) {
    EngineRuntime* eng = require_engine();
    VALUE mMarshal = rb_const_get(rb_cObject, rb_intern("Marshal"));
    VALUE dumped = rb_funcall(mMarshal, rb_intern("dump"), 1, obj);
    StringValue(dumped);
    const std::string dest = eng->save_file_path(rb_value_to_utf8_string(path));
    std::ofstream ofs(dest, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        rb_syserr_fail(EIO, dest.c_str());
    }
    ofs.write(RSTRING_PTR(dumped), RSTRING_LEN(dumped));
    if (!ofs) {
        rb_syserr_fail(EIO, dest.c_str());
    }
    return Qnil;
}

VALUE rgss_main_call_block(VALUE) { return rb_yield(Qnil); }

VALUE rgss_main_fn(VALUE) {
    rb_need_block();
    while (true) {
        int state = 0;
        rb_protect(rgss_main_call_block, Qnil, &state);
        if (state == 0) {
            return Qnil;
        }
        VALUE err = rb_errinfo();
        if (!NIL_P(err) && rb_obj_is_kind_of(err, classes().eRGSSReset)) {
            rb_set_errinfo(Qnil);
            if (EngineRuntime* eng = active_engine()) {
                eng->reset_audio();
                eng->graphics_context().frame_reset();
            }
            continue;
        }
        rb_jump_tag(state);
    }
}

VALUE rgss_stop_fn(VALUE) {
    EngineRuntime* eng = require_engine();
    while (true) {
        if (!eng->advance_frame()) {
            rb_raise(classes().eMaxFrames, "max frames reached");
        }
    }
}

VALUE rgss_msgbox_fn(int argc, VALUE* argv, VALUE) {
    EngineRuntime* eng = active_engine();
    std::string out;
    for (int i = 0; i < argc; ++i) {
        if (i > 0) out.push_back(' ');
        out += rb_value_to_utf8_string(argv[i]);
    }
    if (eng) eng->log_message("[msgbox] " + out);
    return Qnil;
}

}  // namespace

void detach_all_live_bitmaps();

void retag_valid_utf8_strings(VALUE val) {
    RetagContext ctx;
    retag_valid_utf8_strings_impl(val, ctx);
}

void reset_module_bindings_state() {
    detach_all_live_bitmaps();
    g_transition_mask.reset();
    g_input_auto_updated = false;
    g_explicit_resize_screen = false;
    g_ruby_screen_sync_done = false;
}

void mark_input_auto_updated() noexcept {
    g_input_auto_updated = true;
}

void init_module_bindings() {
    auto& cls = classes();

    // Graphics
    cls.mGraphics = rb_define_module("Graphics");
    pxp_define_module_function(cls.mGraphics, "width", gfx_width, 0);
    pxp_define_module_function(cls.mGraphics, "height", gfx_height, 0);
    pxp_define_module_function(cls.mGraphics, "update", gfx_update, 0);
    pxp_define_module_function(cls.mGraphics, "freeze", gfx_freeze, 0);
    pxp_define_module_function(cls.mGraphics, "transition", gfx_transition, -1);
    pxp_define_module_function(cls.mGraphics, "snap_to_bitmap", gfx_snap_to_bitmap, 0);
    pxp_define_module_function(cls.mGraphics, "resize_screen", gfx_resize_screen, 2);
    pxp_define_module_function(cls.mGraphics, "frame_rate", gfx_frame_rate, 0);
    pxp_define_module_function(cls.mGraphics, "frame_rate=", gfx_set_frame_rate, 1);
    pxp_define_module_function(cls.mGraphics, "frame_count", gfx_frame_count, 0);
    pxp_define_module_function(cls.mGraphics, "frame_count=", gfx_set_frame_count, 1);
    pxp_define_module_function(cls.mGraphics, "frame_reset", gfx_frame_reset, 0);
    pxp_define_module_function(cls.mGraphics, "delta", gfx_delta, 0);
    pxp_define_module_function(cls.mGraphics, "average_frame_rate", gfx_average_frame_rate, 0);
    pxp_define_module_function(cls.mGraphics, "fullscreen", gfx_fullscreen, 0);
    pxp_define_module_function(cls.mGraphics, "fullscreen=", gfx_set_fullscreen, 1);
    pxp_define_module_function(cls.mGraphics, "show_cursor", gfx_show_cursor, 0);
    pxp_define_module_function(cls.mGraphics, "show_cursor=", gfx_set_show_cursor, 1);
    pxp_define_module_function(cls.mGraphics, "scale", gfx_scale, 0);
    pxp_define_module_function(cls.mGraphics, "scale=", gfx_set_scale, 1);
    pxp_define_module_function(cls.mGraphics, "center", gfx_center, 0);
    pxp_define_module_function(cls.mGraphics, "screenshot", gfx_screenshot, 1);
    pxp_define_module_function(cls.mGraphics, "play_movie", gfx_play_movie, -1);
    pxp_define_module_function(cls.mGraphics, "wait", gfx_wait, 1);

    // Audio
    cls.mAudio = rb_define_module("Audio");
    pxp_define_module_function(cls.mAudio, "bgm_play", audio_bgm_play, -1);
    pxp_define_module_function(cls.mAudio, "bgm_stop", audio_bgm_stop, -1);
    pxp_define_module_function(cls.mAudio, "bgm_fade", audio_bgm_fade, -1);
    pxp_define_module_function(cls.mAudio, "bgm_pos", audio_bgm_pos, -1);
    pxp_define_module_function(cls.mAudio, "bgs_play", audio_bgs_play, -1);
    pxp_define_module_function(cls.mAudio, "bgs_stop", audio_bgs_stop, 0);
    pxp_define_module_function(cls.mAudio, "bgs_fade", audio_bgs_fade, 1);
    pxp_define_module_function(cls.mAudio, "bgs_pos", audio_bgs_pos, 0);
    pxp_define_module_function(cls.mAudio, "me_play", audio_me_play, -1);
    pxp_define_module_function(cls.mAudio, "me_stop", audio_me_stop, 0);
    pxp_define_module_function(cls.mAudio, "me_fade", audio_me_fade, 1);
    pxp_define_module_function(cls.mAudio, "se_play", audio_se_play, -1);
    pxp_define_module_function(cls.mAudio, "se_stop", audio_se_stop, 0);
    pxp_define_module_function(cls.mAudio, "reset", audio_reset, 0);

    // Input
    cls.mInput = rb_define_module("Input");
    rb_define_const(cls.mInput, "DOWN", INT2NUM(2));
    rb_define_const(cls.mInput, "LEFT", INT2NUM(4));
    rb_define_const(cls.mInput, "RIGHT", INT2NUM(6));
    rb_define_const(cls.mInput, "UP", INT2NUM(8));
    rb_define_const(cls.mInput, "A", INT2NUM(11));
    rb_define_const(cls.mInput, "B", INT2NUM(12));
    rb_define_const(cls.mInput, "C", INT2NUM(13));
    rb_define_const(cls.mInput, "X", INT2NUM(14));
    rb_define_const(cls.mInput, "Y", INT2NUM(15));
    rb_define_const(cls.mInput, "Z", INT2NUM(16));
    rb_define_const(cls.mInput, "L", INT2NUM(17));
    rb_define_const(cls.mInput, "R", INT2NUM(18));
    rb_define_const(cls.mInput, "SHIFT", INT2NUM(21));
    rb_define_const(cls.mInput, "CTRL", INT2NUM(22));
    rb_define_const(cls.mInput, "ALT", INT2NUM(23));
    rb_define_const(cls.mInput, "F5", INT2NUM(25));
    rb_define_const(cls.mInput, "F6", INT2NUM(26));
    rb_define_const(cls.mInput, "F7", INT2NUM(27));
    rb_define_const(cls.mInput, "F8", INT2NUM(28));
    rb_define_const(cls.mInput, "F9", INT2NUM(29));
    // Extended RGSS1 runtime API semantic action & mouse button constants
    rb_define_const(cls.mInput, "ACTION", INT2NUM(11));
    rb_define_const(cls.mInput, "BACK", INT2NUM(12));
    rb_define_const(cls.mInput, "USE", INT2NUM(13));
    rb_define_const(cls.mInput, "JUMPUP", INT2NUM(14));
    rb_define_const(cls.mInput, "JUMPDOWN", INT2NUM(15));
    rb_define_const(cls.mInput, "SPECIAL", INT2NUM(16));
    rb_define_const(cls.mInput, "AUX1", INT2NUM(17));
    rb_define_const(cls.mInput, "AUX2", INT2NUM(18));
    rb_define_const(cls.mInput, "MOUSELEFT", INT2NUM(38));
    rb_define_const(cls.mInput, "MOUSEMIDDLE", INT2NUM(39));
    rb_define_const(cls.mInput, "MOUSERIGHT", INT2NUM(40));
    rb_define_const(cls.mInput, "MOUSEX1", INT2NUM(41));
    rb_define_const(cls.mInput, "MOUSEX2", INT2NUM(42));
    pxp_define_module_function(cls.mInput, "update", input_update, 0);
    pxp_define_module_function(cls.mInput, "press?", input_press_p, 1);
    pxp_define_module_function(cls.mInput, "trigger?", input_trigger_p, 1);
    pxp_define_module_function(cls.mInput, "repeat?", input_repeat_p, 1);
    pxp_define_module_function(cls.mInput, "release?", input_release_p, 1);
    pxp_define_module_function(cls.mInput, "pressex?", input_pressex_p, 1);
    pxp_define_module_function(cls.mInput, "triggerex?", input_triggerex_p, 1);
    pxp_define_module_function(cls.mInput, "repeatex?", input_repeatex_p, 1);
    pxp_define_module_function(cls.mInput, "releaseex?", input_releaseex_p, 1);
    pxp_define_module_function(cls.mInput, "time?", input_time_p, 1);
    pxp_define_module_function(cls.mInput, "timeex?", input_timeex_p, 1);
    pxp_define_module_function(cls.mInput, "dir4", input_dir4, 0);
    pxp_define_module_function(cls.mInput, "dir8", input_dir8, 0);
    pxp_define_module_function(cls.mInput, "mouse_x", input_mouse_x, 0);
    pxp_define_module_function(cls.mInput, "mouse_y", input_mouse_y, 0);
    pxp_define_module_function(cls.mInput, "scroll_v", input_scroll_v, 0);
    pxp_define_module_function(cls.mInput, "mouse_in_window", input_mouse_in_window, 0);
    pxp_define_module_function(cls.mInput, "mouse_in_window?", input_mouse_in_window, 0);
    pxp_define_module_function(cls.mInput, "text_input", input_text_input, 0);
    pxp_define_module_function(cls.mInput, "text_input=", input_set_text_input, 1);
    pxp_define_module_function(cls.mInput, "gets", input_gets, 0);
    pxp_define_module_function(cls.mInput, "clipboard", input_clipboard, 0);
    pxp_define_module_function(cls.mInput, "clipboard=", input_set_clipboard, 1);
    pxp_define_module_function(cls.mInput, "raw_key_states", input_raw_key_states, 0);

    // System
    cls.mSystem = rb_define_module("System");
    // Report a semver-compatible 2.4.2 prefix so frameworks designed for
    // modern RGSS1 runtimes accept this implementation.
    const std::string ver = std::string("2.4.2/pocketxp-") + pocketxp::kVersionString;
    VALUE version_value = rb_str_new_cstr(ver.c_str());
    rb_define_const(cls.mSystem, "VERSION", version_value);
    rb_define_const(cls.mPocketXP, "VERSION", rb_str_new_cstr(POCKETXP_VERSION_STRING));
    pxp_define_module_function(cls.mSystem, "uptime", sys_uptime, 0);
    pxp_define_module_function(cls.mSystem, "real_uptime", sys_uptime, 0);
    pxp_define_module_function(cls.mSystem, "unscaled_uptime", sys_uptime, 0);
    pxp_define_module_function(cls.mSystem, "data_directory", sys_data_directory, 0);
    pxp_define_module_function(cls.mSystem, "user_language", sys_user_language, 0);
    pxp_define_module_function(cls.mSystem, "user_name", sys_user_name, 0);
    pxp_define_module_function(cls.mSystem, "game_title", sys_game_title, 0);
    pxp_define_module_function(cls.mSystem, "set_window_title", sys_set_window_title, 1);
    pxp_define_module_function(cls.mSystem, "window_title", sys_game_title, 0);
    pxp_define_module_function(cls.mSystem, "window_title=", sys_set_window_title, 1);
    pxp_define_module_function(cls.mSystem, "power_state", sys_power_state, 0);
    pxp_define_module_function(cls.mSystem, "is_really_windows?", sys_false, 0);
    pxp_define_module_function(cls.mSystem, "is_windows?", sys_false, 0);
    pxp_define_module_function(cls.mSystem, "is_linux?", sys_is_linux, 0);
    pxp_define_module_function(cls.mSystem, "is_mac?", sys_false, 0);
    pxp_define_module_function(cls.mSystem, "platform", sys_platform, 0);
    pxp_define_module_function(cls.mSystem, "mouse_in_window", sys_mouse_in_window, 0);
    pxp_define_module_function(cls.mSystem, "mount", sys_mount, -1);
    pxp_define_module_function(cls.mSystem, "reload_cache", sys_reload_cache, 0);
    pxp_define_module_function(cls.mSystem, "launch", sys_launch, -1);

    // MKXP compatibility module (extended RGSS1 runtime API exposes MKXP as a Module, not a boolean)
    // and legacy $MKXP global flag expected by older extended-runtime scripts.
    rb_gv_set("$MKXP", Qtrue);
    VALUE mMKXP = rb_define_module("MKXP");
    rb_define_const(mMKXP, "VERSION", version_value);
    pxp_define_module_function(mMKXP, "puts", mkxp_puts, -1);
    pxp_define_module_function(mMKXP, "data_directory", mkxp_data_directory, 0);
    pxp_define_module_function(mMKXP, "raw_key_states", mkxp_raw_key_states, 0);
    pxp_define_module_function(mMKXP, "desensitize", mkxp_desensitize, 1);
    pxp_define_module_function(mMKXP, "launch", mkxp_launch, -1);

    // HTTPLite compatibility module (offline network stubs + JSON parser)
    if (!rb_const_defined(rb_cObject, rb_intern("MKXPError"))) {
        rb_define_class("MKXPError", rb_eStandardError);
    }
    VALUE mHTTPLite = rb_define_module("HTTPLite");
    pxp_define_module_function(mHTTPLite, "get", httplite_offline_response, -1);
    pxp_define_module_function(mHTTPLite, "post", httplite_offline_response, -1);
    pxp_define_module_function(mHTTPLite, "post_body", httplite_offline_response, -1);
    VALUE mHTTPLiteJSON = rb_define_module_under(mHTTPLite, "JSON");
    rb_define_class_under(mHTTPLiteJSON, "ParserError", rb_eStandardError);
    pxp_define_module_function(mHTTPLiteJSON, "parse", httplite_json_parse, 1);

    // Win32API / MiniFFI
    cls.cWin32API = rb_define_class("Win32API", rb_cObject);
    pxp_define_alloc_func(cls.cWin32API, win32api_alloc);
    pxp_define_method(cls.cWin32API, "initialize", win32api_initialize, -1);
    pxp_define_method(cls.cWin32API, "call", win32api_call, -1);
    rb_define_alias(cls.cWin32API, "Call", "call");
    if (!rb_const_defined(rb_cObject, rb_intern("MiniFFI"))) {
        rb_define_const(rb_cObject, "MiniFFI", cls.cWin32API);
    }

    // PocketXP::Vfs
    cls.mPxpVfs = rb_define_module_under(cls.mPocketXP, "Vfs");
    pxp_define_module_function(cls.mPxpVfs, "exist?", pxp_vfs_exist_p, 1);
    pxp_define_module_function(cls.mPxpVfs, "read", pxp_vfs_read, 1);
    pxp_define_module_function(cls.mPxpVfs, "list", pxp_vfs_list, -1);

    // RGSS1 global functions
    pxp_define_global_function("load_data", rgss_load_data, 1);
    pxp_define_global_function("save_data", rgss_save_data, 2);
    pxp_define_global_function("rgss_main", rgss_main_fn, 0);
    pxp_define_global_function("rgss_stop", rgss_stop_fn, 0);
    pxp_define_global_function("msgbox", rgss_msgbox_fn, -1);
    pxp_define_global_function("msgbox_p", rgss_msgbox_fn, -1);

    // Install C-level String#[] / String#slice before rgss1_preload.rb so
    // Regexp matches preserve `$~` in the caller's Ruby frame.
    if (!rb_method_boundp(rb_cString, rb_intern("__pxp_orig_aref"), 0)) {
        rb_define_alias(rb_cString, "__pxp_orig_aref", "[]");
        rb_define_alias(rb_cString, "__pxp_orig_slice", "slice");
        pxp_define_method(rb_cString, "[]", pxp_str_aref, -1);
        pxp_define_method(rb_cString, "slice", pxp_str_slice, -1);
    }
}

}  // namespace pocketxp::ruby::detail
