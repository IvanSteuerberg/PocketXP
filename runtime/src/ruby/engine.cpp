// SPDX-License-Identifier: MIT
#include "pocketxp/ruby/engine.hpp"

#include <dirent.h>
#include <png.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

#include "pocketxp/audio/adpcm_stream.hpp"
#include "pocketxp/compat/rgss1_preload.hpp"
#include "pocketxp/compat/ruby18_rewriter.hpp"
#include "ruby_internal.hpp"

namespace pocketxp::ruby {
namespace {

std::uint64_t monotonic_ns() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

std::string lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string file_ext_lower(const std::string& path) {
    const std::size_t dot = path.find_last_of('.');
    const std::size_t sep = path.find_last_of("/\\");
    if (dot == std::string::npos || (sep != std::string::npos && dot < sep)) {
        return {};
    }
    return lower_ascii(path.substr(dot));
}

std::string parent_dir(const std::string& path) {
    const std::size_t sep = path.find_last_of("/\\");
    if (sep == std::string::npos) {
        return ".";
    }
    if (sep == 0) {
        return "/";
    }
    return path.substr(0, sep);
}

std::string join_path(const std::string& base, const std::string& rel) {
    if (base.empty() || base == ".") return rel;
    if (rel.empty()) return base;
    if (base.back() == '/' || base.back() == '\\') return base + rel;
    return base + "/" + rel;
}

bool is_directory(const std::string& path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool is_regular_file(const std::string& path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string strip_extension(const std::string& path);

bool has_archive_extension(const std::string& path) {
    const std::string ext = file_ext_lower(path);
    return ext == ".pxp" || ext == ".rgssad" || ext == ".rgss2a" ||
           ext == ".rgss3a";
}

// Cleans up command-line supplied game paths: surrounding whitespace,
// newlines from shell wrappers, and matched quote characters are stripped.
std::string clean_game_path(const std::string& raw) {
    std::size_t begin = 0;
    std::size_t end = raw.size();
    auto is_space = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    while (begin < end && is_space(static_cast<unsigned char>(raw[begin]))) {
        ++begin;
    }
    while (end > begin && is_space(static_cast<unsigned char>(raw[end - 1]))) {
        --end;
    }
    std::string path = raw.substr(begin, end - begin);
    if (path.size() >= 2 &&
        ((path.front() == '"' && path.back() == '"') ||
         (path.front() == '\'' && path.back() == '\''))) {
        path = path.substr(1, path.size() - 2);
    }
    return path;
}

std::string expand_home_prefix(const std::string& path) {
    if (path.empty() || path[0] != '~') {
        return path;
    }
    if (path.size() > 1 && path[1] != '/' && path[1] != '\\') {
        return path;
    }
    const char* home = std::getenv("HOME");
    if (home == nullptr || *home == '\0') {
        return path;
    }
    return std::string(home) + path.substr(1);
}

// Lexically normalizes separators, duplicate slashes, "." and ".." without
// requiring the target to exist (so missing paths still report cleanly).
std::string normalize_game_path(const std::string& raw) {
    std::string path = raw;
    if (path.find('/') == std::string::npos &&
        path.find('\\') != std::string::npos) {
        for (char& c : path) {
            if (c == '\\') c = '/';
        }
    }
    const bool absolute = !path.empty() && path[0] == '/';
    std::vector<std::string> parts;
    std::size_t i = 0;
    while (i <= path.size()) {
        std::size_t j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        const std::string part = path.substr(i, j - i);
        if (part.empty() || part == ".") {
            // skip
        } else if (part == "..") {
            if (!parts.empty() && parts.back() != "..") {
                parts.pop_back();
            } else if (!absolute) {
                parts.push_back(part);
            }
        } else {
            parts.push_back(part);
        }
        if (j == path.size()) break;
        i = j + 1;
    }
    std::string out = absolute ? "/" : "";
    for (std::size_t k = 0; k < parts.size(); ++k) {
        if (k > 0) out += '/';
        out += parts[k];
    }
    if (out.empty()) {
        out = absolute ? "/" : ".";
    }
    return out;
}

// Finds an existing path even when the caller used different letter casing
// (common when Windows-authored configuration is replayed on a case-sensitive
// filesystem). Walks component by component, preferring an exact match.
bool resolve_case_insensitive(const std::string& normalized,
                              std::string& resolved) {
    if (normalized.empty()) {
        return false;
    }
    const bool absolute = normalized[0] == '/';
    std::string current = absolute ? "/" : "";
    std::size_t i = absolute ? 1 : 0;
    bool saw_component = false;
    while (i < normalized.size()) {
        std::size_t j = normalized.find('/', i);
        if (j == std::string::npos) j = normalized.size();
        const std::string component = normalized.substr(i, j - i);
        if (!component.empty()) {
            const std::string candidate =
                current.empty() ? component
                                : (current == "/" ? "/" + component
                                                  : current + "/" + component);
            struct stat st{};
            if (::stat(candidate.c_str(), &st) == 0) {
                current = candidate;
            } else {
                const std::string base = current.empty() ? "." : current;
                DIR* dir = ::opendir(base.c_str());
                if (dir == nullptr) {
                    return false;
                }
                const std::string needle = lower_ascii(component);
                bool found = false;
                std::string matched;
                while (const dirent* ent = ::readdir(dir)) {
                    const std::string name = ent->d_name;
                    if (name == "." || name == "..") continue;
                    if (lower_ascii(name) != needle) continue;
                    if (name == component) {
                        matched = name;
                        found = true;
                        break;
                    }
                    if (!found) {
                        matched = name;
                        found = true;
                    }
                }
                ::closedir(dir);
                if (!found) {
                    return false;
                }
                if (current.empty()) {
                    current = matched;
                } else if (current == "/") {
                    current = "/" + matched;
                } else {
                    current = current + "/" + matched;
                }
            }
            saw_component = true;
        }
        if (j == normalized.size()) break;
        i = j + 1;
    }
    if (!saw_component) {
        return absolute;
    }
    resolved = current;
    return true;
}

// Resolves a game path against the filesystem using tolerant fallbacks:
// direct match, lexical normalization, case-insensitive component matching,
// and (for archive-like paths) extension discovery.
std::string resolve_game_path(const std::string& raw) {
    std::string cleaned = clean_game_path(raw);
    if (cleaned.empty()) {
        return cleaned;
    }
    cleaned = expand_home_prefix(cleaned);
    std::string normalized = normalize_game_path(cleaned);

    if (is_regular_file(normalized) || is_directory(normalized)) {
        return normalized;
    }

    std::string ci;
    if (resolve_case_insensitive(normalized, ci) &&
        (is_regular_file(ci) || is_directory(ci))) {
        return ci;
    }

    // If the caller omitted the archive extension, try the known ones.
    if (!has_archive_extension(normalized)) {
        for (const char* ext : {".pxp", ".rgssad", ".rgss2a", ".rgss3a"}) {
            const std::string with_ext = normalized + ext;
            if (is_regular_file(with_ext)) {
                return with_ext;
            }
            if (resolve_case_insensitive(with_ext, ci) &&
                is_regular_file(ci)) {
                return ci;
            }
        }
    }

    // If the caller used an archive path but only a sibling directory with the
    // same stem exists, fall back to the directory.
    if (has_archive_extension(normalized)) {
        const std::string stem = strip_extension(normalized);
        if (!stem.empty() && stem != normalized && is_directory(stem)) {
            return stem;
        }
    }

    // Look in the parent directory for an archive sharing the same stem with
    // any known extension (handles differing extension casing/variants).
    const std::string parent = parent_dir(normalized);
    std::string base = normalized;
    const std::size_t sep = base.find_last_of("/\\");
    if (sep != std::string::npos) {
        base = base.substr(sep + 1);
    }
    const std::string base_stem = strip_extension(base);
    DIR* dir = base_stem.empty() ? nullptr : ::opendir(parent.c_str());
    if (dir != nullptr) {
        const std::string stem_lower = lower_ascii(base_stem);
        std::string match;
        while (const dirent* ent = ::readdir(dir)) {
            const std::string name = ent->d_name;
            if (name == "." || name == "..") continue;
            const std::string full = join_path(parent, name);
            if (!is_regular_file(full)) continue;
            if (!has_archive_extension(name)) continue;
            if (lower_ascii(strip_extension(name)) == stem_lower) {
                if (match.empty() || name < match) {
                    match = full;
                }
            }
        }
        ::closedir(dir);
        if (!match.empty()) {
            return match;
        }
    }
    return normalized;
}

void ensure_parent_dirs(const std::string& file_path) {
    std::string cur;
    for (std::size_t i = 0; i < file_path.size(); ++i) {
        const char c = file_path[i];
        if ((c == '/' || c == '\\') && i > 0) {
            cur = file_path.substr(0, i);
            if (!cur.empty() && !(cur.size() == 2 && cur[1] == ':')) {
                ::mkdir(cur.c_str(), 0755);
            }
        }
    }
}

std::string strip_extension(const std::string& path) {
    const std::size_t dot = path.find_last_of('.');
    const std::size_t sep = path.find_last_of("/\\");
    if (dot == std::string::npos || (sep != std::string::npos && dot < sep)) {
        return path;
    }
    return path.substr(0, dot);
}

// Strips a leading UTF-8 BOM and converts CRLF line endings to LF without
// changing the number of lines (so backtraces keep their original numbers).
std::string normalize_script_source(const std::string& source) {
    std::size_t start = 0;
    if (source.size() >= 3 &&
        static_cast<unsigned char>(source[0]) == 0xEF &&
        static_cast<unsigned char>(source[1]) == 0xBB &&
        static_cast<unsigned char>(source[2]) == 0xBF) {
        start = 3;
    }
    std::string out;
    out.reserve(source.size() - start);
    for (std::size_t i = start; i < source.size(); ++i) {
        if (source[i] == '\r' && i + 1 < source.size() && source[i + 1] == '\n') {
            continue;
        }
        out.push_back(source[i]);
    }
    return out;
}

bool line_declares_encoding(const std::string& line) {
    const std::size_t first = line.find_first_not_of(" \t");
    if (first == std::string::npos || line[first] != '#') {
        return false;
    }
    const std::string lowered = lower_ascii(line);
    std::size_t pos = 0;
    while ((pos = lowered.find("coding", pos)) != std::string::npos) {
        const std::size_t after = pos + 6;
        if (after < lowered.size() && (lowered[after] == ':' || lowered[after] == '=')) {
            return true;
        }
        pos = after;
    }
    return false;
}

// Mirrors Ruby's magic comment placement: first line, or second line when the
// first line is a shebang.
bool has_encoding_magic_comment(const std::string& source) {
    const std::size_t first_end = source.find('\n');
    const std::string first_line =
        source.substr(0, first_end == std::string::npos ? source.size() : first_end);
    if (line_declares_encoding(first_line)) {
        return true;
    }
    if (first_line.size() >= 2 && first_line[0] == '#' && first_line[1] == '!' &&
        first_end != std::string::npos) {
        const std::size_t second_start = first_end + 1;
        const std::size_t second_end = source.find('\n', second_start);
        const std::string second_line = source.substr(
            second_start,
            second_end == std::string::npos ? std::string::npos : second_end - second_start);
        if (line_declares_encoding(second_line)) {
            return true;
        }
    }
    return false;
}

// Extracts N from a Ruby SyntaxError message shaped like "...:<N>: Invalid next".
bool extract_invalid_next_line(const std::string& message, int& out_line) {
    const std::string marker = ": Invalid next";
    const std::size_t marker_pos = message.find(marker);
    if (marker_pos == std::string::npos) {
        return false;
    }
    std::size_t begin = marker_pos;
    while (begin > 0 && std::isdigit(static_cast<unsigned char>(message[begin - 1]))) {
        --begin;
    }
    if (begin == marker_pos || begin == 0 || message[begin - 1] != ':') {
        return false;
    }
    int value = 0;
    for (std::size_t i = begin; i < marker_pos; ++i) {
        if (value > 100000000) {
            return false;
        }
        value = value * 10 + (message[i] - '0');
    }
    if (value <= 0) {
        return false;
    }
    out_line = value;
    return true;
}

// Rewrites the first standalone `next` keyword on 1-based `line_number` into
// `return`, skipping string literals and trailing comments. Used as a fallback
// for Ruby 1.8-3.0 scripts that call `next` inside a `def` outside a loop.
bool rewrite_invalid_next_on_line(std::string& script, int line_number) {
    if (line_number <= 0) {
        return false;
    }
    std::size_t line_start = 0;
    int current = 1;
    while (current < line_number) {
        const std::size_t nl = script.find('\n', line_start);
        if (nl == std::string::npos) {
            return false;
        }
        line_start = nl + 1;
        ++current;
    }
    const std::size_t nl = script.find('\n', line_start);
    const std::size_t line_end = (nl == std::string::npos) ? script.size() : nl;

    char quote = 0;
    std::size_t i = line_start;
    while (i < line_end) {
        const char c = script[i];
        if (quote != 0) {
            if (c == '\\' && i + 1 < line_end) {
                i += 2;
                continue;
            }
            if (c == quote) {
                quote = 0;
            }
            ++i;
            continue;
        }
        if (c == '#') {
            break;  // rest of the line is a comment
        }
        if (c == '"' || c == '\'' || c == '`') {
            quote = c;
            ++i;
            continue;
        }
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            std::size_t j = i + 1;
            while (j < line_end &&
                   (std::isalnum(static_cast<unsigned char>(script[j])) || script[j] == '_')) {
                ++j;
            }
            const bool is_next = (j - i == 4) && script.compare(i, 4, "next") == 0;
            const char prev = (i > line_start) ? script[i - 1] : '\0';
            const char following = (j < line_end) ? script[j] : '\0';
            const bool receiver_or_symbol =
                (prev == '.' || prev == ':' || prev == '@' || prev == '$');
            const bool method_suffix = (following == '?' || following == '!' || following == ':');
            if (is_next && !receiver_or_symbol && !method_suffix) {
                script.replace(i, 4, "return");
                return true;
            }
            i = j;
            continue;
        }
        ++i;
    }
    return false;
}

std::string basename_no_ext(const std::string& path) {
    const std::size_t sep = path.find_last_of("/\\");
    const std::string base = (sep == std::string::npos) ? path : path.substr(sep + 1);
    return strip_extension(base);
}

const char* kVfsRubyShim = R"PXP_SHIM(
unless defined?(PocketXP::VfsShimInstalled)
  PocketXP::VfsShimInstalled = true
  require 'stringio'

  module FileTest
    class << self
      alias_method :__pxp_orig_exist?, :exist? unless method_defined?(:__pxp_orig_exist?)
      alias_method :__pxp_orig_file?, :file? unless method_defined?(:__pxp_orig_file?)

      def exist?(path)
        return true if __pxp_orig_exist?(path)
        p = path.to_s
        return PocketXP::Vfs.exist?(p)
      end

      def file?(path)
        return true if __pxp_orig_file?(path)
        p = path.to_s
        return PocketXP::Vfs.exist?(p)
      end
    end
  end

  class File
    class << self
      alias_method :__pxp_orig_exist?, :exist? unless method_defined?(:__pxp_orig_exist?)
      alias_method :__pxp_orig_file?, :file? unless method_defined?(:__pxp_orig_file?)
      alias_method :__pxp_orig_read, :read unless method_defined?(:__pxp_orig_read)
      alias_method :__pxp_orig_binread, :binread unless method_defined?(:__pxp_orig_binread)
      alias_method :__pxp_orig_open, :open unless method_defined?(:__pxp_orig_open)

      def exist?(path)
        return true if __pxp_orig_exist?(path)
        return PocketXP::Vfs.exist?(path.to_s)
      end

      def file?(path)
        return true if __pxp_orig_file?(path)
        return PocketXP::Vfs.exist?(path.to_s)
      end

      def read(path, *args)
        return __pxp_orig_read(path, *args) if __pxp_orig_exist?(path)
        p = path.to_s
        if PocketXP::Vfs.exist?(p)
          data = PocketXP::Vfs.read(p)
          len = args[0]
          off = args[1]
          data = data.byteslice(off || 0, len || data.bytesize) if len || off
          return data
        end
        __pxp_orig_read(path, *args)
      end

      def binread(path, *args)
        return __pxp_orig_binread(path, *args) if __pxp_orig_exist?(path)
        p = path.to_s
        if PocketXP::Vfs.exist?(p)
          data = PocketXP::Vfs.read(p)
          len = args[0]
          off = args[1]
          data = data.byteslice(off || 0, len || data.bytesize) if len || off
          return data
        end
        __pxp_orig_binread(path, *args)
      end

      def open(path, *args, &block)
        p = path.is_a?(String) || path.respond_to?(:to_path) ? path.to_s : nil
        mode = args[0].is_a?(String) ? args[0] : 'r'
        is_read = mode.start_with?('r') && !mode.include?('+')
        if p && is_read && !__pxp_orig_exist?(p) && PocketXP::Vfs.exist?(p)
          io = StringIO.new(PocketXP::Vfs.read(p))
          if block
            begin
              return block.call(io)
            ensure
              io.close unless io.closed?
            end
          end
          return io
        end
        __pxp_orig_open(path, *args, &block)
      end
    end
  end

  class IO
    class << self
      alias_method :__pxp_orig_binread, :binread unless method_defined?(:__pxp_orig_binread)

      def binread(path, *args)
        return __pxp_orig_binread(path, *args) if File.__pxp_orig_exist?(path)
        p = path.to_s
        if PocketXP::Vfs.exist?(p)
          data = PocketXP::Vfs.read(p)
          len = args[0]
          off = args[1]
          data = data.byteslice(off || 0, len || data.bytesize) if len || off
          return data
        end
        __pxp_orig_binread(path, *args)
      end
    end
  end

  if File.respond_to?(:exist?) && !File.respond_to?(:exists?)
    File.singleton_class.send(:alias_method, :exists?, :exist?)
  end
end
)PXP_SHIM";

}  // namespace

EngineRuntime::EngineRuntime(pal::IGraphicsBackend& graphics,
                             pal::IAudioBackend& audio,
                             pal::IInputBackend& input,
                             EngineOptions options)
    : graphics_(graphics),
      audio_(audio),
      input_(input),
      options_(std::move(options)),
      start_time_ns_(monotonic_ns()) {
    window_title_ = "PocketXP";
}

EngineRuntime::~EngineRuntime() { shutdown(); }

bool EngineRuntime::init(CRubyVm& vm, std::string* out_error) {
    if (initialized_) {
        return true;
    }
    vm_ = &vm;
    start_time_ns_ = monotonic_ns();
    frame_index_ = 0;
    max_frames_reached_ = false;

    if (!options_.game_path.empty()) {
        if (!mount_game_path(options_.game_path, out_error)) {
            return false;
        }
    }

    if (!options_.save_dir.empty()) {
        save_directory_ = options_.save_dir;
    } else if (!game_directory_.empty()) {
        save_directory_ = game_directory_;
    } else {
        save_directory_ = ".";
    }

    load_project_configs();

    const std::uint32_t vw = (options_.virtual_width > 0)
                                 ? options_.virtual_width
                                 : static_cast<std::uint32_t>(std::max(1, mkxp_config_.def_screen_w));
    const std::uint32_t vh = (options_.virtual_height > 0)
                                 ? options_.virtual_height
                                 : static_cast<std::uint32_t>(std::max(1, mkxp_config_.def_screen_h));

    if (!graphics_.init(vw, vh)) {
        if (out_error) *out_error = "Failed to initialize graphics backend";
        return false;
    }
    graphics_inited_ = true;

    if (!input_.init()) {
        if (out_error) *out_error = "Failed to initialize input backend";
        return false;
    }
    input_inited_ = true;
    input_.set_virtual_resolution(vw, vh);

    if (!audio_.init()) {
        if (out_error) *out_error = "Failed to initialize audio backend";
        return false;
    }
    audio_inited_ = true;

    gfx_ctx_ = std::make_unique<rgss::GraphicsContext>(graphics_, vw, vh);

    win32_host_ = compat::Win32ShimHost{};
    win32_host_.input = &input_;
    win32_host_.screen_width = vw;
    win32_host_.screen_height = vh;
    win32_host_.save_directory = save_directory_;
    win32_host_.game_directory = game_directory_;
    win32_host_.window_title = window_title_;
    win32_host_.uptime_ms = [this]() { return uptime_ms(); };
    win32_host_.on_add_font = [this](const std::string& p) {
        std::vector<std::uint8_t> bytes;
        if (vfs_read_bytes(p, bytes)) {
            return font_manager_.register_font_memory(basename_no_ext(p), bytes.data(), bytes.size());
        }
        return font_manager_.register_font_file(basename_no_ext(p), p);
    };
    win32_host_.on_remove_font = [this](const std::string& p) {
        font_manager_.unregister_font(basename_no_ext(p));
    };
    win32_host_.on_set_window_title = [this](const std::string& title) { set_window_title(title); };
    win32_host_.on_log_warning = [this](const std::string& msg) { log_message("[Win32API] " + msg); };
    win32_dispatcher_ = std::make_unique<compat::Win32ShimDispatcher>(win32_host_);

    if (options_.auto_load_fonts) {
        register_fonts_from_vfs();
    }

    if (!vm_->initialized()) {
        char arg0_buf[128];
        std::snprintf(arg0_buf, sizeof(arg0_buf), "%s", options_.argv0.c_str());
        char* argv_arr[2] = {arg0_buf, nullptr};
        if (!vm_->init(1, argv_arr)) {
            if (out_error) *out_error = "Failed to initialize CRuby VM";
            return false;
        }
    }
    if (!vm_->bind_engine(this)) {
        if (out_error) *out_error = "Failed to bind RGSS1 Ruby API";
        return false;
    }

    initialized_ = true;
    return true;
}

void EngineRuntime::shutdown() {
    if (vm_) {
        detail::detach_all_scene_objects_for_context(gfx_ctx_.get());
        detail::reset_module_bindings_state();
        vm_->unbind_engine(this);
        vm_ = nullptr;
    }
    gfx_ctx_.reset();
    clear_temp_audio_files();
    if (audio_inited_) {
        audio_.shutdown();
        audio_inited_ = false;
    }
    if (input_inited_) {
        input_.shutdown();
        input_inited_ = false;
    }
    if (graphics_inited_) {
        graphics_.shutdown();
        graphics_inited_ = false;
    }
    vfs_.clear();
    loose_mounts_.clear();
    pxp_mounts_.clear();
    rgssad_mounts_.clear();
    initialized_ = false;
}

bool EngineRuntime::mount_game_path(const std::string& path, std::string* out_error) {
    const std::string resolved = resolve_game_path(path);
    const std::string& target = resolved.empty() ? path : resolved;
    const std::string ext = file_ext_lower(target);
    if (is_regular_file(target)) {
        if (ext == ".pxp") {
            auto pxp = std::make_unique<vfs::PxpArchiveVfs>();
            const vfs::VfsError err = pxp->open(target);
            if (err != vfs::VfsError::Ok) {
                if (out_error) {
                    *out_error = "Failed to open .pxp archive '" + target + "': " + vfs::vfs_error_string(err);
                }
                return false;
            }
            game_directory_ = parent_dir(target);
            vfs_.mount(pxp.get());
            pxp_mounts_.push_back(std::move(pxp));
            return true;
        }
        if (ext == ".rgssad" || ext == ".rgss2a" || ext == ".rgss3a") {
            auto arc = std::make_unique<vfs::RgssadVfs>();
            const vfs::VfsError err = arc->open(target);
            if (err != vfs::VfsError::Ok) {
                if (out_error) {
                    *out_error = "Failed to open RGSSAD archive '" + target + "': " + vfs::vfs_error_string(err);
                }
                return false;
            }
            game_directory_ = parent_dir(target);
            vfs_.mount(arc.get());
            rgssad_mounts_.push_back(std::move(arc));
            return true;
        }
        if (out_error) {
            *out_error = "Unsupported game archive extension: " + target;
        }
        return false;
    }

    if (!is_directory(target)) {
        if (out_error) {
            *out_error = "Game path does not exist: " + target;
        }
        return false;
    }

    game_directory_ = target;

    // Look for a sibling .pxp archive inside the folder first (highest priority),
    // then loose directory files, then any Game.rgssad / Game.rgss3a archive.
    std::vector<std::string> found_pxp;
    std::vector<std::string> found_rgssad;
    if (DIR* dir = ::opendir(target.c_str())) {
        while (const dirent* ent = ::readdir(dir)) {
            const std::string name = ent->d_name;
            if (name == "." || name == "..") continue;
            const std::string full = join_path(target, name);
            if (!is_regular_file(full)) continue;
            const std::string e = file_ext_lower(name);
            if (e == ".pxp") found_pxp.push_back(full);
            else if (e == ".rgssad" || e == ".rgss3a") found_rgssad.push_back(full);
        }
        ::closedir(dir);
    }
    std::sort(found_pxp.begin(), found_pxp.end());
    std::sort(found_rgssad.begin(), found_rgssad.end());

    for (const auto& p : found_pxp) {
        auto pxp = std::make_unique<vfs::PxpArchiveVfs>();
        if (pxp->open(p) == vfs::VfsError::Ok) {
            vfs_.mount(pxp.get());
            pxp_mounts_.push_back(std::move(pxp));
        }
    }

    auto loose = std::make_unique<vfs::LooseDirVfs>();
    const vfs::VfsError err = loose->mount(target);
    if (err != vfs::VfsError::Ok) {
        if (out_error) {
            *out_error = "Failed to mount directory '" + target + "': " + vfs::vfs_error_string(err);
        }
        return false;
    }
    vfs_.mount(loose.get());
    loose_mounts_.push_back(std::move(loose));

    for (const auto& r : found_rgssad) {
        auto arc = std::make_unique<vfs::RgssadVfs>();
        if (arc->open(r) == vfs::VfsError::Ok) {
            vfs_.mount(arc.get());
            rgssad_mounts_.push_back(std::move(arc));
        }
    }
    return true;
}

bool EngineRuntime::mount_archive_or_dir(const std::string& path, std::string* out_error) {
    const std::string resolved = is_directory(path) || is_regular_file(path)
                                     ? path
                                     : join_path(game_directory_, path);
    const std::string ext = file_ext_lower(resolved);
    if (ext == ".pxp") {
        auto pxp = std::make_unique<vfs::PxpArchiveVfs>();
        const vfs::VfsError err = pxp->open(resolved);
        if (err != vfs::VfsError::Ok) {
            if (out_error) *out_error = vfs::vfs_error_string(err);
            return false;
        }
        vfs_.mount(pxp.get());
        pxp_mounts_.push_back(std::move(pxp));
        return true;
    }
    if (ext == ".rgssad" || ext == ".rgss3a") {
        auto arc = std::make_unique<vfs::RgssadVfs>();
        const vfs::VfsError err = arc->open(resolved);
        if (err != vfs::VfsError::Ok) {
            if (out_error) *out_error = vfs::vfs_error_string(err);
            return false;
        }
        vfs_.mount(arc.get());
        rgssad_mounts_.push_back(std::move(arc));
        return true;
    }
    if (is_directory(resolved)) {
        auto loose = std::make_unique<vfs::LooseDirVfs>();
        const vfs::VfsError err = loose->mount(resolved);
        if (err != vfs::VfsError::Ok) {
            if (out_error) *out_error = vfs::vfs_error_string(err);
            return false;
        }
        vfs_.mount(loose.get());
        loose_mounts_.push_back(std::move(loose));
        return true;
    }
    if (out_error) *out_error = "path not found";
    return false;
}

void EngineRuntime::load_project_configs() {
    mkxp_config_ = config::MkxpConfig{};
    game_ini_ = config::GameIni{};

    std::vector<std::uint8_t> bytes;
    if (vfs_read_bytes("mkxp.json", bytes)) {
        const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        std::string err;
        if (!config::parse_mkxp_json(text, mkxp_config_, &err)) {
            log_message("[config] mkxp.json parse warning: " + err);
        }
    }
    if (vfs_read_bytes("Game.ini", bytes)) {
        const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        std::string err;
        if (!config::parse_game_ini(text, game_ini_, &err)) {
            log_message("[config] Game.ini parse warning: " + err);
        }
    }

    if (!mkxp_config_.window_title.empty()) {
        window_title_ = mkxp_config_.window_title;
    } else if (!game_ini_.title.empty()) {
        window_title_ = game_ini_.title;
    }
    if (options_.virtual_width == 0 && mkxp_config_.def_screen_w > 0) {
        options_.virtual_width = static_cast<std::uint32_t>(mkxp_config_.def_screen_w);
    }
    if (options_.virtual_height == 0 && mkxp_config_.def_screen_h > 0) {
        options_.virtual_height = static_cast<std::uint32_t>(mkxp_config_.def_screen_h);
    }

    // Mount any RTP paths referenced in mkxp.json that exist locally.
    for (const auto& rtp : mkxp_config_.rtp) {
        if (!rtp.empty()) {
            mount_archive_or_dir(rtp, nullptr);
        }
    }
}

void EngineRuntime::register_fonts_from_vfs() {
    const auto entries = vfs_.list_prefix("Fonts");
    for (const auto& entry : entries) {
        const std::string ext = file_ext_lower(entry.path);
        if (ext == ".ttf" || ext == ".otf" || ext == ".ttc") {
            std::vector<std::uint8_t> bytes;
            if (vfs_.read_file(entry.path, bytes) == vfs::VfsError::Ok && !bytes.empty()) {
                font_manager_.register_font_memory(basename_no_ext(entry.path),
                                                   bytes.data(), bytes.size());
            }
        }
    }
}

bool EngineRuntime::install_vfs_ruby_shim() {
    if (!options_.enable_vfs_ruby_shim || !vm_) {
        return true;
    }
    const auto res = vm_->eval(kVfsRubyShim, "(pocketxp_vfs_shim)", 1);
    if (!res.ok) {
        log_message("[vfs_shim] failed: " + res.error_class + ": " + res.error_message);
        return false;
    }
    return true;
}

bool EngineRuntime::run_single_script(const std::string& name,
                                      const std::string& source,
                                      ScriptRunResult& result) {
    bool hit_max = false;
    auto eval_once = [&](const std::string& code, int line) {
        return vm_->eval_protected(code, name, line, &hit_max);
    };

    std::string script = normalize_script_source(source);
    int eval_line = 1;
    pal::RubyEvalResult ev = eval_once(script, eval_line);
    bool rewrite_applied = false;
    bool encoding_applied = false;
    int invalid_next_retries = 0;

    // Legacy RGSS1 scripts often ship with CRLF line endings and Ruby 1.8
    // regexes such as /[\x7f-\x9f]/ that CRuby 3.1 rejects under UTF-8.
    // Retry with an ASCII-8BIT magic comment and/or the Ruby 1.8 rewriter,
    // preserving original line numbers for clear backtraces. Scripts written
    // for Ruby 1.8-3.0 may also use `next` inside a `def` outside a loop,
    // which CRuby 3.1 rejects; rewrite that token to `return` in place.
    for (int attempt = 0;
         attempt < 32 && !hit_max && !ev.ok && ev.error_class == "SyntaxError";
         ++attempt) {
        if (ev.error_message.find("invalid multibyte") != std::string::npos &&
            !encoding_applied && !has_encoding_magic_comment(script)) {
            script.insert(0, "# encoding: ascii-8bit\n");
            if (eval_line > 0) {
                --eval_line;  // the magic comment occupies line 0
            }
            encoding_applied = true;
            ev = eval_once(script, eval_line);
            continue;
        }
        if (options_.auto_rewrite_ruby18 &&
            ev.error_message.find("Invalid next") != std::string::npos &&
            invalid_next_retries < 16) {
            int reported_line = 0;
            if (extract_invalid_next_line(ev.error_message, reported_line)) {
                // Convert the file line reported by Ruby back to the 1-based
                // line index in `script` (accounts for a prepended magic line).
                const int script_line = reported_line - eval_line + 1;
                if (rewrite_invalid_next_on_line(script, script_line)) {
                    ++invalid_next_retries;
                    ev = eval_once(script, eval_line);
                    continue;
                }
            }
        }
        if (options_.auto_rewrite_ruby18 && !rewrite_applied) {
            rewrite_applied = true;
            compat::Ruby18Rewriter rewriter;
            const auto rewritten = rewriter.rewrite(script);
            if (rewritten.modified) {
                script = rewritten.code;
                ++result.scripts_rewritten;
                ev = eval_once(script, eval_line);
                continue;
            }
        }
        break;
    }

    if (hit_max) {
        max_frames_reached_ = true;
        result.max_frames_reached = true;
        result.ok = true;
        return false;  // stop executing further scripts
    }
    if (!ev.ok) {
        result.ok = false;
        result.error_class = ev.error_class;
        result.error_message = ev.error_message;
        result.backtrace = ev.backtrace;
        return false;
    }
    ++result.scripts_executed;
    return true;
}

bool EngineRuntime::run_scripts_rxdata(const std::string& scripts_path, ScriptRunResult& result) {
    std::vector<std::uint8_t> raw_rxdata;
    if (!vfs_read_bytes(scripts_path, raw_rxdata)) {
        result.ok = false;
        result.error_class = "Errno::ENOENT";
        result.error_message = "Scripts archive not found: " + scripts_path;
        return false;
    }

    // Use Ruby's Marshal + Zlib to unpack Scripts.rxdata safely into [[name, code], ...].
    VALUE raw_str = rb_str_new(reinterpret_cast<const char*>(raw_rxdata.data()),
                               static_cast<long>(raw_rxdata.size()));
    int state = 0;

    struct UnpackArgs {
        VALUE raw;
        VALUE scripts_arr = Qnil;
    } uargs{raw_str, Qnil};

    auto unpack_body = [](VALUE arg) -> VALUE {
        auto* ua = reinterpret_cast<UnpackArgs*>(arg);
        rb_require("zlib");
        VALUE mMarshal = rb_const_get(rb_cObject, rb_intern("Marshal"));
        VALUE mZlib = rb_const_get(rb_cObject, rb_intern("Zlib"));
        VALUE cInflate = rb_const_get(mZlib, rb_intern("Inflate"));
        VALUE entries = rb_funcall(mMarshal, rb_intern("load"), 1, ua->raw);
        if (TYPE(entries) != T_ARRAY) {
            rb_raise(rb_eTypeError, "Scripts.rxdata must contain an Array");
        }
        VALUE out = rb_ary_new_capa(RARRAY_LEN(entries));
        for (long i = 0; i < RARRAY_LEN(entries); ++i) {
            VALUE row = rb_ary_entry(entries, i);
            if (TYPE(row) != T_ARRAY || RARRAY_LEN(row) < 3) continue;
            VALUE name = rb_ary_entry(row, 1);
            VALUE compressed = rb_ary_entry(row, 2);
            VALUE code = rb_funcall(cInflate, rb_intern("inflate"), 1, compressed);
            rb_enc_associate(code, rb_utf8_encoding());
            VALUE pair = rb_ary_new_from_args(2, name, code);
            rb_ary_push(out, pair);
        }
        ua->scripts_arr = out;
        return out;
    };

    rb_protect(unpack_body, reinterpret_cast<VALUE>(&uargs), &state);
    if (state != 0) {
        VALUE err = rb_errinfo();
        rb_set_errinfo(Qnil);
        result.ok = false;
        result.error_class = "LoadError";
        if (!NIL_P(err)) {
            result.error_message = detail::rb_value_to_utf8_string(
                rb_funcall(err, rb_intern("inspect"), 0));
            VALUE bt = rb_funcall(err, rb_intern("backtrace"), 0);
            if (TYPE(bt) == T_ARRAY) {
                for (long i = 0; i < RARRAY_LEN(bt); ++i) {
                    result.backtrace.push_back(
                        detail::rb_value_to_utf8_string(rb_ary_entry(bt, i)));
                }
            }
        } else {
            result.error_message = "Failed to unpack " + scripts_path;
        }
        return false;
    }

    // Copy unpacked scripts into C++ strings so GC can collect intermediates safely.
    struct ScriptEntry {
        std::string name;
        std::string code;
    };
    std::vector<ScriptEntry> scripts;
    const long count = RARRAY_LEN(uargs.scripts_arr);
    scripts.reserve(static_cast<std::size_t>(count));
    for (long i = 0; i < count; ++i) {
        VALUE pair = rb_ary_entry(uargs.scripts_arr, i);
        const std::string name = detail::rb_value_to_utf8_string(rb_ary_entry(pair, 0));
        const std::string code = detail::rb_value_to_utf8_string(rb_ary_entry(pair, 1));
        scripts.push_back({name.empty() ? ("Section" + std::to_string(i)) : name, code});
    }

    for (const auto& s : scripts) {
        if (!run_single_script(s.name, s.code, result)) {
            return result.max_frames_reached;
        }
    }
    result.ok = true;
    return true;
}

ScriptRunResult EngineRuntime::boot_and_run_scripts() {
    ScriptRunResult result;
    if (!initialized_ || !vm_) {
        result.error_class = "RuntimeError";
        result.error_message = "EngineRuntime is not initialized";
        return result;
    }

    // 1. Built-in RGSS1 compatibility preload script.
    const std::string preload_src(compat::kRgss1PreloadScript);
    if (!run_single_script("(rgss1_preload.rb)", preload_src, result)) {
        return result;
    }

    // 2. Ruby VFS transparency shim.
    if (!install_vfs_ruby_shim()) {
        result.error_class = "RuntimeError";
        result.error_message = "Failed to install VFS Ruby shim";
        return result;
    }

    // 3. Any mkxp.json preloadScript entries.
    for (const auto& ps : mkxp_config_.preload_script) {
        if (ps.empty()) continue;
        std::vector<std::uint8_t> bytes;
        if (!vfs_read_bytes(ps, bytes)) {
            log_message("[preload] missing preloadScript: " + ps);
            continue;
        }
        const std::string src(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (!run_single_script(ps, src, result)) {
            return result;
        }
    }

    // 4. Main Scripts.rxdata bootloader.
    std::string scripts_path = options_.scripts_path_override;
    if (scripts_path.empty()) {
        scripts_path = !game_ini_.scripts.empty() ? game_ini_.scripts : "Data/Scripts.rxdata";
    }
    run_scripts_rxdata(scripts_path, result);
    return result;
}

pal::RubyEvalResult EngineRuntime::eval(const std::string& source,
                                        const std::string& filename,
                                        int line) {
    if (!vm_) {
        return {false, {}, "RuntimeError", "CRubyVm not attached", {}};
    }
    return vm_->eval(source, filename, line);
}

bool EngineRuntime::advance_frame() {
    if (options_.max_frames > 0 && frame_index_ >= options_.max_frames) {
        max_frames_reached_ = true;
        return false;
    }
    if (options_.on_frame) {
        options_.on_frame(frame_index_);
    }
    input_.update();
    detail::mark_input_auto_updated();
    gfx_ctx_->update();
    const double dt = gfx_ctx_->delta();
    audio_.update(dt > 0.0 ? dt : (1.0 / static_cast<double>(std::max<std::uint32_t>(1, gfx_ctx_->frame_rate()))));
    ++frame_index_;
    return true;
}

bool EngineRuntime::load_tex_pica_bitmap(const std::string& resolved_path,
                                         std::unique_ptr<rgss::Bitmap>& out_bmp) {
    for (const auto& pxp : pxp_mounts_) {
        vfs::VfsEntry st{};
        if (pxp->stat(resolved_path, st) != vfs::VfsError::Ok ||
            st.asset_type != vfs::VfsAssetType::TexPica) {
            continue;
        }
        vfs::TexPicaMeta meta{};
        if (pxp->read_tex_pica_meta(resolved_path, meta) != vfs::VfsError::Ok) {
            return false;
        }
        std::vector<std::uint8_t> payload;
        if (pxp->read_file(resolved_path, payload) != vfs::VfsError::Ok) {
            return false;
        }
        pal::TexPicaHeader hdr{};
        hdr.orig_width = meta.orig_width;
        hdr.orig_height = meta.orig_height;
        hdr.page_count = meta.page_count;
        hdr.page_cols = meta.page_cols;
        hdr.page_rows = meta.page_rows;
        hdr.page_stride_x = meta.page_stride_x;
        hdr.page_stride_y = meta.page_stride_y;
        hdr.pixel_format = static_cast<pal::PixelFormat>(static_cast<std::uint8_t>(meta.pixel_format));
        hdr.flags = meta.flags;

        std::vector<pal::TexPageDesc> descs;
        std::vector<std::vector<std::uint8_t>> page_payloads;
        descs.reserve(meta.pages.size());
        page_payloads.reserve(meta.pages.size());
        for (const auto& p : meta.pages) {
            if (p.payload_offset + p.byte_size > payload.size()) {
                return false;
            }
            pal::TexPageDesc d{};
            d.page_w_pot = p.page_w_pot;
            d.page_h_pot = p.page_h_pot;
            d.logical_w = p.logical_w;
            d.logical_h = p.logical_h;
            d.byte_size = p.byte_size;
            descs.push_back(d);

            page_payloads.emplace_back(
                payload.begin() + static_cast<std::ptrdiff_t>(p.payload_offset),
                payload.begin() + static_cast<std::ptrdiff_t>(p.payload_offset + p.byte_size));
        }
        out_bmp = rgss::Bitmap::from_tex_pica(hdr, descs, page_payloads, &graphics_);
        return out_bmp != nullptr;
    }
    return false;
}

std::unique_ptr<rgss::Bitmap> EngineRuntime::resolve_bitmap(const std::string& logical_path,
                                                            std::string* out_error) {
    static const std::vector<std::string> kImageExts = {".png", ".jpg", ".jpeg", ".gif", ".bmp"};
    std::string resolved = vfs_.find_with_extensions(logical_path, kImageExts);
    if (resolved.empty()) {
        resolved = detail::resolve_vfs_packed_alias(*this, logical_path);
    }
    if (resolved.empty()) {
        if (out_error) *out_error = "not found in VFS: " + logical_path;
        return nullptr;
    }

    vfs::VfsEntry st{};
    if (vfs_.stat(resolved, st) == vfs::VfsError::Ok &&
        st.asset_type == vfs::VfsAssetType::TexPica) {
        std::unique_ptr<rgss::Bitmap> tex_bmp;
        if (load_tex_pica_bitmap(resolved, tex_bmp)) {
            return tex_bmp;
        }
    }

    std::vector<std::uint8_t> bytes;
    if (vfs_.read_file(resolved, bytes) != vfs::VfsError::Ok || bytes.empty()) {
        if (out_error) *out_error = "failed to read: " + resolved;
        return nullptr;
    }
    return rgss::Bitmap::load_memory(bytes.data(), bytes.size(), &graphics_, out_error);
}

std::string EngineRuntime::resolve_loose_real_path(const std::string& logical_path) const {
    std::string norm;
    if (!vfs::normalize_vfs_path(logical_path, norm)) {
        return {};
    }
    for (const auto& lm : loose_mounts_) {
        if (!lm->exists(norm)) continue;
        // Walk path components case-insensitively on case-sensitive filesystems.
        std::string cur = lm->root();
        std::size_t pos = 0;
        bool ok = true;
        while (pos < norm.size()) {
            const std::size_t slash = norm.find('/', pos);
            const std::string seg = (slash == std::string::npos)
                                        ? norm.substr(pos)
                                        : norm.substr(pos, slash - pos);
            pos = (slash == std::string::npos) ? norm.size() : (slash + 1);
            std::string match;
            if (DIR* dir = ::opendir(cur.c_str())) {
                while (const dirent* ent = ::readdir(dir)) {
                    if (lower_ascii(ent->d_name) == seg) {
                        match = ent->d_name;
                        break;
                    }
                }
                ::closedir(dir);
            }
            if (match.empty()) {
                ok = false;
                break;
            }
            cur = join_path(cur, match);
        }
        if (ok && is_regular_file(cur)) {
            return cur;
        }
    }
    return {};
}

bool EngineRuntime::play_audio(pal::AudioTrackKind track,
                               const std::string& logical_path,
                               int volume,
                               int pitch,
                               std::int64_t pos_ms) {
    static const std::vector<std::string> kAudioExts = {".ogg", ".wav", ".mp3", ".mid", ".midi"};
    std::string resolved = vfs_.find_with_extensions(logical_path, kAudioExts);
    if (resolved.empty()) {
        resolved = detail::resolve_vfs_packed_alias(*this, logical_path);
    }
    if (resolved.empty()) {
        log_warning_once("audio.missing." + logical_path, "Audio file not found: " + logical_path);
        return false;
    }

    pal::AudioPlayParams params{};
    params.volume = std::clamp(volume, 0, 100);
    params.pitch = std::clamp(pitch, 50, 150);
    const std::uint32_t rate = track_sample_rates_[static_cast<std::size_t>(track)];
    if (pos_ms > 0) {
        params.start_pos_samples = static_cast<std::uint64_t>(pos_ms) * rate / 1000ULL;
    }

    vfs::VfsEntry st{};
    if (vfs_.stat(resolved, st) == vfs::VfsError::Ok &&
        st.asset_type == vfs::VfsAssetType::AudAdpcm) {
        std::vector<std::uint8_t> payload;
        if (vfs_.read_file(resolved, payload) == vfs::VfsError::Ok) {
            pal::AdpcmStreamHeader hdr{};
            std::size_t data_off = 0;
            std::string err;
            if (audio::parse_adpcm_stream(payload.data(), payload.size(), hdr, data_off, &err)) {
                set_track_sample_rate(track, hdr.sample_rate);
                if (pos_ms > 0) {
                    params.start_pos_samples = static_cast<std::uint64_t>(pos_ms) * hdr.sample_rate / 1000ULL;
                }
                return audio_.play_adpcm_stream(track, hdr, payload.data() + data_off,
                                                payload.size() - data_off, params);
            }
            log_warning_once("audio.adpcm." + resolved, "Invalid AUD_ADPCM: " + err);
        }
        return false;
    }

    const std::string ext = file_ext_lower(resolved);
    if (ext == ".mp3" || ext == ".mid" || ext == ".midi") {
        log_warning_once("audio.fmt." + ext, "Audio format currently unsupported: " + ext);
        return false;
    }

    std::string real_path = resolve_loose_real_path(resolved);
    if (real_path.empty()) {
        // Materialize archive-backed raw .wav/.ogg to a per-track temp file for streaming decoders.
        std::vector<std::uint8_t> bytes;
        if (vfs_.read_file(resolved, bytes) != vfs::VfsError::Ok || bytes.empty()) {
            return false;
        }
        const std::size_t ti = static_cast<std::size_t>(track);
        const std::string tmp = join_path(save_directory_,
                                          ".pxp_audio_tmp_" + std::to_string(ti) + ext);
        ensure_parent_dirs(tmp);
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            return false;
        }
        ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        ofs.close();
        if (!temp_audio_files_[ti].empty() && temp_audio_files_[ti] != tmp) {
            std::remove(temp_audio_files_[ti].c_str());
        }
        temp_audio_files_[ti] = tmp;
        real_path = tmp;
    }

    return audio_.play_stream(track, real_path, params);
}

void EngineRuntime::stop_audio(pal::AudioTrackKind track) {
    if (track == pal::AudioTrackKind::SE) {
        audio_.stop_all_se();
    } else {
        audio_.stop(track);
    }
}

void EngineRuntime::fade_audio(pal::AudioTrackKind track, std::uint32_t duration_ms) {
    audio_.fade(track, duration_ms);
}

std::int64_t EngineRuntime::audio_pos_ms(pal::AudioTrackKind track) const {
    const std::uint64_t samples = audio_.position_samples(track);
    const std::uint32_t rate = track_sample_rates_[static_cast<std::size_t>(track)];
    return static_cast<std::int64_t>((samples * 1000ULL) / (rate > 0 ? rate : 44100u));
}

void EngineRuntime::reset_audio() {
    audio_.stop_all_se();
    audio_.stop(pal::AudioTrackKind::BGM);
    audio_.stop(pal::AudioTrackKind::BGS);
    audio_.stop(pal::AudioTrackKind::ME);
}

void EngineRuntime::set_track_sample_rate(pal::AudioTrackKind track, std::uint32_t rate) noexcept {
    if (rate > 0) {
        track_sample_rates_[static_cast<std::size_t>(track)] = rate;
    }
}

void EngineRuntime::clear_temp_audio_files() {
    for (auto& tmp : temp_audio_files_) {
        if (!tmp.empty()) {
            std::remove(tmp.c_str());
            tmp.clear();
        }
    }
}

bool EngineRuntime::vfs_exists(const std::string& path) const { return vfs_.exists(path); }

bool EngineRuntime::vfs_read_bytes(const std::string& path, std::vector<std::uint8_t>& out) const {
    return vfs_.read_file(path, out) == vfs::VfsError::Ok;
}

std::vector<vfs::VfsEntry> EngineRuntime::vfs_list(const std::string& prefix) const {
    return vfs_.list_prefix(prefix);
}

std::string EngineRuntime::save_file_path(const std::string& relative_path) const {
    const std::string full = join_path(save_directory_, relative_path);
    ensure_parent_dirs(full);
    return full;
}

bool EngineRuntime::write_png_file(const std::string& path,
                                   const std::uint8_t* rgba,
                                   std::uint32_t width,
                                   std::uint32_t height,
                                   std::string* out_error) {
    if (!rgba || width == 0 || height == 0) {
        if (out_error) *out_error = "invalid image dimensions";
        return false;
    }
    ensure_parent_dirs(path);
    std::FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) {
        if (out_error) *out_error = "failed to open output PNG: " + path;
        return false;
    }
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) {
        std::fclose(fp);
        if (out_error) *out_error = "png_create_write_struct failed";
        return false;
    }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_write_struct(&png, nullptr);
        std::fclose(fp);
        if (out_error) *out_error = "png_create_info_struct failed";
        return false;
    }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        std::fclose(fp);
        if (out_error) *out_error = "libpng write error";
        return false;
    }
    png_init_io(png, fp);
    png_set_IHDR(png, info, width, height, 8, PNG_COLOR_TYPE_RGBA,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);

    std::vector<png_const_bytep> rows(height);
    for (std::uint32_t y = 0; y < height; ++y) {
        rows[y] = rgba + static_cast<std::size_t>(y) * width * 4U;
    }
    png_write_image(png, const_cast<png_bytepp>(rows.data()));
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    std::fclose(fp);
    return true;
}

