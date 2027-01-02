// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "pocketxp/compat/win32_shim.hpp"
#include "pocketxp/config/mkxp_config.hpp"
#include "pocketxp/pal/audio.hpp"
#include "pocketxp/pal/graphics.hpp"
#include "pocketxp/pal/input.hpp"
#include "pocketxp/pal/ruby_vm.hpp"
#include "pocketxp/rgss/bitmap.hpp"
#include "pocketxp/rgss/scene.hpp"
#include "pocketxp/vfs/composite_vfs.hpp"
#include "pocketxp/vfs/loose_dir_vfs.hpp"
#include "pocketxp/vfs/pxp_archive_vfs.hpp"
#include "pocketxp/vfs/rgssad_vfs.hpp"

namespace pocketxp::ruby {

class EngineRuntime;

struct EngineOptions {
    std::string game_path;
    std::string save_dir;
    std::string scripts_path_override;
    std::string argv0 = "pocketxp";
    std::uint32_t virtual_width = 640;
    std::uint32_t virtual_height = 480;
    std::uint64_t max_frames = 0;  // 0 = unlimited
    bool enable_vfs_ruby_shim = true;
    bool auto_load_fonts = true;
    bool auto_rewrite_ruby18 = true;
    bool enable_iseq_cache = true;                // optional YARV bytecode cache under <save_root>/cache/
    std::uint32_t autosave_interval_minutes = 0;  // 0 = disabled
    bool enable_plugins = false;                  // opt-in drop-in Ruby plugins
    std::string plugins_dir;                      // optional override; defaults to <save_root>/../plugins
    std::string game_slug;                        // optional slug for per-game plugins/<slug>/*.rb & cache
    std::function<void(std::uint64_t frame_index)> on_frame;
    std::function<void(std::string_view stage, std::size_t current, std::size_t total)> on_boot_progress;
    std::function<void(const std::string& message)> on_log;
};

struct ScriptRunResult {
    bool ok = false;
    bool max_frames_reached = false;
    std::size_t scripts_executed = 0;
    std::size_t scripts_rewritten = 0;
    std::string error_class;
    std::string error_message;
    std::vector<std::string> backtrace;
};

// Embedded CRuby 3.1 implementation of pal::IRubyVm.
// CRuby allows ruby_init() once per process, so subsequent init() calls reuse
// the process VM cleanly while rebinding EngineRuntime state.
class CRubyVm final : public pal::IRubyVm {
public:
    CRubyVm();
    ~CRubyVm() override;

    CRubyVm(const CRubyVm&) = delete;
    CRubyVm& operator=(const CRubyVm&) = delete;

    bool init(int argc, char** argv) override;
    void shutdown() override;
    pal::RubyEvalResult eval(const std::string& source,
                             const std::string& filename = "(eval)",
                             int line = 1) override;
    pal::RubyEvalResult eval_file(const std::string& path) override;
    void add_load_path(const std::string& path) override;
    void run_gc() override;
    bool initialized() const override { return initialized_; }

    // Installs/refreshes all PocketXP RGSS1 + mkxp-z Ruby bindings bound to `engine`.
    bool bind_engine(EngineRuntime* engine);
    void unbind_engine(EngineRuntime* engine);

    // Evaluates `source` with exact exception metadata. Sets `out_max_frames_reached`
    // when PocketXP::MaxFramesReached is raised.
    pal::RubyEvalResult eval_protected(const std::string& source,
                                       const std::string& filename,
                                       int line,
                                       bool* out_max_frames_reached = nullptr);

private:
    bool initialized_ = false;
    bool owns_process_vm_ = false;
};

// Unified runtime owning VFS mounts, config, font manager, graphics context,
// Win32API shim dispatcher, and binding hooks to CRubyVm.
class EngineRuntime {
public:
    EngineRuntime(pal::IGraphicsBackend& graphics,
                  pal::IAudioBackend& audio,
                  pal::IInputBackend& input,
                  EngineOptions options = {});
    ~EngineRuntime();

    EngineRuntime(const EngineRuntime&) = delete;
    EngineRuntime& operator=(const EngineRuntime&) = delete;

    // Mounts game path (.pxp, .rgssad/.rgss3a, or directory), parses Game.ini/mkxp.json,
    // initializes backends & GraphicsContext, loads Fonts/*, and binds CRubyVm.
    bool init(CRubyVm& vm, std::string* out_error = nullptr);
    void shutdown();

