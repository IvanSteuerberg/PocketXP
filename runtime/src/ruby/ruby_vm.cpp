// SPDX-License-Identifier: MIT
#include "ruby_internal.hpp"

#include <cstring>

#ifdef __3DS__
#include <3ds.h>
#include "posix_shims.h"

extern "C" {
void Init_enc(void);
void Init_ext(void);
}
#endif

namespace pocketxp::ruby {
namespace detail {

namespace {

RubyClasses g_classes;
EngineRuntime* g_active_engine = nullptr;
bool g_vm_initialized = false;
bool g_bindings_installed = false;

std::string safe_rb_to_string(VALUE v) {
    if (NIL_P(v)) {
        return {};
    }
    VALUE s = rb_check_string_type(v);
    if (NIL_P(s)) {
        s = rb_funcall(v, rb_intern("to_s"), 0);
    }
    if (TYPE(s) != T_STRING) {
        return {};
    }
    return std::string(RSTRING_PTR(s), static_cast<std::size_t>(RSTRING_LEN(s)));
}

struct EvalArgs {
    std::string source;
    std::string filename;
    int line = 1;
};

VALUE eval_body(VALUE arg) {
    const auto* ea = reinterpret_cast<const EvalArgs*>(arg);
    VALUE src = rb_str_new(ea->source.data(), static_cast<long>(ea->source.size()));
    rb_enc_associate(src, rb_utf8_encoding());
    VALUE fname = rb_str_new(ea->filename.data(), static_cast<long>(ea->filename.size()));
    rb_enc_associate(fname, rb_utf8_encoding());
    VALUE args[4] = {rb_mKernel, src, fname, INT2NUM(ea->line)};
    return rb_funcall2(rb_mKernel, rb_intern("eval"), 3, args + 1);
}

VALUE eval_binding_body(VALUE arg) {
    const auto* ea = reinterpret_cast<const EvalArgs*>(arg);
    VALUE src = rb_str_new(ea->source.data(), static_cast<long>(ea->source.size()));
    rb_enc_associate(src, rb_utf8_encoding());
    VALUE fname = rb_str_new(ea->filename.data(), static_cast<long>(ea->filename.size()));
    rb_enc_associate(fname, rb_utf8_encoding());
    VALUE binding = rb_const_get(rb_cObject, rb_intern("TOPLEVEL_BINDING"));
    VALUE args[4] = {src, binding, fname, INT2NUM(ea->line)};
    return rb_funcallv(rb_mKernel, rb_intern("eval"), 4, args);
}

}  // namespace

RubyClasses& classes() noexcept { return g_classes; }

EngineRuntime* active_engine() noexcept { return g_active_engine; }

EngineRuntime* require_engine() {
    if (!g_active_engine) {
        rb_raise(rb_eRuntimeError, "PocketXP EngineRuntime is not active");
    }
    return g_active_engine;
}

void set_active_engine(EngineRuntime* engine) noexcept { g_active_engine = engine; }

std::string rb_value_to_utf8_string(VALUE v) {
    if (NIL_P(v)) {
        return {};
    }
    if (TYPE(v) == T_SYMBOL) {
        return safe_rb_to_string(rb_sym2str(v));
    }
    if (TYPE(v) != T_STRING) {
        v = rb_funcall(v, rb_intern("to_s"), 0);
    }
    if (TYPE(v) != T_STRING) {
        return {};
    }
    // Preserve raw UTF-8/ASCII-8BIT bytes safely without raising Encoding errors.
    return std::string(RSTRING_PTR(v), static_cast<std::size_t>(RSTRING_LEN(v)));
}

std::string rb_value_to_bytes(VALUE v) {
    if (NIL_P(v)) {
        return {};
    }
    VALUE s = rb_check_string_type(v);
    if (NIL_P(s)) {
        s = rb_funcall(v, rb_intern("to_s"), 0);
    }
    if (TYPE(s) != T_STRING) {
        return {};
    }
    return std::string(RSTRING_PTR(s), static_cast<std::size_t>(RSTRING_LEN(s)));
}

bool rb_to_bool(VALUE v) noexcept { return RTEST(v); }

double rb_to_double(VALUE v) { return NUM2DBL(v); }

std::int32_t rb_to_i32(VALUE v) { return static_cast<std::int32_t>(NUM2INT(v)); }

VALUE json_to_rb_value(const config::JsonValue& v) {
    switch (v.type) {
        case config::JsonValue::Type::Null:
            return Qnil;
        case config::JsonValue::Type::Bool:
            return v.bool_value ? Qtrue : Qfalse;
        case config::JsonValue::Type::Number: {
            const double d = v.number_value;
            const auto i = static_cast<long long>(d);
            if (static_cast<double>(i) == d && d >= -2147483648.0 && d <= 2147483647.0) {
                return LL2NUM(i);
            }
            return DBL2NUM(d);
        }
        case config::JsonValue::Type::String: {
            VALUE s = rb_str_new(v.string_value.data(), static_cast<long>(v.string_value.size()));
            rb_enc_associate(s, rb_utf8_encoding());
            return s;
        }
        case config::JsonValue::Type::Array: {
            VALUE arr = rb_ary_new_capa(static_cast<long>(v.array_value.size()));
            for (const auto& elem : v.array_value) {
                rb_ary_push(arr, json_to_rb_value(elem));
            }
            return arr;
        }
        case config::JsonValue::Type::Object: {
            VALUE hash = rb_hash_new();
            for (const auto& kv : v.object_value) {
                VALUE k = rb_str_new(kv.first.data(), static_cast<long>(kv.first.size()));
                rb_enc_associate(k, rb_utf8_encoding());
                rb_hash_aset(hash, k, json_to_rb_value(kv.second));
            }
            return hash;
        }
    }
    return Qnil;
}

void populate_system_config_hash(VALUE hash, const config::MkxpConfig& cfg) {
    rb_hash_clear(hash);
    for (const auto& kv : cfg.raw_config) {
        VALUE k = rb_str_new(kv.first.data(), static_cast<long>(kv.first.size()));
        rb_enc_associate(k, rb_utf8_encoding());
        rb_hash_aset(hash, k, json_to_rb_value(kv.second));
    }
}

[[noreturn]] void raise_disposed(const char* class_name) {
    rb_raise(classes().eRGSSError, "disposed %s", class_name ? class_name : "object");
}

void refresh_engine_globals(EngineRuntime* engine) {
    if (!engine) {
        return;
    }
    if (NIL_P(g_classes.hSystemConfig)) {
        g_classes.hSystemConfig = rb_hash_new();
        rb_gc_register_mark_object(g_classes.hSystemConfig);
    }
    populate_system_config_hash(g_classes.hSystemConfig, engine->mkxp_config());

    if (rb_const_defined(g_classes.mSystem, rb_intern("CONFIG"))) {
        rb_const_remove(g_classes.mSystem, rb_intern("CONFIG"));
    }
    rb_define_const(g_classes.mSystem, "CONFIG", g_classes.hSystemConfig);

    if (rb_const_defined(rb_cObject, rb_intern("CFG"))) {
        rb_const_remove(rb_cObject, rb_intern("CFG"));
    }
    rb_define_const(rb_cObject, "CFG", g_classes.hSystemConfig);

    if (!rb_const_defined(rb_cObject, rb_intern("MKXP"))) {
        rb_define_const(rb_cObject, "MKXP", Qtrue);
    }
}

}  // namespace detail

CRubyVm::CRubyVm() = default;

CRubyVm::~CRubyVm() { shutdown(); }

bool CRubyVm::init(int argc, char** argv) {
    if (initialized_) {
        return true;
    }
    if (detail::g_vm_initialized) {
        initialized_ = true;
        owns_process_vm_ = false;
        return true;
    }

    static char default_arg0[] = "pocketxp";
    static char* default_argv[] = {default_arg0, nullptr};
    if (argc <= 0 || argv == nullptr || argv[0] == nullptr) {
        argc = 1;
        argv = default_argv;
    }

#ifdef __3DS__
    pxp_posix_shims_init();
#endif

    ruby_sysinit(&argc, &argv);
    RUBY_INIT_STACK;
    ruby_init();

#ifdef __3DS__
    // Initialize static encodings & extensions before prelude/ruby_options runs.
    Init_enc();
    Init_ext();
#endif

    // CRuby 3.1 requires ruby_options() to execute prelude/builtin initializers
    // (including Marshal.load/restore visibility and execution context setup).
    static char opt_prog[] = "pocketxp";
    static char opt_nogems[] = "--disable-gems";
    static char opt_dash_e[] = "-e";
    static char opt_empty[] = "";
    static char* ruby_opts[] = {opt_prog, opt_nogems, opt_dash_e, opt_empty, nullptr};
    (void)ruby_options(4, ruby_opts);

    rb_enc_set_default_external(rb_enc_from_encoding(rb_utf8_encoding()));

    // Ensure Ruby's $VERBOSE doesn't spam console on legacy RGSS1 scripts.
    rb_gv_set("$VERBOSE", Qfalse);

    detail::g_vm_initialized = true;
    initialized_ = true;
    owns_process_vm_ = true;
    return true;
}

void CRubyVm::shutdown() {
    if (!initialized_) {
        return;
    }
    if (owns_process_vm_) {
        detail::set_active_engine(nullptr);
        ruby_cleanup(0);
        detail::g_vm_initialized = false;
        detail::g_bindings_installed = false;
        detail::classes() = detail::RubyClasses{};
        owns_process_vm_ = false;
#ifdef __3DS__
        pxp_posix_shims_exit();
#endif
    }
    initialized_ = false;
}

bool CRubyVm::bind_engine(EngineRuntime* engine) {
    if (!initialized_) {
        return false;
    }
    detail::set_active_engine(engine);
    if (!detail::g_bindings_installed) {
        detail::init_value_bindings();
        detail::init_bitmap_bindings();
        detail::init_scene_bindings();
        detail::init_module_bindings();
        detail::g_bindings_installed = true;
    }
    detail::reset_module_bindings_state();
    detail::refresh_engine_globals(engine);
    return true;
}

void CRubyVm::unbind_engine(EngineRuntime* engine) {
    if (detail::active_engine() == engine) {
        detail::set_active_engine(nullptr);
    }
}

pal::RubyEvalResult CRubyVm::eval_protected(const std::string& source,
                                            const std::string& filename,
                                            int line,
                                            bool* out_max_frames_reached) {
    if (out_max_frames_reached) {
        *out_max_frames_reached = false;
    }
    pal::RubyEvalResult out;
    if (!initialized_) {
        out.ok = false;
        out.error_class = "RuntimeError";
        out.error_message = "CRubyVm is not initialized";
        return out;
    }

    detail::EvalArgs ea{source, filename, line};
    int state = 0;
    VALUE val = rb_protect(detail::eval_binding_body, reinterpret_cast<VALUE>(&ea), &state);
    (void)detail::eval_body;  // silence unused warning if optimized

    if (state != 0) {
        VALUE err = rb_errinfo();
        rb_set_errinfo(Qnil);

        if (!NIL_P(err) && !NIL_P(detail::classes().eMaxFrames) &&
            rb_obj_is_kind_of(err, detail::classes().eMaxFrames)) {
            if (out_max_frames_reached) {
                *out_max_frames_reached = true;
            }
            out.ok = true;
            out.error_class = "PocketXP::MaxFramesReached";
            out.error_message = "max frames reached";
            return out;
        }

        out.ok = false;
        if (!NIL_P(err)) {
            VALUE klass = rb_funcall(err, rb_intern("class"), 0);
            out.error_class = detail::safe_rb_to_string(klass);
            out.error_message =
                detail::safe_rb_to_string(rb_funcall(err, rb_intern("message"), 0));
            VALUE bt = rb_funcall(err, rb_intern("backtrace"), 0);
            if (TYPE(bt) == T_ARRAY) {
                const long n = RARRAY_LEN(bt);
                for (long i = 0; i < n; ++i) {
                    out.backtrace.push_back(detail::safe_rb_to_string(rb_ary_entry(bt, i)));
                }
            }
        } else {
            out.error_class = "Exception";
            out.error_message = "unknown Ruby error (state=" + std::to_string(state) + ")";
        }
        return out;
    }

    out.ok = true;
    out.output = detail::safe_rb_to_string(val);
    return out;
}

pal::RubyEvalResult CRubyVm::eval(const std::string& source,
                                  const std::string& filename,
                                  int line) {
    return eval_protected(source, filename, line, nullptr);
}

pal::RubyEvalResult CRubyVm::eval_file(const std::string& path) {
    pal::RubyEvalResult out;
    if (!initialized_) {
        out.ok = false;
        out.error_class = "RuntimeError";
        out.error_message = "CRubyVm is not initialized";
        return out;
    }
    int state = 0;
    VALUE p = rb_str_new(path.data(), static_cast<long>(path.size()));
    rb_enc_associate(p, rb_utf8_encoding());
    rb_load_protect(p, 0, &state);
    if (state != 0) {
        VALUE err = rb_errinfo();
        rb_set_errinfo(Qnil);
        out.ok = false;
        if (!NIL_P(err)) {
            out.error_class = detail::safe_rb_to_string(rb_funcall(err, rb_intern("class"), 0));
            out.error_message =
                detail::safe_rb_to_string(rb_funcall(err, rb_intern("message"), 0));
            VALUE bt = rb_funcall(err, rb_intern("backtrace"), 0);
            if (TYPE(bt) == T_ARRAY) {
                const long n = RARRAY_LEN(bt);
                for (long i = 0; i < n; ++i) {
                    out.backtrace.push_back(detail::safe_rb_to_string(rb_ary_entry(bt, i)));
                }
            }
        } else {
            out.error_class = "LoadError";
            out.error_message = "failed to load " + path;
        }
        return out;
    }
    out.ok = true;
    return out;
}

void CRubyVm::add_load_path(const std::string& path) {
    if (!initialized_ || path.empty()) {
        return;
    }
    VALUE lp = rb_gv_get("$LOAD_PATH");
    if (TYPE(lp) == T_ARRAY) {
        VALUE p = rb_str_new(path.data(), static_cast<long>(path.size()));
        rb_enc_associate(p, rb_utf8_encoding());
        if (!rb_ary_includes(lp, p)) {
            rb_ary_push(lp, p);
        }
    }
}

void CRubyVm::run_gc() {
    if (initialized_) {
        rb_gc_start();
    }
}

}  // namespace pocketxp::ruby