bool EngineRuntime::save_screenshot(const std::string& path, std::string* out_error) {
    std::vector<std::uint8_t> rgba;
    std::uint32_t w = 0;
    std::uint32_t h = 0;
    if (!graphics_.snap_to_rgba(rgba, w, h)) {
        if (out_error) *out_error = "graphics backend snap_to_rgba failed";
        return false;
    }
    return write_png_file(path, rgba.data(), w, h, out_error);
}

double EngineRuntime::uptime_seconds() const noexcept {
    const std::uint64_t now = monotonic_ns();
    if (now < start_time_ns_) return 0.0;
    return static_cast<double>(now - start_time_ns_) / 1e9;
}

std::uint64_t EngineRuntime::uptime_ms() const noexcept {
    const std::uint64_t now = monotonic_ns();
    if (now < start_time_ns_) return 0;
    return (now - start_time_ns_) / 1000000ULL;
}

void EngineRuntime::set_window_title(const std::string& title) {
    window_title_ = title;
    win32_host_.window_title = title;
}

void EngineRuntime::log_message(const std::string& msg) {
    if (options_.on_log) {
        options_.on_log(msg);
    } else {
        std::fprintf(stderr, "%s\n", msg.c_str());
    }
}

void EngineRuntime::log_warning_once(const std::string& key, const std::string& msg) {
    if (std::find(warned_keys_.begin(), warned_keys_.end(), key) != warned_keys_.end()) {
        return;
    }
    warned_keys_.push_back(key);
    log_message("[warn] " + msg);
}