    // Boots preload script, VFS Ruby shim, mkxp.json preloadScript(s), and Scripts.rxdata.
    ScriptRunResult boot_and_run_scripts();

    // Evaluates arbitrary Ruby source against this engine runtime.
    pal::RubyEvalResult eval(const std::string& source,
                             const std::string& filename = "(eval)",
                             int line = 1);

    // Advances one game frame (checks max_frames, pumps input/audio, composites scene).
    // Returns false when max_frames has been reached.
    bool advance_frame();

    // Resolves and loads a Bitmap from IVfs (TEX_PICA zero-decode for .pxp, else PNG/BMP/GIF).
    std::unique_ptr<rgss::Bitmap> resolve_bitmap(const std::string& logical_path,
                                                 std::string* out_error = nullptr);

    // Resolves and plays audio via IVfs (AUD_ADPCM in-memory, loose files direct, archive fallback).
    bool play_audio(pal::AudioTrackKind track,
                    const std::string& logical_path,
                    int volume = 100,
                    int pitch = 100,
                    std::int64_t pos_ms = 0);
    void stop_audio(pal::AudioTrackKind track);
    void fade_audio(pal::AudioTrackKind track, std::uint32_t duration_ms);
    std::int64_t audio_pos_ms(pal::AudioTrackKind track) const;
    void reset_audio();

    // VFS helpers exposed to Ruby bindings and Win32API shims.
    bool vfs_exists(const std::string& path) const;
    bool vfs_read_bytes(const std::string& path, std::vector<std::uint8_t>& out) const;
    std::vector<vfs::VfsEntry> vfs_list(const std::string& prefix) const;
    std::string save_file_path(const std::string& relative_path) const;
    bool is_archive_mode() const noexcept {
        return loose_mounts_.empty() && (!pxp_mounts_.empty() || !rgssad_mounts_.empty());
    }

    // Optional runtime mounting (System.mount).
    bool mount_archive_or_dir(const std::string& path, std::string* out_error = nullptr);

    // Encodes an RGBA8 image to PNG using libpng.
    static bool write_png_file(const std::string& path,
                               const std::uint8_t* rgba,
                               std::uint32_t width,
                               std::uint32_t height,
                               std::string* out_error = nullptr);
    bool save_screenshot(const std::string& path, std::string* out_error = nullptr);

    // Runtime metadata & state.
    double uptime_seconds() const noexcept;
    std::uint64_t uptime_ms() const noexcept;
    std::uint64_t frame_index() const noexcept { return frame_index_; }
    bool max_frames_reached() const noexcept { return max_frames_reached_; }
    bool is_initialized() const noexcept { return initialized_; }

    const std::string& game_directory() const noexcept { return game_directory_; }
    const std::string& save_directory() const noexcept { return save_directory_; }
    const std::string& window_title() const noexcept { return window_title_; }
    void set_window_title(const std::string& title);

    bool fullscreen() const noexcept { return fullscreen_; }
    void set_fullscreen(bool v) noexcept { fullscreen_ = v; }
    bool show_cursor() const noexcept { return show_cursor_; }
    void set_show_cursor(bool v) noexcept { show_cursor_ = v; }
    double scale() const noexcept { return scale_; }
    void set_scale(double v) noexcept { scale_ = v; }

    void log_message(const std::string& msg);
    void log_warning_once(const std::string& key, const std::string& msg);

    // Subsystem accessors.
    EngineOptions& options() noexcept { return options_; }
    const EngineOptions& options() const noexcept { return options_; }
    // Look up a range-readable archive without bypassing higher-priority loose files.
    std::shared_ptr<const vfs::PxpArchiveVfs> packed_source(const std::string& path,
                                                             vfs::VfsEntry& entry) const;
    vfs::CompositeVfs& vfs() noexcept { return vfs_; }
    const vfs::CompositeVfs& vfs() const noexcept { return vfs_; }
    config::MkxpConfig& mkxp_config() noexcept { return mkxp_config_; }
    const config::MkxpConfig& mkxp_config() const noexcept { return mkxp_config_; }
    config::GameIni& game_ini() noexcept { return game_ini_; }
    const config::GameIni& game_ini() const noexcept { return game_ini_; }
    pal::IGraphicsBackend& graphics_backend() noexcept { return graphics_; }
    pal::IAudioBackend& audio_backend() noexcept { return audio_; }
    pal::IInputBackend& input_backend() noexcept { return input_; }
    rgss::FontManager& font_manager() noexcept { return font_manager_; }
    rgss::GraphicsContext& graphics_context() noexcept { return *gfx_ctx_; }
    compat::Win32ShimDispatcher& win32_dispatcher() noexcept { return *win32_dispatcher_; }
    CRubyVm* ruby_vm() const noexcept { return vm_; }