std::string EngineRuntime::pop_text_input() {
    if (text_queue_.empty()) {
        return {};
    }
    std::string front = std::move(text_queue_.front());
    text_queue_.erase(text_queue_.begin());
    return front;
}

void EngineRuntime::reset_graphics_context() {
    if (!gfx_ctx_) return;
    detail::detach_all_scene_objects_for_context(gfx_ctx_.get());
    gfx_ctx_ = std::make_unique<rgss::GraphicsContext>(
        graphics_, gfx_ctx_->width(), gfx_ctx_->height());
}

namespace detail {

std::string resolve_vfs_packed_alias(EngineRuntime& eng, const std::string& path) {
    if (eng.vfs_exists(path)) {
        return path;
    }
    const std::string ext = file_ext_lower(path);
    const bool is_img = (ext == ".png" || ext == ".jpg" || ext == ".jpeg" ||
                         ext == ".gif" || ext == ".bmp");
    const bool is_aud = (ext == ".ogg" || ext == ".wav" || ext == ".mp3" ||
                         ext == ".mid" || ext == ".midi");
    if (!is_img && !is_aud) {
        return {};
    }
    const std::string stem = strip_extension(path);
    if (stem.empty() || stem == path) {
        return {};
    }
    vfs::VfsEntry st{};
    if (eng.vfs().stat(stem, st) != vfs::VfsError::Ok) {
        return {};
    }
    if ((is_img && st.asset_type == vfs::VfsAssetType::TexPica) ||
        (is_aud && st.asset_type == vfs::VfsAssetType::AudAdpcm)) {
        return stem;
    }
    return {};
}

}  // namespace detail

}  // namespace pocketxp::ruby