    // Called from Ruby Input bindings for clipboard and text_input state.
    std::string& clipboard() noexcept { return clipboard_; }
    const std::string& clipboard() const noexcept { return clipboard_; }
    bool text_input_enabled() const noexcept { return text_input_enabled_; }
    void set_text_input_enabled(bool enabled) noexcept { text_input_enabled_ = enabled; }
    void push_text_input(const std::string& text) { text_queue_.push_back(text); }
    std::string pop_text_input();

    // Clears temp audio files materialized from archives on shutdown.
    void clear_temp_audio_files();

    // Tracks last known sample rate per track for pos_ms conversion.
    void set_track_sample_rate(pal::AudioTrackKind track, std::uint32_t rate) noexcept;

    // Called by GraphicsContext reset/rebind helpers.
    void reset_graphics_context();

    // Exposes active loose dir roots so Win32API/Audio can map directly when present.
    std::string resolve_loose_real_path(const std::string& logical_path) const;

    // Periodic autosave (PocketXP::Autosave) state & HUD badge telemetry.
    std::uint32_t autosave_interval_minutes() const noexcept { return autosave_interval_minutes_; }
    void set_autosave_interval_minutes(std::uint32_t minutes) noexcept {
        autosave_interval_minutes_ = minutes;
        autosave_interval_ms_ = static_cast<std::uint64_t>(minutes) * 60000ULL;
    }
    std::uint64_t autosave_interval_ms() const noexcept { return autosave_interval_ms_; }
    void set_autosave_interval_ms(std::uint64_t ms) noexcept {
        autosave_interval_ms_ = ms;
        autosave_interval_minutes_ = static_cast<std::uint32_t>(ms / 60000ULL);
    }
    std::int64_t last_autosave_epoch_s() const noexcept { return last_autosave_epoch_s_; }
    bool autosave_badge_active() const noexcept;
    void notify_autosave_completed() noexcept;
    bool trigger_autosave_now(bool force = false);

    // Native dual-screen (PocketXP::BottomScreen) state and SELECT system-HUD override.
    static constexpr std::uint32_t kBottomScreenWidth = 320;
    static constexpr std::uint32_t kBottomScreenHeight = 240;
    bool supports_bottom_screen() const noexcept { return graphics_.supports_bottom_screen(); }
    bool has_custom_bottom_screen() const noexcept { return has_custom_bottom_screen_; }
    void set_has_custom_bottom_screen(bool present) noexcept {
        has_custom_bottom_screen_ = present;
        bottom_screen_dirty_ = true;
        if (!present) {
            bottom_screen_last_bmp_ = nullptr;
            bottom_screen_last_rev_ = 0;
        }
    }
    bool bottom_screen_system_hud_override() const noexcept {
        return bottom_screen_system_hud_override_;
    }
    void set_bottom_screen_system_hud_override(bool override_active) noexcept {
        bottom_screen_system_hud_override_ = override_active;
        if (!override_active) {
            bottom_screen_dirty_ = true;
        }
    }
    bool bottom_screen_active() const noexcept {
        return supports_bottom_screen() && has_custom_bottom_screen_ &&
               !bottom_screen_system_hud_override_;
    }
    void mark_bottom_screen_dirty() noexcept { bottom_screen_dirty_ = true; }

    // Boot progress callback helper (VFS mount, fonts, script batches, large load_data).
    void report_boot_progress(std::string_view stage, std::size_t current, std::size_t total);

    // Optional YARV bytecode cache (<save_root>/cache/<slug>_iseq.bin) telemetry.
    bool iseq_cache_hit() const noexcept { return iseq_cache_hit_; }
    std::string iseq_cache_path() const;

    // Opt-in drop-in Ruby plugin loader (<plugins_dir>/*.rb and <plugins_dir>/<slug>/*.rb).
    void load_dropin_plugins();
    const std::vector<std::string>& loaded_plugins() const noexcept { return loaded_plugins_; }
    const std::vector<std::string>& plugin_errors() const noexcept { return plugin_errors_; }

private:
    bool mount_game_path(const std::string& path, std::string* out_error);
    void load_project_configs();
    void register_fonts_from_vfs();
    bool install_vfs_ruby_shim();
    void poll_periodic_autosave();
    void sync_custom_bottom_screen();
    bool run_single_script(const std::string& name,
                           const std::string& source,
                           ScriptRunResult& result,
                           std::string* out_final_source = nullptr,
                           int* out_eval_line = nullptr);
    bool run_scripts_rxdata(const std::string& scripts_path, ScriptRunResult& result);
    bool load_tex_pica_bitmap(const std::string& resolved_path,
                              std::unique_ptr<rgss::Bitmap>& out_bmp);

    pal::IGraphicsBackend& graphics_;
    pal::IAudioBackend& audio_;
    pal::IInputBackend& input_;
    EngineOptions options_;

    vfs::CompositeVfs vfs_;
    std::vector<std::unique_ptr<vfs::LooseDirVfs>> loose_mounts_;
    std::vector<std::shared_ptr<vfs::PxpArchiveVfs>> pxp_mounts_;
    std::vector<std::unique_ptr<vfs::RgssadVfs>> rgssad_mounts_;

    config::MkxpConfig mkxp_config_{};
    config::GameIni game_ini_{};
    rgss::FontManager font_manager_{};
    std::unique_ptr<rgss::GraphicsContext> gfx_ctx_;
    compat::Win32ShimHost win32_host_{};
    std::unique_ptr<compat::Win32ShimDispatcher> win32_dispatcher_;
    CRubyVm* vm_ = nullptr;

    std::string game_directory_;
    std::string save_directory_;
    std::string window_title_ = "PocketXP";
    std::string clipboard_;
    std::vector<std::string> text_queue_;
    bool text_input_enabled_ = false;
    bool fullscreen_ = false;
    bool show_cursor_ = true;
    double scale_ = 1.0;

    std::uint64_t start_time_ns_ = 0;
    std::uint64_t frame_index_ = 0;
    bool max_frames_reached_ = false;
    bool initialized_ = false;
    bool audio_inited_ = false;
    bool input_inited_ = false;
    bool graphics_inited_ = false;

    std::uint32_t autosave_interval_minutes_ = 0;
    std::uint64_t autosave_interval_ms_ = 0;
    std::uint64_t last_autosave_uptime_ms_ = 0;
    std::int64_t last_autosave_epoch_s_ = 0;
    std::uint64_t autosave_badge_until_ms_ = 0;
    bool autosave_in_progress_ = false;
    bool has_custom_bottom_screen_ = false;
    bool bottom_screen_system_hud_override_ = false;
    bool bottom_screen_dirty_ = false;
    const rgss::Bitmap* bottom_screen_last_bmp_ = nullptr;
    std::uint64_t bottom_screen_last_rev_ = 0;
    std::vector<std::uint8_t> bottom_screen_scratch_rgba_;
    bool iseq_cache_hit_ = false;
    bool plugins_loaded_ = false;
    std::vector<std::string> loaded_plugins_;
    std::vector<std::string> plugin_errors_;

    std::uint32_t track_sample_rates_[4] = {44100, 44100, 44100, 44100};
    // Double-buffered archive temp files for BGM/BGS/ME to reduce the
    // truncation window across consecutive stream changes while Core 2 opens the new file.
    std::uint8_t stream_tmp_slot_[3] = {0, 0, 0};
    std::string temp_audio_files_[3][2];
    // Bounded LRU (oldest first, capped by count and bytes) of materialized archive SE temp files.
    struct SeTempEntry {
        std::string path;
        std::uint64_t bytes = 0;
    };
    std::vector<SeTempEntry> se_temp_lru_;
    std::uint64_t se_temp_bytes_ = 0;
    // Evicted SE temp paths deferred by one cycle so a queued worker open can complete.
    std::vector<std::string> se_temp_deferred_unlinks_;
    std::vector<std::string> warned_keys_;
};

}  // namespace pocketxp::ruby
