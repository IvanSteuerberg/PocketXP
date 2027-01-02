// SPDX-License-Identifier: MIT
#include "pocketxp/ruby/engine.hpp"

#include <dirent.h>
#include <png.h>
#include <sys/stat.h>
#ifdef __3DS__
#include <3ds.h>
#include <malloc.h>
#endif

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <chrono>
#include <climits>
#include <new>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <limits>
#include <vector>

#include "pocketxp/audio/adpcm_stream.hpp"
#include "pocketxp/compat/rgss1_preload.hpp"
#include "pocketxp/compat/ruby18_rewriter.hpp"
#include "pocketxp/core/atomic_save.hpp"
#include "ruby_internal.hpp"

namespace pocketxp::ruby {
namespace {

// Upper bounds on materialized archive-backed SE temp files kept on disk.
constexpr std::size_t kMaxArchiveSeTempFiles = 24;
constexpr std::uint64_t kMaxArchiveSeTempBytes = 8ULL * 1024ULL * 1024ULL;

std::uint64_t monotonic_ns() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

std::uint64_t monotonic_ms() noexcept {
    return monotonic_ns() / 1000000ULL;
}

std::string format_mem_snapshot() {
#ifdef __3DS__
    const struct mallinfo mi = ::mallinfo();
    const unsigned long used = static_cast<unsigned long>(static_cast<unsigned int>(mi.uordblks));
    const unsigned long arena = static_cast<unsigned long>(static_cast<unsigned int>(mi.arena));
    const unsigned long lin_free = static_cast<unsigned long>(linearSpaceFree());
    char buf[128];
    std::snprintf(buf, sizeof(buf), "heap=%.2f/%.2fM lin_free=%.2fM",
                  static_cast<double>(used) / (1024.0 * 1024.0),
                  static_cast<double>(arena) / (1024.0 * 1024.0),
                  static_cast<double>(lin_free) / (1024.0 * 1024.0));
    return buf;
#else
    return {};
#endif
}

std::size_t query_gc_count() {
    VALUE mGC = rb_const_get(rb_cObject, rb_intern("GC"));
    VALUE cnt = rb_funcall(mGC, rb_intern("count"), 0);
    return static_cast<std::size_t>(NUM2SIZET(cnt));
}

void log_phase(EngineRuntime& eng, const std::string& msg) {
    if (eng.options().on_log) {
        eng.log_message(msg);
    }
}

std::size_t query_process_heap_bytes() {
#ifdef __3DS__
    const struct mallinfo mi = ::mallinfo();
    return static_cast<std::size_t>(static_cast<unsigned int>(mi.uordblks));
#else
    return 0;
#endif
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

struct VfsStreamState {
    std::shared_ptr<const vfs::PxpArchiveVfs> direct_pxp;
    // Marshal and legacy parsers perform many single-byte reads. Amortize SD seeks.
    static constexpr std::size_t kReadAhead = 16384;
    std::vector<std::uint8_t> cache;
    std::uint64_t cache_offset = 0;
    std::string direct_path;
    std::uint64_t direct_size = 0;
    std::vector<std::uint8_t> data;
#ifdef __3DS__
    std::uint8_t* linear_buf = nullptr;
    std::size_t linear_size = 0;
#endif
    std::uint64_t pos = 0;
    bool closed = false;

    const std::uint8_t* ptr() const noexcept {
#ifdef __3DS__
        if (linear_buf != nullptr) return linear_buf;
#endif
        return data.data();
    }

    std::uint64_t size() const noexcept {
        if (direct_pxp != nullptr) return direct_size;
#ifdef __3DS__
        if (linear_buf != nullptr) return static_cast<std::uint64_t>(linear_size);
#endif
        return static_cast<std::uint64_t>(data.size());
    }

    bool read_bytes(std::uint64_t offset, std::uint8_t* dst, std::size_t len, std::size_t& out_read) {
        out_read = 0;
        const std::uint64_t total = size();
        if (offset >= total || len == 0) return true;
        const std::size_t to_read = static_cast<std::size_t>(std::min<std::uint64_t>(len, total - offset));
        if (direct_pxp != nullptr) {
            if (to_read >= kReadAhead) {
                return direct_pxp->read_slice(direct_path, offset, dst, to_read, out_read) ==
                       vfs::VfsError::Ok && out_read == to_read;
            }
            while (out_read < to_read) {
                const auto cursor = offset + out_read;
                if (cursor < cache_offset || cursor - cache_offset >= cache.size()) {
                    cache_offset = cursor;
                    cache.resize(static_cast<std::size_t>(
                        std::min<std::uint64_t>(kReadAhead, total - cursor)));
                    std::size_t got = 0;
                    if (direct_pxp->read_slice(direct_path, cursor, cache.data(), cache.size(), got) !=
                            vfs::VfsError::Ok || got != cache.size()) {
                        cache.clear();
                        return false;
                    }
                }
                const auto start = static_cast<std::size_t>(cursor - cache_offset);
                const auto n = std::min(to_read - out_read, cache.size() - start);
                ::memcpy(dst + out_read, cache.data() + start, n);
                out_read += n;
            }
            return true;
        }
        ::memcpy(dst, ptr() + static_cast<std::size_t>(offset), to_read);
        out_read = to_read;
        return true;
    }

    void release() noexcept {
        direct_pxp.reset();
        std::vector<std::uint8_t>().swap(cache);
        cache_offset = 0;
        std::string().swap(direct_path);
        direct_size = 0;
#ifdef __3DS__
        if (linear_buf != nullptr) {
            linearFree(linear_buf);
            linear_buf = nullptr;
            linear_size = 0;
        }
#endif
        std::vector<std::uint8_t>().swap(data);
        pos = 0;
        closed = true;
    }
};

void vfs_stream_free(void* ptr) {
    auto* st = static_cast<VfsStreamState*>(ptr);
    if (st) {
        st->release();
        delete st;
    }
}

std::size_t vfs_stream_memsize(const void* ptr) {
    const auto* st = static_cast<const VfsStreamState*>(ptr);
    return sizeof(VfsStreamState) + (st ? st->data.capacity() + st->cache.capacity() : 0);
}

const rb_data_type_t kStreamType = {
    "PocketXP::VfsReadStream",
    {nullptr, vfs_stream_free, vfs_stream_memsize, nullptr, {nullptr}},
    nullptr,
    nullptr,
    RUBY_TYPED_FREE_IMMEDIATELY,
};

VfsStreamState* get_stream_open(VALUE self) {
    VfsStreamState* st = nullptr;
    TypedData_Get_Struct(self, VfsStreamState, &kStreamType, st);
    if (!st || st->closed) {
        rb_raise(rb_eIOError, "closed stream");
    }
    return st;
}

bool open_vfs_stream_state(EngineRuntime* eng, const std::string& path, VfsStreamState& st, bool* out_used_linear = nullptr) {
    if (out_used_linear) *out_used_linear = false;
    st.closed = false;
    st.pos = 0;

    const std::string resolved = detail::resolve_vfs_packed_alias(*eng, path);
    const std::string& target = resolved.empty() ? path : resolved;

    vfs::VfsEntry entry{};
    const auto pxp = eng->packed_source(target, entry);
    if (pxp && entry.compression == vfs::VfsCompression::None && entry.stored_size == entry.size) {
        st.direct_pxp = pxp;
        st.direct_path = target;
        st.direct_size = entry.size;
        return true;
    }

#ifdef __3DS__
    // Keep multi-MiB serialized data out of the fragmented newlib heap.
    if (pxp && entry.size >= 256u * 1024u &&
        static_cast<std::uint64_t>(linearSpaceFree()) >= entry.size + 1024u * 1024u) {
        auto* buf = static_cast<std::uint8_t*>(linearAlloc(static_cast<std::size_t>(entry.size)));
        if (buf) {
            std::size_t actual = 0;
            if (pxp->read_file_into(target, buf, static_cast<std::size_t>(entry.size), actual) ==
                vfs::VfsError::Ok) {
                st.linear_buf = buf;
                st.linear_size = actual;
                if (out_used_linear) *out_used_linear = true;
                return true;
            }
            linearFree(buf);
            return false;
        }
    }
#endif

    return eng->vfs_read_bytes(target, st.data);
}

VALUE vfs_stream_close(VALUE self);

VALUE vfs_stream_open_rb(int argc, VALUE* argv, VALUE) {
    rb_check_arity(argc, 1, 2);
    EngineRuntime* eng = detail::require_engine();
    const std::string p = detail::rb_value_to_utf8_string(argv[0]);
    if (argc >= 2 && !NIL_P(argv[1])) {
        const std::string mode = detail::rb_value_to_utf8_string(argv[1]);
        const bool is_read = (!mode.empty() && mode[0] == 'r' &&
                              mode.find('+') == std::string::npos);
        if (!is_read) {
            rb_raise(rb_eArgError, "PocketXP::VfsReadStream is read-only (mode: %s)", mode.c_str());
        }
    }
    auto st = std::make_unique<VfsStreamState>();
    if (!open_vfs_stream_state(eng, p, *st)) {
        st.reset();
        rb_syserr_fail(ENOENT, p.c_str());
    }
    VALUE stream_klass = rb_const_get(detail::classes().mPocketXP, rb_intern("VfsReadStream"));
    VALUE stream = TypedData_Wrap_Struct(stream_klass, &kStreamType, st.get());
    st.release();
    if (rb_block_given_p()) {
        return rb_ensure(rb_yield, stream, vfs_stream_close, stream);
    }
    return stream;
}

VALUE vfs_stream_read(int argc, VALUE* argv, VALUE self) {
    VfsStreamState* st = get_stream_open(self);
    rb_check_arity(argc, 0, 2);
    const bool read_all = (argc == 0 || NIL_P(argv[0]));
    const long req = read_all ? 0 : NUM2LONG(argv[0]);
    if (req < 0) rb_raise(rb_eArgError, "negative length %ld given", req);
    VALUE out = (argc >= 2 && !NIL_P(argv[1])) ? argv[1] : Qnil;
    if (!NIL_P(out)) {
        Check_Type(out, T_STRING);
        rb_str_modify(out);
    }
    const auto avail = st->pos < st->size() ? st->size() - st->pos : 0;
    const auto n = read_all ? avail : std::min<std::uint64_t>(avail, static_cast<std::uint64_t>(req));
    if (n > static_cast<std::uint64_t>(LONG_MAX)) rb_raise(rb_eRangeError, "VFS read too large");
    if (NIL_P(out)) {
        if (!read_all && req > 0 && !avail) return Qnil;
        out = rb_str_new(nullptr, static_cast<long>(n));
    } else {
        rb_str_resize(out, static_cast<long>(n));
        if (!read_all && req > 0 && !avail) return Qnil;
    }
    if (n > 0) {
        std::size_t got = 0;
        if (!st->read_bytes(st->pos, reinterpret_cast<std::uint8_t*>(RSTRING_PTR(out)),
                            static_cast<std::size_t>(n), got) || got != n) {
            rb_raise(rb_eIOError, "VFS read error");
        }
        st->pos += got;
    }
    return out;
}

VALUE vfs_stream_readpartial(int argc, VALUE* argv, VALUE self) {
    rb_check_arity(argc, 1, 2);
    if (NIL_P(argv[0])) rb_raise(rb_eTypeError, "expected length");
    VALUE out = vfs_stream_read(argc, argv, self);
    if (NIL_P(out)) rb_raise(rb_eEOFError, "end of file reached");
    return out;
}

VALUE vfs_stream_getbyte(VALUE self) {
    VfsStreamState* st = get_stream_open(self);
    if (st->pos >= st->size()) {
        return Qnil;
    }
    std::uint8_t b = 0;
    std::size_t got = 0;
    if (!st->read_bytes(st->pos, &b, 1, got) || got == 0) {
        rb_raise(rb_eIOError, "VFS read error");
    }
    ++st->pos;
    return INT2FIX(static_cast<int>(b));
}

VALUE vfs_stream_readchar(VALUE self) {
    VALUE b = vfs_stream_getbyte(self);
    if (NIL_P(b)) {
        rb_raise(rb_eEOFError, "end of file reached");
    }
    return b;
}

VALUE vfs_stream_gets(int argc, VALUE* argv, VALUE self) {
    VfsStreamState* st = get_stream_open(self);
    VALUE sep_arg = Qnil;
    VALUE limit_arg = Qnil;
    VALUE kw_hash = Qnil;
    const int n_pos = rb_scan_args(argc, argv, "02:", &sep_arg, &limit_arg, &kw_hash);

    bool chomp = false;
    if (!NIL_P(kw_hash)) {
        const ID id_chomp = rb_intern("chomp");
        VALUE chomp_val = Qundef;
        rb_get_kwargs(kw_hash, &id_chomp, 0, 1, &chomp_val);
        if (chomp_val != Qundef) {
            chomp = RTEST(chomp_val);
        }
    }

    bool has_sep = true;
    bool paragraph_mode = false;
    bool default_sep = true;
    std::string sep = "\n";
    bool has_limit = false;
    std::size_t limit = 0;

    if (n_pos >= 1) {
        if (NIL_P(sep_arg)) {
            has_sep = false;
            default_sep = false;
        } else if (RB_INTEGER_TYPE_P(sep_arg)) {
            const long lim = NUM2LONG(sep_arg);
            if (lim < 0) rb_raise(rb_eArgError, "negative limit %ld given", lim);
            has_limit = true;
            limit = static_cast<std::size_t>(lim);
        } else {
            sep = detail::rb_value_to_bytes(sep_arg);
            default_sep = (sep == "\n");
            if (sep.empty()) {
                paragraph_mode = true;
                sep = "\n\n";
            }
        }
    }

    if (n_pos >= 2 && !NIL_P(limit_arg)) {
        const long lim = NUM2LONG(limit_arg);
        if (lim < 0) rb_raise(rb_eArgError, "negative limit %ld given", lim);
        has_limit = true;
        limit = static_cast<std::size_t>(lim);
    }

    if (has_limit && limit == 0) {
        return rb_str_new(nullptr, 0);
    }
    if (st->pos >= st->size()) {
        return Qnil;
    }

    if (paragraph_mode) {
        std::uint8_t b = 0;
        while (st->pos < st->size()) {
            std::size_t got = 0;
            if (!st->read_bytes(st->pos, &b, 1, got) || got == 0) {
                rb_raise(rb_eIOError, "VFS read error");
            }
            if (b != '\n') break;
            ++st->pos;
        }
        if (st->pos >= st->size()) {
            return Qnil;
        }
    }

    std::string line;
    std::uint8_t chunk[256];
    bool matched_sep = false;
    while (st->pos < st->size()) {
        std::size_t req = sizeof(chunk);
        if (has_limit) {
            const std::size_t rem = limit - line.size();
            if (rem == 0) break;
            req = std::min(req, rem);
        }
        std::size_t got = 0;
        if (!st->read_bytes(st->pos, chunk, req, got) || got == 0) {
            std::string().swap(line);
            rb_raise(rb_eIOError, "VFS read error");
        }
        const std::size_t prev_len = line.size();
        line.append(reinterpret_cast<const char*>(chunk), got);
        if (has_sep) {
            const std::size_t search_from =
                (prev_len >= sep.size() - 1) ? (prev_len - (sep.size() - 1)) : 0;
            const std::size_t found = line.find(sep, search_from);
            if (found != std::string::npos) {
                const std::size_t end_pos = found + sep.size();
                const std::size_t consumed = end_pos - prev_len;
                line.resize(end_pos);
                st->pos += consumed;
                matched_sep = true;
                break;
            }
        }
        st->pos += got;
    }

    if (chomp && !line.empty()) {
        if (paragraph_mode) {
            while (!line.empty() && line.back() == '\n') {
                line.pop_back();
            }
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
        } else if (default_sep) {
            if (line.back() == '\n') {
                line.pop_back();
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
            } else if (!matched_sep && line.back() == '\r') {
                line.pop_back();
            }
        } else if (has_sep && matched_sep && line.size() >= sep.size()) {
            line.resize(line.size() - sep.size());
        }
    }
    return rb_str_new(line.data(), static_cast<long>(line.size()));
}

VALUE vfs_stream_eof(VALUE self) {
    VfsStreamState* st = get_stream_open(self);
    return st->pos >= st->size() ? Qtrue : Qfalse;
}

VALUE vfs_stream_pos(VALUE self) {
    VfsStreamState* st = get_stream_open(self);
    return ULL2NUM(static_cast<unsigned long long>(st->pos));
}

VALUE vfs_stream_set_pos(VALUE self, VALUE val) {
    VfsStreamState* st = get_stream_open(self);
    const long long np = NUM2LL(val);
    if (np < 0) rb_raise(rb_eArgError, "negative seek position");
    st->pos = static_cast<std::uint64_t>(np);
    return val;
}

VALUE vfs_stream_seek(int argc, VALUE* argv, VALUE self) {
    VfsStreamState* st = get_stream_open(self);
    rb_check_arity(argc, 1, 2);
    const long long off = NUM2LL(argv[0]);
    const int whence = (argc >= 2 && !NIL_P(argv[1])) ? NUM2INT(argv[1]) : SEEK_SET;
    long long base = 0;
    if (whence == SEEK_CUR) base = static_cast<long long>(st->pos);
    else if (whence == SEEK_END) base = static_cast<long long>(st->size());
    else if (whence != SEEK_SET) rb_syserr_fail(EINVAL, "seek");
    if (off < -base || off > std::numeric_limits<long long>::max() - base) rb_syserr_fail(EINVAL, "seek");
    const long long target = base + off;
    st->pos = static_cast<std::uint64_t>(target);
    return INT2FIX(0);
}

VALUE vfs_stream_rewind(VALUE self) {
    VfsStreamState* st = get_stream_open(self);
    st->pos = 0;
    return INT2FIX(0);
}

VALUE vfs_stream_size(VALUE self) {
    VfsStreamState* st = get_stream_open(self);
    return ULL2NUM(static_cast<unsigned long long>(st->size()));
}

VALUE vfs_stream_self(VALUE self) {
    return self;
}

VALUE vfs_stream_true(VALUE) {
    return Qtrue;
}

VALUE vfs_stream_close(VALUE self) {
    VfsStreamState* st = nullptr;
    TypedData_Get_Struct(self, VfsStreamState, &kStreamType, st);
    if (st) st->release();
    return Qnil;
}

VALUE vfs_stream_closed_p(VALUE self) {
    VfsStreamState* st = nullptr;
    TypedData_Get_Struct(self, VfsStreamState, &kStreamType, st);
    return (!st || st->closed) ? Qtrue : Qfalse;
}

VALUE vfs_stream_each_byte(VALUE self) {
    RETURN_ENUMERATOR(self, 0, 0);
    while (true) {
        VfsStreamState* st = get_stream_open(self);
        if (st->pos >= st->size()) {
            break;
        }
        std::uint8_t b = 0;
        std::size_t got = 0;
        if (!st->read_bytes(st->pos, &b, 1, got) || got == 0) {
            break;
        }
        ++st->pos;
        rb_yield(INT2FIX(b));
    }
    return self;
}

VALUE vfs_stream_each_line(int argc, VALUE* argv, VALUE self) {
    RETURN_ENUMERATOR(self, argc, argv);
    while (true) {
        VALUE line = vfs_stream_gets(argc, argv, self);
        if (NIL_P(line)) {
            break;
        }
        rb_yield(line);
    }
    return self;
}

VALUE vfs_stream_readline(int argc, VALUE* argv, VALUE self) {
    VALUE line = vfs_stream_gets(argc, argv, self);
    if (NIL_P(line)) {
        rb_raise(rb_eEOFError, "end of file reached");
    }
    return line;
}

VALUE vfs_stream_readlines(int argc, VALUE* argv, VALUE self) {
    VALUE arr = rb_ary_new();
    while (true) {
        VALUE line = vfs_stream_gets(argc, argv, self);
        if (NIL_P(line)) {
            break;
        }
        rb_ary_push(arr, line);
    }
    return arr;
}

VALUE streaming_load_data(VALUE, VALUE path) {
    EngineRuntime* eng = detail::require_engine();
    const std::string p = detail::rb_value_to_utf8_string(path);
    const std::uint64_t t0 = monotonic_ms();

    // Check writable save directory first (matching save_data round-trip contract).
    // Stream directly from stdio FILE* with zero extra whole-file heap buffer.
    if (!eng->save_directory().empty() && p.find("..") == std::string::npos) {
        const std::string candidate = join_path(eng->save_directory(), p);
        if (is_regular_file(candidate)) {
            struct stat st_file{};
            const std::uint64_t fbytes =
                (::stat(candidate.c_str(), &st_file) == 0 && st_file.st_size > 0)
                    ? static_cast<std::uint64_t>(st_file.st_size)
                    : 0ULL;
            const bool report_large = (fbytes >= (512ULL * 1024ULL));
            if (report_large) {
                eng->report_boot_progress("Loading data", 0, 2);
            }
            VALUE fpath = rb_str_new(candidate.data(), static_cast<long>(candidate.size()));
            VALUE io = rb_file_open_str(fpath, "rb");
            int state = 0;
            VALUE res = Qnil;
            {
                detail::GcPauseGuard gc_guard(fbytes >= (1024ULL * 1024ULL));
                res = rb_protect(detail::load_rgss_marshal, io, &state);
                gc_guard.restore();
            }
            rb_io_close(io);
            if (state != 0) {
                rb_jump_tag(state);
            }
            if (report_large) {
                eng->report_boot_progress("Loading data", 2, 2);
            }
            return res;
        }
    }

    auto st = std::make_unique<VfsStreamState>();
    bool used_linear = false;
    if (!open_vfs_stream_state(eng, p, *st, &used_linear)) {
        st.reset();
        rb_syserr_fail(ENOENT, p.c_str());
    }
    const std::uint64_t t_read = monotonic_ms();
    const std::uint64_t bytes_size = st->size();
    const bool report_large = (bytes_size >= (512ULL * 1024ULL));
    const bool pause_gc = (bytes_size >= (1024ULL * 1024ULL));
    const bool log_large = (eng->options().on_log && bytes_size >= (256u * 1024u));
    if (report_large) {
        eng->report_boot_progress("Loading data", 0, 2);
    }
    if (pause_gc) {
        // Reclaim transient script/buffer garbage before large Marshal object graphs.
        rb_gc_start();
    }

    VALUE stream_klass = rb_const_get(detail::classes().mPocketXP, rb_intern("VfsReadStream"));
    VALUE stream = TypedData_Wrap_Struct(stream_klass, &kStreamType, st.get());
    VfsStreamState* raw_ptr = st.release();

    std::size_t hp_before = 0;
    if (log_large) {
        hp_before = query_process_heap_bytes();
    }
    int state = 0;
    VALUE res = Qnil;
    {
        detail::GcPauseGuard gc_guard(pause_gc);
        res = rb_protect(detail::load_rgss_marshal, stream, &state);
        gc_guard.restore();
    }
    // Immediately drop the raw serialized buffer before returning or re-raising.
    raw_ptr->release();
    RB_GC_GUARD(stream);
    if (pause_gc && state == 0) {
        // Reclaim transient Marshal buffers and coalesce fragmented Ruby heap pages.
        VALUE mGC = rb_const_get(rb_cObject, rb_intern("GC"));
        rb_gc_start();
        if (rb_respond_to(mGC, rb_intern("compact"))) {
            int cstate = 0;
            rb_protect([](VALUE gc) -> VALUE { return rb_funcall(gc, rb_intern("compact"), 0); },
                       mGC, &cstate);
            if (cstate != 0) {
                rb_set_errinfo(Qnil);
            }
        }
    }

    if (log_large) {
        const std::uint64_t t_done = monotonic_ms();
        const std::size_t hp_after = query_process_heap_bytes();
        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "[prof] load_data '%s' bytes=%llu lin=%d read=%llums marshal=%llums heap_d=%+.2fM gc=%lu %s",
                      p.c_str(),
                      static_cast<unsigned long long>(bytes_size),
                      used_linear ? 1 : 0,
                      static_cast<unsigned long long>(t_read - t0),
                      static_cast<unsigned long long>(t_done - t_read),
                      static_cast<double>(static_cast<long>(hp_after) - static_cast<long>(hp_before)) / (1024.0 * 1024.0),
                      static_cast<unsigned long>(query_gc_count()),
                      format_mem_snapshot().c_str());
        log_phase(*eng, buf);
    }
    if (state != 0) {
        rb_jump_tag(state);
    }
    if (report_large) {
        eng->report_boot_progress("Loading data", 2, 2);
    }
    return res;
}

constexpr std::size_t kStreamTextureBytes = 256u * 1024u;

// Single pages can be read directly into linear RAM on the 3DS.
std::shared_ptr<std::uint8_t> allocate_texture_scratch(std::size_t size) {
    std::shared_ptr<std::uint8_t> bytes;
#ifdef __3DS__
    if (size >= kStreamTextureBytes &&
        static_cast<std::uint64_t>(linearSpaceFree()) >= static_cast<std::uint64_t>(size) + 1024u * 1024u) {
        if (auto* ptr = static_cast<std::uint8_t*>(linearAlloc(size))) {
            bytes.reset(ptr, linearFree);
        }
    }
#endif
    if (!bytes) {
        auto* ptr = static_cast<std::uint8_t*>(std::malloc(size));
        if (!ptr) return {};
        bytes.reset(ptr, std::free);
    }
    return bytes;
}

bool is_safe_relative_overlay_path(const std::string& raw, const std::string& save_dir, std::string& normalized_out) {
    if (raw.empty() || save_dir.empty() || raw.find('\0') != std::string::npos) {
        return false;
    }
    std::string p;
    p.reserve(raw.size());
    for (char ch : raw) {
        const char c = (ch == '\\') ? '/' : ch;
        if (c == '/' && !p.empty() && p.back() == '/') {
            continue;
        }
        p.push_back(c);
    }
    if (p.empty() || p[0] == '/') {
        return false;
    }
    if (p.size() >= 2 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':') {
        return false;
    }
    while (p.size() >= 2 && p[0] == '.' && p[1] == '/') {
        p.erase(0, 2);
    }
    if (p.empty() || p == ".") {
        return false;
    }
    std::size_t i = 0;
    while (i <= p.size()) {
        std::size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        if (j - i == 2 && p[i] == '.' && p[i + 1] == '.') {
            return false;
        }
        if (j == p.size()) break;
        i = j + 1;
    }
    std::string sd = save_dir;
    for (char& ch : sd) {
        if (ch == '\\') ch = '/';
    }
    while (sd.size() >= 2 && sd[0] == '.' && sd[1] == '/') {
        sd.erase(0, 2);
    }
    while (sd.size() > 1 && sd.back() == '/') {
        sd.pop_back();
    }
    if (sd != "." &&
        (p == sd ||
         (p.size() > sd.size() && p.compare(0, sd.size(), sd) == 0 && p[sd.size()] == '/'))) {
        return false;
    }
    normalized_out = std::move(p);
    return true;
}

VALUE pxp_vfs_archive_mode_p(VALUE) {
    EngineRuntime* eng = detail::require_engine();
    return eng->is_archive_mode() ? Qtrue : Qfalse;
}

VALUE pxp_vfs_dir_exist_p(VALUE, VALUE path) {
    EngineRuntime* eng = detail::require_engine();
    std::string norm;
    if (!vfs::normalize_vfs_path(detail::rb_value_to_utf8_string(path), norm) || norm.empty()) {
        return Qfalse;
    }
    while (!norm.empty() && norm.back() == '/') {
        norm.pop_back();
    }
    if (norm.empty()) {
        return Qfalse;
    }
    const std::string prefix = norm + "/";
    const auto entries = eng->vfs_list(prefix);
    return entries.empty() ? Qfalse : Qtrue;
}

VALUE pxp_vfs_save_overlay_path(VALUE, VALUE path) {
    EngineRuntime* eng = detail::require_engine();
    if (!eng->is_archive_mode()) {
        return Qnil;
    }
    const std::string raw = detail::rb_value_to_utf8_string(path);
    std::string rel;
    if (!is_safe_relative_overlay_path(raw, eng->save_directory(), rel)) {
        return Qnil;
    }
    const std::string full = join_path(eng->save_directory(), rel);
    return rb_str_new(full.data(), static_cast<long>(full.size()));
}

VALUE pxp_vfs_ensure_parent_dirs(VALUE, VALUE path) {
    const std::string full = detail::rb_value_to_utf8_string(path);
    if (!full.empty()) {
        ensure_parent_dirs(full);
    }
    return Qnil;
}

VALUE pxp_vfs_protected_save_path_p(VALUE, VALUE path) {
    EngineRuntime* eng = detail::require_engine();
    const std::string p = detail::rb_value_to_utf8_string(path);
    return pocketxp::core::is_protected_save_path(p, eng->save_directory()) ? Qtrue : Qfalse;
}

VALUE pxp_vfs_commit_atomic_save(VALUE, VALUE tmp_path, VALUE target_path) {
    const std::string tmp = detail::rb_value_to_utf8_string(tmp_path);
    const std::string dst = detail::rb_value_to_utf8_string(target_path);
    std::string err;
    if (!pocketxp::core::commit_staged_save_file(
            tmp, dst, pocketxp::core::kDefaultSaveBackups, &err)) {
        if (EngineRuntime* eng = detail::active_engine()) {
            eng->log_message("[atomic_save] commit failed: " + err);
        }
        return Qfalse;
    }
    return Qtrue;
}

VALUE pxp_vfs_write_atomic_save(VALUE, VALUE target_path, VALUE bytes) {
    StringValue(bytes);
    const std::string dst = detail::rb_value_to_utf8_string(target_path);
    std::string err;
    if (!pocketxp::core::write_atomic_with_backups(
            dst, RSTRING_PTR(bytes), static_cast<std::size_t>(RSTRING_LEN(bytes)),
            pocketxp::core::kDefaultSaveBackups, &err)) {
        rb_syserr_fail(EIO, err.empty() ? dst.c_str() : err.c_str());
    }
    return LONG2NUM(RSTRING_LEN(bytes));
}

VALUE pxp_vfs_restore_latest_backup(VALUE, VALUE target_path) {
    const std::string dst = detail::rb_value_to_utf8_string(target_path);
    std::string err;
    return pocketxp::core::restore_latest_save_backup(
               dst, pocketxp::core::kDefaultSaveBackups, &err)
               ? Qtrue
               : Qfalse;
}

VALUE pxp_autosave_interval_minutes(VALUE) {
    return UINT2NUM(detail::require_engine()->autosave_interval_minutes());
}

VALUE pxp_autosave_set_interval_minutes(VALUE, VALUE val) {
    const std::int32_t m = std::max<std::int32_t>(0, detail::rb_to_i32(val));
    detail::require_engine()->set_autosave_interval_minutes(static_cast<std::uint32_t>(m));
    return UINT2NUM(static_cast<std::uint32_t>(m));
}

VALUE pxp_autosave_interval_ms(VALUE) {
    return ULL2NUM(detail::require_engine()->autosave_interval_ms());
}

VALUE pxp_autosave_set_interval_ms(VALUE, VALUE val) {
    const double ms = std::max(0.0, detail::rb_to_double(val));
    detail::require_engine()->set_autosave_interval_ms(static_cast<std::uint64_t>(ms));
    return ULL2NUM(static_cast<std::uint64_t>(ms));
}

VALUE pxp_autosave_last_saved_epoch(VALUE) {
    const std::int64_t ts = detail::require_engine()->last_autosave_epoch_s();
    return (ts > 0) ? LL2NUM(ts) : Qnil;
}

VALUE pxp_autosave_notify_saved(VALUE) {
    detail::require_engine()->notify_autosave_completed();
    return Qtrue;
}

VALUE pxp_autosave_badge_active_p(VALUE) {
    return detail::require_engine()->autosave_badge_active() ? Qtrue : Qfalse;
}

VALUE pxp_autosave_graphics_busy_p(VALUE) {
    const auto& gc = detail::require_engine()->graphics_context();
    return (gc.is_frozen() || gc.is_transitioning()) ? Qtrue : Qfalse;
}

VALUE pxp_loaded_plugins_rb(VALUE) {
    const auto& list = detail::require_engine()->loaded_plugins();
    VALUE arr = rb_ary_new_capa(static_cast<long>(list.size()));
    for (const auto& p : list) {
        VALUE s = rb_str_new(p.data(), static_cast<long>(p.size()));
        rb_enc_associate(s, rb_utf8_encoding());
        rb_ary_push(arr, s);
    }
    return arr;
}

VALUE pxp_plugin_errors_rb(VALUE) {
    const auto& list = detail::require_engine()->plugin_errors();
    VALUE arr = rb_ary_new_capa(static_cast<long>(list.size()));
    for (const auto& e : list) {
        VALUE s = rb_str_new(e.data(), static_cast<long>(e.size()));
        rb_enc_associate(s, rb_utf8_encoding());
        rb_ary_push(arr, s);
    }
    return arr;
}

const char* kAutosaveRubyModule = R"PXP_AUTOSAVE(
module PocketXP
  module Autosave
    @callback = nil

    def self.register(cb = nil, &block)
      @callback = block || cb
      !@callback.nil?
    end

    def self.clear_callback
      @callback = nil
      true
    end

    def self.interval_minutes
      __pxp_interval_minutes
    end

    def self.interval_minutes=(mins)
      __pxp_set_interval_minutes(mins.to_i)
    end

    def self.interval_seconds
      __pxp_interval_ms / 1000.0
    end

    def self.interval_seconds=(secs)
      __pxp_set_interval_ms((secs.to_f * 1000.0).round)
    end

    def self.last_saved_at
      ts = __pxp_last_saved_epoch
      ts ? Time.at(ts) : nil
    end

    def self.badge_active?
      __pxp_badge_active?
    end

    # Generic RGSS1 overworld-idle guard: returns true only on an idle map scene
    # when the player is stationary and no event interpreter, message, battle,
    # menu, transfer, or screen transition is active.
    def self.safe_to_save?
      return false if __pxp_graphics_busy?
      scene = $scene
      return false if scene.nil?
      scene_name = scene.class.name.to_s
      is_map_scene = (scene_name == 'Scene_Map') ||
                     (defined?(::Scene_Map) && scene.is_a?(::Scene_Map))
      return false unless is_map_scene

      if $game_player && $game_player.respond_to?(:moving?) && $game_player.moving?
        return false
      end
      if $game_system
        if $game_system.respond_to?(:save_disabled) && $game_system.save_disabled
          return false
        end
        if $game_system.respond_to?(:map_interpreter)
          interp = $game_system.map_interpreter
          return false if interp && interp.respond_to?(:running?) && interp.running?
        end
      end
      if $game_map && $game_map.respond_to?(:interpreter)
        minterp = $game_map.interpreter
        return false if minterp && minterp.respond_to?(:running?) && minterp.running?
      end
      if $game_temp
        %i[
          message_window_showing in_battle battle_calling menu_calling
          save_calling shop_calling name_calling to_title gameover
          player_transferring
        ].each do |flag|
          return false if $game_temp.respond_to?(flag) && $game_temp.public_send(flag)
        end
      end
      true
    rescue StandardError
      false
    end

    def self.__pxp_default_rgss1_save
      save_dir = (defined?(System) && System.respond_to?(:data_directory)) ? System.data_directory.to_s : ''
      return false if save_dir.empty?
      target = File.join(save_dir, 'Autosave.rxdata')
      if defined?(::Scene_Save)
        begin
          saver = ::Scene_Save.allocate
          if saver.respond_to?(:write_save_data)
            File.open(target, 'wb') { |f| saver.write_save_data(f) }
            return true
          end
        rescue StandardError
        end
      end
      # Fallback generic RGSS1 Marshal snapshot of standard game globals.
      return false if $game_system.nil? && $game_map.nil? && $game_player.nil?
      characters = []
      if $game_party && $game_party.respond_to?(:actors) && $game_party.actors.is_a?(Array)
        $game_party.actors.each do |actor|
          if actor.respond_to?(:character_name) && actor.respond_to?(:character_hue)
            characters << [actor.character_name, actor.character_hue]
          end
        end
      end
      frame_count = (defined?(Graphics) && Graphics.respond_to?(:frame_count)) ? Graphics.frame_count : 0
      File.open(target, 'wb') do |f|
        Marshal.dump(characters, f)
        Marshal.dump(frame_count, f)
        Marshal.dump($game_system, f)
        Marshal.dump($game_switches, f)
        Marshal.dump($game_variables, f)
        Marshal.dump($game_self_switches, f)
        Marshal.dump($game_screen, f)
        Marshal.dump($game_actors, f)
        Marshal.dump($game_party, f)
        Marshal.dump($game_troop, f)
        Marshal.dump($game_map, f)
        Marshal.dump($game_player, f)
      end
      true
    end

    def self.trigger_now(force = false)
      return false unless force || safe_to_save?
      ok = false
      begin
        if @callback
          res = @callback.call
          ok = (res != false)
        else
          ok = __pxp_default_rgss1_save
        end
      rescue Exception => e
        raise if e.is_a?(SystemExit) || e.class.name == 'PocketXP::MaxFramesReached'
        if defined?(PocketXP) && PocketXP.respond_to?(:log)
          PocketXP.log("[autosave] callback error: #{e.class}: #{e.message}")
        end
        return false
      end
      if ok
        __pxp_notify_saved
        true
      else
        false
      end
    end

    def self.__pxp_poll_due
      trigger_now(false)
    end
  end
end
)PXP_AUTOSAVE";

VALUE pxp_bottom_available_p(VALUE) {
    return detail::require_engine()->supports_bottom_screen() ? Qtrue : Qfalse;
}

VALUE pxp_bottom_width(VALUE) {
    return INT2NUM(EngineRuntime::kBottomScreenWidth);
}

VALUE pxp_bottom_height(VALUE) {
    return INT2NUM(EngineRuntime::kBottomScreenHeight);
}

VALUE pxp_bottom_bitmap_get(VALUE self) {
    VALUE bmp = rb_ivar_get(self, rb_intern("@bitmap"));
    return NIL_P(bmp) ? Qnil : bmp;
}

VALUE pxp_bottom_bitmap_set(VALUE self, VALUE val) {
    EngineRuntime* eng = detail::require_engine();
    if (NIL_P(val)) {
        rb_ivar_set(self, rb_intern("@bitmap"), Qnil);
        eng->set_has_custom_bottom_screen(false);
        return Qnil;
    }
    // Validates TypeError on non-Bitmap and RGSSError on disposed Bitmap.
    (void)detail::check_bitmap_not_disposed(val);
    rb_ivar_set(self, rb_intern("@bitmap"), val);
    eng->set_has_custom_bottom_screen(true);
    return val;
}

bool bottom_screen_is_effectively_active(VALUE mBottom, EngineRuntime* eng) {
    if (!eng || !eng->bottom_screen_active()) {
        return false;
    }
    VALUE bmp = rb_ivar_get(mBottom, rb_intern("@bitmap"));
    if (NIL_P(bmp) || !rb_obj_is_kind_of(bmp, detail::classes().cBitmap)) {
        eng->set_has_custom_bottom_screen(false);
        return false;
    }
    detail::BitmapWrap* wrap = detail::get_bitmap_wrap(bmp);
    if (!wrap || !wrap->bmp || wrap->bmp->disposed()) {
        eng->set_has_custom_bottom_screen(false);
        return false;
    }
    return true;
}

VALUE pxp_bottom_active_p(VALUE self) {
    EngineRuntime* eng = detail::require_engine();
    return bottom_screen_is_effectively_active(self, eng) ? Qtrue : Qfalse;
}

VALUE pxp_bottom_system_hud_active_p(VALUE self) {
    EngineRuntime* eng = detail::require_engine();
    return bottom_screen_is_effectively_active(self, eng) ? Qfalse : Qtrue;
}

VALUE pxp_bottom_touch_x(VALUE self) {
    EngineRuntime* eng = detail::require_engine();
    if (!bottom_screen_is_effectively_active(self, eng)) {
        return INT2NUM(0);
    }
    return INT2NUM(eng->input_backend().raw_touch().x);
}

VALUE pxp_bottom_touch_y(VALUE self) {
    EngineRuntime* eng = detail::require_engine();
    if (!bottom_screen_is_effectively_active(self, eng)) {
        return INT2NUM(0);
    }
    return INT2NUM(eng->input_backend().raw_touch().y);
}

VALUE pxp_bottom_touch_pressed_p(VALUE self) {
    EngineRuntime* eng = detail::require_engine();
    if (!bottom_screen_is_effectively_active(self, eng)) {
        return Qfalse;
    }
    return eng->input_backend().raw_touch().pressed ? Qtrue : Qfalse;
}

VALUE pxp_bottom_touch_triggered_p(VALUE self) {
    EngineRuntime* eng = detail::require_engine();
    if (!bottom_screen_is_effectively_active(self, eng)) {
        return Qfalse;
    }
    return eng->input_backend().raw_touch().triggered ? Qtrue : Qfalse;
}

VALUE pxp_bottom_touch_released_p(VALUE self) {
    EngineRuntime* eng = detail::require_engine();
    if (!bottom_screen_is_effectively_active(self, eng)) {
        return Qfalse;
    }
    return eng->input_backend().raw_touch().released ? Qtrue : Qfalse;
}

VALUE pxp_bottom_pulse_button(VALUE self, VALUE btn_val) {
    EngineRuntime* eng = detail::require_engine();
    if (!bottom_screen_is_effectively_active(self, eng)) {
        return Qfalse;
    }
    const std::int32_t raw = detail::rb_to_i32(btn_val);
    if (raw < 0 || raw > 31) {
        return Qfalse;
    }
    eng->input_backend().inject_button_pulse(static_cast<pal::Button>(raw));
    return Qtrue;
}

VALUE pxp_bottom_create_bitmap(VALUE self) {
    VALUE args[2] = {
        INT2NUM(EngineRuntime::kBottomScreenWidth),
        INT2NUM(EngineRuntime::kBottomScreenHeight),
    };
    VALUE bmp = rb_class_new_instance(2, args, detail::classes().cBitmap);
    pxp_bottom_bitmap_set(self, bmp);
    return bmp;
}

const char* kVfsRubyShim = R"PXP_SHIM(
unless defined?(PocketXP::VfsShimInstalled)
  PocketXP::VfsShimInstalled = true
  require 'stringio'

  module PocketXP::Vfs
    def self.__pxp_overlay(path)
      return nil unless path.is_a?(String) || path.respond_to?(:to_path)
      p = path.to_s
      return nil if p.empty?
      save_overlay_path(p)
    end

    def self.__pxp_truncating_write_mode?(mode)
      if mode.is_a?(Integer)
        ((mode & File::WRONLY) != 0 || (mode & File::RDWR) != 0) &&
          (mode & File::TRUNC) != 0 && (mode & File::APPEND) == 0
      elsif mode.is_a?(String)
        mode.start_with?('w')
      else
        false
      end
    end
  end

  module FileTest
    class << self
      alias_method :__pxp_orig_exist?, :exist? unless method_defined?(:__pxp_orig_exist?)
      alias_method :__pxp_orig_file?, :file? unless method_defined?(:__pxp_orig_file?)

      def exist?(path)
        return true if __pxp_orig_exist?(path)
        ov = PocketXP::Vfs.__pxp_overlay(path)
        return true if ov && __pxp_orig_exist?(ov)
        p = path.to_s
        return PocketXP::Vfs.exist?(p)
      end

      def file?(path)
        return true if __pxp_orig_file?(path)
        ov = PocketXP::Vfs.__pxp_overlay(path)
        return true if ov && __pxp_orig_file?(ov)
        p = path.to_s
        return PocketXP::Vfs.exist?(p)
      end
    end
  end

  class Dir
    class << self
      alias_method :__pxp_orig_exist?, :exist? unless method_defined?(:__pxp_orig_exist?)
      alias_method :__pxp_orig_mkdir, :mkdir unless method_defined?(:__pxp_orig_mkdir)

      def exist?(path)
        return true if __pxp_orig_exist?(path)
        ov = PocketXP::Vfs.__pxp_overlay(path)
        return true if ov && __pxp_orig_exist?(ov)
        PocketXP::Vfs.dir_exist?(path.to_s)
      end

      def mkdir(path, *args)
        ov = PocketXP::Vfs.__pxp_overlay(path)
        if ov && !__pxp_orig_exist?(path)
          PocketXP::Vfs.ensure_parent_dirs(ov)
          return __pxp_orig_mkdir(ov, *args)
        end
        __pxp_orig_mkdir(path, *args)
      end
    end
  end

  class File
    class << self
      alias_method :__pxp_orig_exist?, :exist? unless method_defined?(:__pxp_orig_exist?)
      alias_method :__pxp_orig_file?, :file? unless method_defined?(:__pxp_orig_file?)
      alias_method :__pxp_orig_read, :read unless method_defined?(:__pxp_orig_read)
      alias_method :__pxp_orig_binread, :binread unless method_defined?(:__pxp_orig_binread)
      alias_method :__pxp_orig_write, :write unless method_defined?(:__pxp_orig_write)
      alias_method :__pxp_orig_binwrite, :binwrite unless method_defined?(:__pxp_orig_binwrite)
      alias_method :__pxp_orig_open, :open unless method_defined?(:__pxp_orig_open)
      alias_method :__pxp_orig_delete, :delete unless method_defined?(:__pxp_orig_delete)
      alias_method :__pxp_orig_rename, :rename unless method_defined?(:__pxp_orig_rename)

      def exist?(path)
        return true if __pxp_orig_exist?(path)
        ov = PocketXP::Vfs.__pxp_overlay(path)
        return true if ov && __pxp_orig_exist?(ov)
        return PocketXP::Vfs.exist?(path.to_s)
      end

      def file?(path)
        return true if __pxp_orig_file?(path)
        ov = PocketXP::Vfs.__pxp_overlay(path)
        return true if ov && __pxp_orig_file?(ov)
        return PocketXP::Vfs.exist?(path.to_s)
      end

      def read(path, *args)
        return __pxp_orig_read(path, *args) if __pxp_orig_exist?(path)
        ov = PocketXP::Vfs.__pxp_overlay(path)
        return __pxp_orig_read(ov, *args) if ov && __pxp_orig_exist?(ov)
        p = path.to_s
        if PocketXP::Vfs.exist?(p)
          io = PocketXP::VfsReadStream.open(p)
          begin
            len = args[0]
            off = args[1]
            io.seek(off) if off && off != 0
            return io.read(len)
          ensure
            io.close
          end
        end
        __pxp_orig_read(path, *args)
      end

      def binread(path, *args)
        return __pxp_orig_binread(path, *args) if __pxp_orig_exist?(path)
        ov = PocketXP::Vfs.__pxp_overlay(path)
        return __pxp_orig_binread(ov, *args) if ov && __pxp_orig_exist?(ov)
        p = path.to_s
        if PocketXP::Vfs.exist?(p)
          io = PocketXP::VfsReadStream.open(p)
          begin
            len = args[0]
            off = args[1]
            io.seek(off) if off && off != 0
            return io.read(len)
          ensure
            io.close
          end
        end
        __pxp_orig_binread(path, *args)
      end

      def write(path, content, *args, **kwargs)
        p = path.is_a?(String) || path.respond_to?(:to_path) ? path.to_s : nil
        if p && args.empty? && kwargs.empty?
          ov = PocketXP::Vfs.__pxp_overlay(p)
          target = ov || p
          if PocketXP::Vfs.protected_save_path?(target)
            return PocketXP::Vfs.write_atomic_save(target, content.to_s)
          end
          if ov
            PocketXP::Vfs.ensure_parent_dirs(ov)
            return __pxp_orig_write(ov, content)
          end
        end
        __pxp_orig_write(path, content, *args, **kwargs)
      end

      def binwrite(path, content, *args, **kwargs)
        p = path.is_a?(String) || path.respond_to?(:to_path) ? path.to_s : nil
        if p && args.empty? && kwargs.empty?
          ov = PocketXP::Vfs.__pxp_overlay(p)
          target = ov || p
          if PocketXP::Vfs.protected_save_path?(target)
            return PocketXP::Vfs.write_atomic_save(target, content.to_s)
          end
          if ov
            PocketXP::Vfs.ensure_parent_dirs(ov)
            return __pxp_orig_binwrite(ov, content)
          end
        end
        __pxp_orig_binwrite(path, content, *args, **kwargs)
      end

      def open(path, *args, **kwargs, &block)
        p = path.is_a?(String) || path.respond_to?(:to_path) ? path.to_s : nil
        mode = args[0]
        is_read = if mode.is_a?(Integer)
                    (mode & File::WRONLY) == 0 && (mode & File::RDWR) == 0
                  elsif mode.is_a?(String)
                    mode.start_with?('r') && !mode.include?('+')
                  else
                    true
                  end
        if p
          ov = PocketXP::Vfs.__pxp_overlay(p)
          if !is_read
            target = ov || p
            if PocketXP::Vfs.__pxp_truncating_write_mode?(mode) &&
               PocketXP::Vfs.protected_save_path?(target)
              PocketXP::Vfs.ensure_parent_dirs(target)
              tmp = "#{target}.tmp"
              io = kwargs.empty? ? __pxp_orig_open(tmp, *args) : __pxp_orig_open(tmp, *args, **kwargs)
              if block
                committed = false
                begin
                  res = block.call(io)
                  io.flush unless io.closed?
                  io.close unless io.closed?
                  unless PocketXP::Vfs.commit_atomic_save(tmp, target)
                    raise SystemCallError.new("atomic save commit failed: #{target}", Errno::EIO::Errno)
                  end
                  committed = true
                  return res
                ensure
                  begin
                    io.close unless io.closed?
                  rescue StandardError
                  end
                  if !committed && __pxp_orig_exist?(tmp)
                    begin
                      __pxp_orig_delete(tmp)
                    rescue StandardError
                    end
                  end
                end
              else
                io.instance_variable_set(:@__pxp_atomic_tmp, tmp)
                io.instance_variable_set(:@__pxp_atomic_dst, target)
                io.define_singleton_method(:close) do
                  return nil if closed?
                  flush
                  super()
                  unless PocketXP::Vfs.commit_atomic_save(@__pxp_atomic_tmp, @__pxp_atomic_dst)
                    raise SystemCallError.new("atomic save commit failed: #{@__pxp_atomic_dst}", Errno::EIO::Errno)
                  end
                  nil
                end
                return io
              end
            end
            if ov
              PocketXP::Vfs.ensure_parent_dirs(ov)
              return kwargs.empty? ? __pxp_orig_open(ov, *args, &block) : __pxp_orig_open(ov, *args, **kwargs, &block)
            end
          end
          if is_read && !__pxp_orig_exist?(p)
            if ov && __pxp_orig_exist?(ov)
              return kwargs.empty? ? __pxp_orig_open(ov, *args, &block) : __pxp_orig_open(ov, *args, **kwargs, &block)
            end
            if PocketXP::Vfs.exist?(p)
              io = PocketXP::VfsReadStream.open(p)
              if io.size < 65_536
                data = io.read
                io.close
                io = StringIO.new(data)
              end
              if block
                begin
                  return block.call(io)
                ensure
                  io.close unless io.closed?
                end
              end
              return io
            end
          end
        end
        kwargs.empty? ? __pxp_orig_open(path, *args, &block) : __pxp_orig_open(path, *args, **kwargs, &block)
      end

      def delete(*paths)
        mapped = paths.map do |path|
          ov = PocketXP::Vfs.__pxp_overlay(path)
          (ov && !__pxp_orig_exist?(path) && __pxp_orig_exist?(ov)) ? ov : path
        end
        __pxp_orig_delete(*mapped)
      end
      alias_method :unlink, :delete

      def rename(old_path, new_path)
        ov_old = PocketXP::Vfs.__pxp_overlay(old_path)
        ov_new = PocketXP::Vfs.__pxp_overlay(new_path)
        src = (ov_old && !__pxp_orig_exist?(old_path) && __pxp_orig_exist?(ov_old)) ? ov_old : old_path
        dst = (ov_new && !__pxp_orig_exist?(new_path)) ? ov_new : new_path
        PocketXP::Vfs.ensure_parent_dirs(dst) if ov_new && dst == ov_new
        __pxp_orig_rename(src, dst)
      end
    end
  end

  class IO
    class << self
      alias_method :__pxp_orig_binread, :binread unless method_defined?(:__pxp_orig_binread)
      alias_method :__pxp_orig_write, :write unless method_defined?(:__pxp_orig_write)
      alias_method :__pxp_orig_binwrite, :binwrite unless method_defined?(:__pxp_orig_binwrite)

      def binread(path, *args)
        return __pxp_orig_binread(path, *args) if File.__pxp_orig_exist?(path)
        ov = PocketXP::Vfs.__pxp_overlay(path)
        return __pxp_orig_binread(ov, *args) if ov && File.__pxp_orig_exist?(ov)
        p = path.to_s
        if PocketXP::Vfs.exist?(p)
          io = PocketXP::VfsReadStream.open(p)
          begin
            len = args[0]
            off = args[1]
            io.seek(off) if off && off != 0
            return io.read(len)
          ensure
            io.close
          end
        end
        __pxp_orig_binread(path, *args)
      end

      def write(path, content, *args, **kwargs)
        p = path.is_a?(String) || path.respond_to?(:to_path) ? path.to_s : nil
        if p && args.empty? && kwargs.empty?
          ov = PocketXP::Vfs.__pxp_overlay(p)
          target = ov || p
          if PocketXP::Vfs.protected_save_path?(target)
            return PocketXP::Vfs.write_atomic_save(target, content.to_s)
          end
          if ov
            PocketXP::Vfs.ensure_parent_dirs(ov)
            return __pxp_orig_write(ov, content)
          end
        end
        __pxp_orig_write(path, content, *args, **kwargs)
      end

      def binwrite(path, content, *args, **kwargs)
        p = path.is_a?(String) || path.respond_to?(:to_path) ? path.to_s : nil
        if p && args.empty? && kwargs.empty?
          ov = PocketXP::Vfs.__pxp_overlay(p)
          target = ov || p
          if PocketXP::Vfs.protected_save_path?(target)
            return PocketXP::Vfs.write_atomic_save(target, content.to_s)
          end
          if ov
            PocketXP::Vfs.ensure_parent_dirs(ov)
            return __pxp_orig_binwrite(ov, content)
          end
        end
        __pxp_orig_binwrite(path, content, *args, **kwargs)
      end
    end
  end

  if File.respond_to?(:exist?) && !File.respond_to?(:exists?)
    File.singleton_class.send(:alias_method, :exists?, :exist?)
  end
  if Dir.respond_to?(:exist?) && !Dir.respond_to?(:exists?)
    Dir.singleton_class.send(:alias_method, :exists?, :exist?)
  end

  # Mirror modules included into IO (e.g., fgetw/fgetdw binary helpers) onto
  # PocketXP::VfsReadStream so large streamed archive reads share the same API.
  if defined?(PocketXP::VfsReadStream)
    IO.included_modules.each do |mod|
      next if [Enumerable, File::Constants, Kernel].include?(mod)
      next if PocketXP::VfsReadStream.ancestors.include?(mod)
      begin
        PocketXP::VfsReadStream.include(mod)
      rescue TypeError
      end
    end
    class << IO
      unless method_defined?(:__pxp_vfs_stream_orig_include)
        alias_method :__pxp_vfs_stream_orig_include, :include

        def include(*modules)
          res = __pxp_vfs_stream_orig_include(*modules)
          modules.each do |mod|
            next unless mod.is_a?(Module) && !PocketXP::VfsReadStream.ancestors.include?(mod)
            begin
              PocketXP::VfsReadStream.include(mod)
            rescue TypeError
            end
          end
          res
        end
        private :include
      end
    end
  end
end
)PXP_SHIM";

// ============================================================================
// YARV Bytecode Cache (RubyVM::InstructionSequence.to_binary / load_from_binary)
// ============================================================================

constexpr char kIseqCacheMagic[8] = {'P', 'X', 'P', 'I', 'S', 'E', 'Q', '1'};
constexpr std::uint32_t kIseqCacheVersion = 1U;
constexpr std::uint64_t kFnv1a64Offset = 0xcbf29ce484222325ULL;
constexpr std::uint64_t kFnv1a64Prime = 0x100000001b3ULL;

std::uint64_t fnv1a64_update(std::uint64_t h, const void* data, std::size_t len) noexcept {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < len; ++i) {
        h ^= static_cast<std::uint64_t>(bytes[i]);
        h *= kFnv1a64Prime;
    }
    return h;
}

void append_u32_le(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

void append_u64_le(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (unsigned shift = 0; shift < 64U; shift += 8U) {
        out.push_back(static_cast<std::uint8_t>((v >> shift) & 0xFFU));
    }
}

bool read_u32_le(const std::vector<std::uint8_t>& buf, std::size_t& off, std::uint32_t& out) noexcept {
    if (off + 4U > buf.size()) return false;
    out = static_cast<std::uint32_t>(buf[off + 0]) |
          (static_cast<std::uint32_t>(buf[off + 1]) << 8U) |
          (static_cast<std::uint32_t>(buf[off + 2]) << 16U) |
          (static_cast<std::uint32_t>(buf[off + 3]) << 24U);
    off += 4U;
    return true;
}

bool read_u64_le(const std::vector<std::uint8_t>& buf, std::size_t& off, std::uint64_t& out) noexcept {
    if (off + 8U > buf.size()) return false;
    std::uint64_t v = 0;
    for (unsigned i = 0; i < 8U; ++i) {
        v |= static_cast<std::uint64_t>(buf[off + i]) << (i * 8U);
    }
    off += 8U;
    out = v;
    return true;
}

std::string query_ruby_description_abi() {
    int state = 0;
    VALUE desc = rb_protect(
        [](VALUE) -> VALUE {
            if (rb_const_defined(rb_cObject, rb_intern("RUBY_DESCRIPTION"))) {
                return rb_const_get(rb_cObject, rb_intern("RUBY_DESCRIPTION"));
            }
            return Qnil;
        },
        Qnil, &state);
    if (state != 0) {
        rb_set_errinfo(Qnil);
        return {};
    }
    if (TYPE(desc) == T_STRING) {
        return std::string(RSTRING_PTR(desc), static_cast<std::size_t>(RSTRING_LEN(desc)));
    }
    return {};
}

struct IseqCompiledSource {
    std::string name;
    std::string source;
    int eval_line = 1;
};

struct IseqCachedBlob {
    std::string name;
    std::vector<std::uint8_t> binary;
};

bool try_load_iseq_cache_file(const std::string& cache_path,
                              const std::string& expected_ruby_abi,
                              std::uint64_t expected_scripts_hash,
                              std::size_t expected_count,
                              std::vector<IseqCachedBlob>& out_entries) {
    out_entries.clear();
    if (cache_path.empty() || expected_ruby_abi.empty() || expected_count == 0) {
        return false;
    }
    std::ifstream ifs(cache_path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        return false;
    }
    const std::streamoff sz = ifs.tellg();
    if (sz < 36 || sz > 32 * 1024 * 1024) {
        return false;
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) {
        return false;
    }

    // Verify full-file trailing FNV-1a 64-bit checksum before parsing fields.
    std::size_t trailer_off = buf.size() - 8U;
    std::uint64_t stored_checksum = 0;
    if (!read_u64_le(buf, trailer_off, stored_checksum)) {
        return false;
    }
    const std::uint64_t calc_checksum = fnv1a64_update(kFnv1a64Offset, buf.data(), buf.size() - 8U);
    if (stored_checksum != calc_checksum) {
        return false;
    }

    std::size_t off = 0;
    if (std::memcmp(buf.data(), kIseqCacheMagic, sizeof(kIseqCacheMagic)) != 0) {
        return false;
    }
    off += sizeof(kIseqCacheMagic);

    std::uint32_t version = 0;
    std::uint32_t abi_len = 0;
    if (!read_u32_le(buf, off, version) || version != kIseqCacheVersion) {
        return false;
    }
    if (!read_u32_le(buf, off, abi_len) || off + abi_len + 12U > buf.size() - 8U) {
        return false;
    }
    const std::string abi(reinterpret_cast<const char*>(buf.data() + off), abi_len);
    off += abi_len;
    if (abi != expected_ruby_abi) {
        return false;
    }

    std::uint64_t scripts_hash = 0;
    std::uint32_t entry_count = 0;
    if (!read_u64_le(buf, off, scripts_hash) || scripts_hash != expected_scripts_hash) {
        return false;
    }
    if (!read_u32_le(buf, off, entry_count) || entry_count != expected_count) {
        return false;
    }

    out_entries.reserve(entry_count);
    const std::size_t body_end = buf.size() - 8U;
    for (std::uint32_t i = 0; i < entry_count; ++i) {
        std::uint32_t name_len = 0;
        if (!read_u32_le(buf, off, name_len) || off + name_len + 4U > body_end) {
            out_entries.clear();
            return false;
        }
        IseqCachedBlob item;
        item.name.assign(reinterpret_cast<const char*>(buf.data() + off), name_len);
        off += name_len;

        std::uint32_t bin_len = 0;
        if (!read_u32_le(buf, off, bin_len) || bin_len == 0 || off + bin_len > body_end) {
            out_entries.clear();
            return false;
        }
        item.binary.assign(buf.data() + off, buf.data() + off + bin_len);
        off += bin_len;
        out_entries.push_back(std::move(item));
    }

    if (off != body_end) {
        out_entries.clear();
        return false;
    }
    return true;
}

bool write_iseq_cache_file(const std::string& cache_path,
                           const std::string& ruby_abi,
                           std::uint64_t scripts_hash,
                           const std::vector<IseqCompiledSource>& sources) {
    if (cache_path.empty() || ruby_abi.empty() || sources.empty()) {
        return false;
    }

    struct CompileArgs {
        const std::vector<IseqCompiledSource>* sources = nullptr;
        std::vector<IseqCachedBlob>* out = nullptr;
    };
    std::vector<IseqCachedBlob> blobs;
    blobs.reserve(sources.size());
    CompileArgs cargs{&sources, &blobs};

    int state = 0;
    rb_protect(
        [](VALUE arg) -> VALUE {
            auto* ca = reinterpret_cast<CompileArgs*>(arg);
            VALUE cRubyVM = rb_const_get(rb_cObject, rb_intern("RubyVM"));
            VALUE cISeq = rb_const_get(cRubyVM, rb_intern("InstructionSequence"));
            ID id_compile = rb_intern("compile");
            ID id_to_binary = rb_intern("to_binary");
            for (const auto& entry : *ca->sources) {
                VALUE v_src = rb_str_new(entry.source.data(), static_cast<long>(entry.source.size()));
                rb_enc_associate(v_src, rb_utf8_encoding());
                VALUE v_name = rb_str_new(entry.name.data(), static_cast<long>(entry.name.size()));
                rb_enc_associate(v_name, rb_utf8_encoding());
                VALUE iseq = rb_funcall(cISeq, id_compile, 4, v_src, v_name, v_name, INT2NUM(entry.eval_line));
                VALUE bin = rb_funcall(iseq, id_to_binary, 0);
                StringValue(bin);
                if (RSTRING_LEN(bin) <= 0) {
                    rb_raise(rb_eRuntimeError, "empty instruction sequence binary");
                }
                IseqCachedBlob blob;
                blob.name = entry.name;
                blob.binary.assign(reinterpret_cast<const std::uint8_t*>(RSTRING_PTR(bin)),
                                   reinterpret_cast<const std::uint8_t*>(RSTRING_PTR(bin)) +
                                       static_cast<std::size_t>(RSTRING_LEN(bin)));
                ca->out->push_back(std::move(blob));
            }
            return Qtrue;
        },
        reinterpret_cast<VALUE>(&cargs), &state);
    if (state != 0) {
        rb_set_errinfo(Qnil);
        return false;
    }

    std::vector<std::uint8_t> file_bytes;
    file_bytes.reserve(64U + ruby_abi.size() + blobs.size() * 256U);
    file_bytes.insert(file_bytes.end(), kIseqCacheMagic, kIseqCacheMagic + sizeof(kIseqCacheMagic));
    append_u32_le(file_bytes, kIseqCacheVersion);
    append_u32_le(file_bytes, static_cast<std::uint32_t>(ruby_abi.size()));
    file_bytes.insert(file_bytes.end(),
                      reinterpret_cast<const std::uint8_t*>(ruby_abi.data()),
                      reinterpret_cast<const std::uint8_t*>(ruby_abi.data()) + ruby_abi.size());
    append_u64_le(file_bytes, scripts_hash);
    append_u32_le(file_bytes, static_cast<std::uint32_t>(blobs.size()));
    for (const auto& blob : blobs) {
        append_u32_le(file_bytes, static_cast<std::uint32_t>(blob.name.size()));
        file_bytes.insert(file_bytes.end(),
                          reinterpret_cast<const std::uint8_t*>(blob.name.data()),
                          reinterpret_cast<const std::uint8_t*>(blob.name.data()) + blob.name.size());
        append_u32_le(file_bytes, static_cast<std::uint32_t>(blob.binary.size()));
        file_bytes.insert(file_bytes.end(), blob.binary.begin(), blob.binary.end());
    }
    const std::uint64_t checksum = fnv1a64_update(kFnv1a64Offset, file_bytes.data(), file_bytes.size());
    append_u64_le(file_bytes, checksum);

    ensure_parent_dirs(cache_path);
    std::string err;
    return pocketxp::core::write_atomic_with_backups(
        cache_path, file_bytes.data(), file_bytes.size(), /*max_backups=*/0, &err);
}

bool can_safely_pause_gc() noexcept {
#ifdef __3DS__
    if (linearSpaceFree() < (4ULL * 1024ULL * 1024ULL)) {
        return false;
    }
    const struct mallinfo mi = ::mallinfo();
    const std::size_t used = static_cast<std::size_t>(static_cast<unsigned int>(mi.uordblks));
    const std::size_t app_mem = static_cast<std::size_t>(osGetMemRegionSize(MEMREGION_APPLICATION));
    if (used > (256ULL * 1024ULL * 1024ULL)) {
        return false;
    }
    return app_mem > used + (16ULL * 1024ULL * 1024ULL);
#else
    return true;
#endif
}

}  // namespace

namespace detail {

GcPauseGuard::GcPauseGuard(bool enable) noexcept {
    if (!enable || !can_safely_pause_gc()) {
        return;
    }
    VALUE was_disabled = rb_gc_disable();
    if (!RTEST(was_disabled)) {
        should_reenable_ = true;
    }
}

GcPauseGuard::~GcPauseGuard() {
    restore();
}

void GcPauseGuard::restore() noexcept {
    if (should_reenable_) {
        should_reenable_ = false;
        rb_gc_enable();
    }
}

}  // namespace detail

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
    iseq_cache_hit_ = false;

    report_boot_progress("Mounting archive", 0, 4);
    if (!options_.game_path.empty()) {
        const std::uint64_t t0 = monotonic_ms();
        if (!mount_game_path(options_.game_path, out_error)) {
            return false;
        }
        std::size_t pxp_entries = 0;
        for (const auto& pxp : pxp_mounts_) pxp_entries += pxp->entry_count();
        char buf[192];
        std::snprintf(buf, sizeof(buf), "[prof] vfs_mount=%llums pxp_mounts=%lu pxp_entries=%lu %s",
                      static_cast<unsigned long long>(monotonic_ms() - t0),
                      static_cast<unsigned long>(pxp_mounts_.size()),
                      static_cast<unsigned long>(pxp_entries),
                      format_mem_snapshot().c_str());
        log_phase(*this, buf);
    }
    report_boot_progress("Mounting archive", 1, 4);

    if (!options_.save_dir.empty()) {
        save_directory_ = options_.save_dir;
    } else if (!game_directory_.empty()) {
        save_directory_ = game_directory_;
    } else {
        save_directory_ = ".";
    }
    while (save_directory_.size() > 1 &&
           (save_directory_.back() == '/' || save_directory_.back() == '\\') &&
           save_directory_[save_directory_.size() - 2] != ':') {
        save_directory_.pop_back();
    }
    if (!save_directory_.empty() && save_directory_ != ".") {
        ensure_parent_dirs(save_directory_ + "/.");
    }

    {
        const std::uint64_t t0 = monotonic_ms();
        load_project_configs();
        char buf[160];
        std::snprintf(buf, sizeof(buf), "[prof] configs=%llums %s",
                      static_cast<unsigned long long>(monotonic_ms() - t0),
                      format_mem_snapshot().c_str());
        log_phase(*this, buf);
    }

    const std::uint32_t vw = (options_.virtual_width > 0)
                                 ? options_.virtual_width
                                 : static_cast<std::uint32_t>(std::max(1, mkxp_config_.def_screen_w));
    const std::uint32_t vh = (options_.virtual_height > 0)
                                 ? options_.virtual_height
                                 : static_cast<std::uint32_t>(std::max(1, mkxp_config_.def_screen_h));

    const std::uint64_t t_backends = monotonic_ms();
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
    report_boot_progress("Initializing hardware", 2, 4);
    {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "[prof] backends=%llums %s",
                      static_cast<unsigned long long>(monotonic_ms() - t_backends),
                      format_mem_snapshot().c_str());
        log_phase(*this, buf);
    }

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
        report_boot_progress("Loading fonts", 3, 4);
        const std::uint64_t t0 = monotonic_ms();
        register_fonts_from_vfs();
        char buf[160];
        std::snprintf(buf, sizeof(buf), "[prof] fonts_load=%llums %s",
                      static_cast<unsigned long long>(monotonic_ms() - t0),
                      format_mem_snapshot().c_str());
        log_phase(*this, buf);
    }

    report_boot_progress("Initializing Ruby VM", 4, 4);
    const std::uint64_t t_vm = monotonic_ms();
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

    // Bind PocketXP::Autosave and drop-in plugin diagnostics so they are
    // available immediately after init() (both for boot_and_run_scripts and eval).
    autosave_interval_minutes_ = options_.autosave_interval_minutes;
    autosave_interval_ms_ = static_cast<std::uint64_t>(options_.autosave_interval_minutes) * 60000ULL;
    last_autosave_uptime_ms_ = uptime_ms();
    last_autosave_epoch_s_ = 0;
    autosave_badge_until_ms_ = 0;
    autosave_in_progress_ = false;
    has_custom_bottom_screen_ = false;
    bottom_screen_system_hud_override_ = false;
    bottom_screen_dirty_ = false;
    bottom_screen_last_bmp_ = nullptr;
    bottom_screen_last_rev_ = 0;
    iseq_cache_hit_ = false;
    plugins_loaded_ = false;
    loaded_plugins_.clear();
    plugin_errors_.clear();

    {
        VALUE mPxp = detail::classes().mPocketXP;
        if (!NIL_P(mPxp)) {
            pxp_define_module_function(mPxp, "loaded_plugins", pxp_loaded_plugins_rb, 0);
            pxp_define_module_function(mPxp, "plugin_errors", pxp_plugin_errors_rb, 0);

            VALUE mAuto = rb_define_module_under(mPxp, "Autosave");
            pxp_define_module_function(mAuto, "__pxp_interval_minutes", pxp_autosave_interval_minutes, 0);
            pxp_define_module_function(mAuto, "__pxp_set_interval_minutes", pxp_autosave_set_interval_minutes, 1);
            pxp_define_module_function(mAuto, "__pxp_interval_ms", pxp_autosave_interval_ms, 0);
            pxp_define_module_function(mAuto, "__pxp_set_interval_ms", pxp_autosave_set_interval_ms, 1);
            pxp_define_module_function(mAuto, "__pxp_last_saved_epoch", pxp_autosave_last_saved_epoch, 0);
            pxp_define_module_function(mAuto, "__pxp_notify_saved", pxp_autosave_notify_saved, 0);
            pxp_define_module_function(mAuto, "__pxp_badge_active?", pxp_autosave_badge_active_p, 0);
            pxp_define_module_function(mAuto, "__pxp_graphics_busy?", pxp_autosave_graphics_busy_p, 0);

            VALUE mBottom = rb_define_module_under(mPxp, "BottomScreen");
            rb_ivar_set(mBottom, rb_intern("@bitmap"), Qnil);
            pxp_define_singleton_method(mBottom, "available?", pxp_bottom_available_p, 0);
            pxp_define_singleton_method(mBottom, "width", pxp_bottom_width, 0);
            pxp_define_singleton_method(mBottom, "height", pxp_bottom_height, 0);
            pxp_define_singleton_method(mBottom, "bitmap", pxp_bottom_bitmap_get, 0);
            pxp_define_singleton_method(mBottom, "bitmap=", pxp_bottom_bitmap_set, 1);
            pxp_define_singleton_method(mBottom, "create_bitmap", pxp_bottom_create_bitmap, 0);
            pxp_define_singleton_method(mBottom, "active?", pxp_bottom_active_p, 0);
            pxp_define_singleton_method(mBottom, "system_hud_active?", pxp_bottom_system_hud_active_p, 0);
            pxp_define_singleton_method(mBottom, "touch_x", pxp_bottom_touch_x, 0);
            pxp_define_singleton_method(mBottom, "touch_y", pxp_bottom_touch_y, 0);
            pxp_define_singleton_method(mBottom, "touch_pressed?", pxp_bottom_touch_pressed_p, 0);
            pxp_define_singleton_method(mBottom, "touch_triggered?", pxp_bottom_touch_triggered_p, 0);
            pxp_define_singleton_method(mBottom, "touch_released?", pxp_bottom_touch_released_p, 0);
            pxp_define_singleton_method(mBottom, "pulse_button", pxp_bottom_pulse_button, 1);
        }
        const auto ares = vm_->eval(kAutosaveRubyModule, "(pocketxp_autosave)", 1);
        if (!ares.ok) {
            log_message("[autosave] init warning: " + ares.error_class + ": " + ares.error_message);
        }
    }

    {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "[prof] ruby_vm_init_bind=%llums %s",
                      static_cast<unsigned long long>(monotonic_ms() - t_vm),
                      format_mem_snapshot().c_str());
        log_phase(*this, buf);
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
    if (audio_inited_) {
        audio_.shutdown();
        audio_inited_ = false;
    }
    // Remove temp files only after the audio backend worker has stopped so it
    // never reads an unlinked file or races with cleanup on shutdown.
    clear_temp_audio_files();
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
    autosave_in_progress_ = false;
    has_custom_bottom_screen_ = false;
    bottom_screen_system_hud_override_ = false;
    bottom_screen_dirty_ = false;
    bottom_screen_last_bmp_ = nullptr;
    bottom_screen_last_rev_ = 0;
    bottom_screen_scratch_rgba_.clear();
    plugins_loaded_ = false;
    initialized_ = false;
}

std::shared_ptr<const vfs::PxpArchiveVfs> EngineRuntime::packed_source(
    const std::string& path, vfs::VfsEntry& entry) const {
    const vfs::IVfs* source = nullptr;
    if (vfs_.stat_with_source(path, entry, source) == vfs::VfsError::Ok) {
        for (const auto& pxp : pxp_mounts_) {
            if (source == pxp.get()) return pxp;
        }
    }
    return {};
}

bool EngineRuntime::mount_game_path(const std::string& path, std::string* out_error) {
    const std::string resolved = resolve_game_path(path);
    const std::string& target = resolved.empty() ? path : resolved;
    const std::string ext = file_ext_lower(target);
    if (is_regular_file(target)) {
        if (ext == ".pxp") {
            auto pxp = std::make_shared<vfs::PxpArchiveVfs>();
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
        auto pxp = std::make_shared<vfs::PxpArchiveVfs>();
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
        auto pxp = std::make_shared<vfs::PxpArchiveVfs>();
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
    // Install lightweight C-backed streaming reader & streaming load_data() to avoid
    // duplicating multi-megabyte .rxdata buffers across C++ vector + Ruby String + StringIO.
    VALUE mPxp = detail::classes().mPocketXP;
    if (!NIL_P(mPxp)) {
        if (!rb_const_defined(mPxp, rb_intern("VfsReadStream"))) {
            VALUE cStream = rb_define_class_under(mPxp, "VfsReadStream", rb_cObject);
            rb_undef_alloc_func(cStream);
            pxp_define_singleton_method(cStream, "open", vfs_stream_open_rb, -1);
            pxp_define_method(cStream, "read", vfs_stream_read, -1);
            pxp_define_method(cStream, "readpartial", vfs_stream_readpartial, -1);
            pxp_define_method(cStream, "getbyte", vfs_stream_getbyte, 0);
            pxp_define_method(cStream, "getc", vfs_stream_getbyte, 0);
            pxp_define_method(cStream, "readbyte", vfs_stream_readchar, 0);
            pxp_define_method(cStream, "readchar", vfs_stream_readchar, 0);
            pxp_define_method(cStream, "each_byte", vfs_stream_each_byte, 0);
            pxp_define_method(cStream, "gets", vfs_stream_gets, -1);
            pxp_define_method(cStream, "readline", vfs_stream_readline, -1);
            pxp_define_method(cStream, "readlines", vfs_stream_readlines, -1);
            pxp_define_method(cStream, "each_line", vfs_stream_each_line, -1);
            pxp_define_method(cStream, "each", vfs_stream_each_line, -1);
            pxp_define_method(cStream, "eof?", vfs_stream_eof, 0);
            pxp_define_method(cStream, "eof", vfs_stream_eof, 0);
            pxp_define_method(cStream, "pos", vfs_stream_pos, 0);
            pxp_define_method(cStream, "tell", vfs_stream_pos, 0);
            pxp_define_method(cStream, "pos=", vfs_stream_set_pos, 1);
            pxp_define_method(cStream, "seek", vfs_stream_seek, -1);
            pxp_define_method(cStream, "rewind", vfs_stream_rewind, 0);
            pxp_define_method(cStream, "size", vfs_stream_size, 0);
            pxp_define_method(cStream, "binmode", vfs_stream_self, 0);
            pxp_define_method(cStream, "binmode?", vfs_stream_true, 0);
            pxp_define_method(cStream, "flush", vfs_stream_self, 0);
            pxp_define_method(cStream, "to_io", vfs_stream_self, 0);
            pxp_define_method(cStream, "close", vfs_stream_close, 0);
            pxp_define_method(cStream, "closed?", vfs_stream_closed_p, 0);
        }
        pxp_define_global_function("load_data", streaming_load_data, 1);
        VALUE mVfs = detail::classes().mPxpVfs;
        if (!NIL_P(mVfs)) {
            pxp_define_module_function(mVfs, "archive_mode?", pxp_vfs_archive_mode_p, 0);
            pxp_define_module_function(mVfs, "dir_exist?", pxp_vfs_dir_exist_p, 1);
            pxp_define_module_function(mVfs, "save_overlay_path", pxp_vfs_save_overlay_path, 1);
            pxp_define_module_function(mVfs, "ensure_parent_dirs", pxp_vfs_ensure_parent_dirs, 1);
            pxp_define_module_function(mVfs, "protected_save_path?", pxp_vfs_protected_save_path_p, 1);
            pxp_define_module_function(mVfs, "commit_atomic_save", pxp_vfs_commit_atomic_save, 2);
            pxp_define_module_function(mVfs, "write_atomic_save", pxp_vfs_write_atomic_save, 2);
            pxp_define_module_function(mVfs, "restore_latest_backup", pxp_vfs_restore_latest_backup, 1);
        }
    }
    const auto res = vm_->eval(kVfsRubyShim, "(pocketxp_vfs_shim)", 1);
    if (!res.ok) {
        log_message("[vfs_shim] failed: " + res.error_class + ": " + res.error_message);
        return false;
    }
    return true;
}

void EngineRuntime::report_boot_progress(std::string_view stage,
                                         std::size_t current,
                                         std::size_t total) {
    if (options_.on_boot_progress) {
        options_.on_boot_progress(stage, current, total);
    }
}

std::string EngineRuntime::iseq_cache_path() const {
    if (!options_.enable_iseq_cache || save_directory_.empty() || save_directory_ == ".") {
        return {};
    }
    std::string slug = options_.game_slug;
    if (slug.empty()) {
        const std::size_t sep = save_directory_.find_last_of("/\\");
        slug = (sep == std::string::npos) ? save_directory_ : save_directory_.substr(sep + 1);
    }
    if (slug.empty() || slug == "." || slug == "..") {
        slug = "default";
    }
    std::string cache_dir;
    if (!options_.game_slug.empty()) {
        const std::string saves_root = parent_dir(save_directory_);
        if (!saves_root.empty()) {
            cache_dir = join_path(saves_root, "cache");
        }
    }
    if (cache_dir.empty()) {
        cache_dir = join_path(save_directory_, "cache");
    }
    return join_path(cache_dir, slug + "_iseq.bin");
}

bool EngineRuntime::run_single_script(const std::string& name,
                                      const std::string& source,
                                      ScriptRunResult& result,
                                      std::string* out_final_source,
                                      int* out_eval_line) {
    bool hit_max = false;
    auto eval_once = [&](const std::string& code, int line) {
        return vm_->eval_protected(code, name, line, &hit_max);
    };

    std::string script = normalize_script_source(source);
    int eval_line = 1;
    // Top-level `proc { ... return ... }` is syntactically valid in CRuby 3.1
    // yet unconditionally raises LocalJumpError when called at runtime (Ruby 1.8
    // treated Kernel#proc as lambda). Apply just that pass up front when both
    // keywords appear so legacy DSL definitions work without slowing boot.
    if (options_.auto_rewrite_ruby18 &&
        script.find("proc") != std::string::npos &&
        script.find("return") != std::string::npos) {
        compat::RewriteOptions proc_opts;
        proc_opts.rewrite_header_colons = false;
        proc_opts.rewrite_block_ivars = false;
        proc_opts.warn_legacy_string_index = false;
        proc_opts.rewrite_toplevel_proc_return = true;
        compat::Ruby18Rewriter proc_rewriter(proc_opts);
        const auto pre = proc_rewriter.rewrite(script);
        if (pre.modified) {
            script = pre.code;
            ++result.scripts_rewritten;
        }
    }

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
    if (out_final_source) {
        *out_final_source = std::move(script);
    }
    if (out_eval_line) {
        *out_eval_line = eval_line;
    }
    ++result.scripts_executed;
    return true;
}

bool EngineRuntime::run_scripts_rxdata(const std::string& scripts_path, ScriptRunResult& result) {
    iseq_cache_hit_ = false;
    report_boot_progress("Unpacking scripts", 0, 1);

    const std::uint64_t t_read0 = monotonic_ms();
    std::vector<std::uint8_t> raw_rxdata;
    if (!vfs_read_bytes(scripts_path, raw_rxdata)) {
        result.ok = false;
        result.error_class = "Errno::ENOENT";
        result.error_message = "Scripts archive not found: " + scripts_path;
        return false;
    }
    const std::uint64_t t_read_ms = monotonic_ms() - t_read0;
    const std::size_t raw_size = raw_rxdata.size();

    // Use Ruby's Marshal + Zlib to unpack Scripts.rxdata safely into [[name, code], ...].
    const std::uint64_t t_unpack0 = monotonic_ms();
    VALUE raw_str = rb_str_new(reinterpret_cast<const char*>(raw_rxdata.data()),
                               static_cast<long>(raw_rxdata.size()));
    std::vector<std::uint8_t>().swap(raw_rxdata);  // free raw buffer before Marshal.load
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

    {
        detail::GcPauseGuard unpack_gc_guard(raw_size >= (512ULL * 1024ULL));
        rb_protect(unpack_body, reinterpret_cast<VALUE>(&uargs), &state);
        unpack_gc_guard.restore();
    }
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

    // Keep unpacked scripts in one buffer to avoid fragmenting the newlib heap
    // with hundreds of source strings interleaved with Ruby VM pages.
    struct ScriptEntry {
        std::string name;
        std::size_t offset = 0;
        std::size_t length = 0;
    };
    struct ScriptBlob {
        std::uint8_t* lin_buf = nullptr;
        std::vector<char> heap_buf;
        const char* data() const noexcept {
            return lin_buf ? reinterpret_cast<const char*>(lin_buf) : heap_buf.data();
        }
        void release() noexcept {
#ifdef __3DS__
            if (lin_buf) {
                linearFree(lin_buf);
                lin_buf = nullptr;
            }
#endif
            std::vector<char>().swap(heap_buf);
        }
        ~ScriptBlob() { release(); }
    } script_blob;

    const long count = RARRAY_LEN(uargs.scripts_arr);
    std::size_t total_src_bytes = 0;
    std::vector<ScriptEntry> scripts;
    scripts.reserve(static_cast<std::size_t>(count));
    for (long i = 0; i < count; ++i) {
        VALUE pair = rb_ary_entry(uargs.scripts_arr, i);
        const std::string name = detail::rb_value_to_utf8_string(rb_ary_entry(pair, 0));
        VALUE code_val = rb_ary_entry(pair, 1);
        const std::size_t len = (TYPE(code_val) == T_STRING) ? static_cast<std::size_t>(RSTRING_LEN(code_val)) : 0;
        if (len > SIZE_MAX - total_src_bytes) {
            result.ok = false;
            result.error_class = "LoadError";
            result.error_message = "Unpacked scripts exceed addressable memory";
            return false;
        }
        scripts.push_back({name.empty() ? ("Section" + std::to_string(i)) : name, total_src_bytes, len});
        total_src_bytes += len;
    }
    if (total_src_bytes > 0) {
        char* dst = nullptr;
#ifdef __3DS__
        if (static_cast<std::uint64_t>(linearSpaceFree()) >=
            static_cast<std::uint64_t>(total_src_bytes) + (1024u * 1024u)) {
            script_blob.lin_buf = static_cast<std::uint8_t*>(linearAlloc(total_src_bytes));
            dst = reinterpret_cast<char*>(script_blob.lin_buf);
        }
#endif
        if (!dst) {
            script_blob.heap_buf.resize(total_src_bytes);
            dst = script_blob.heap_buf.data();
        }
        for (long i = 0; i < count; ++i) {
            const auto& entry = scripts[static_cast<std::size_t>(i)];
            if (entry.length == 0) continue;
            VALUE pair = rb_ary_entry(uargs.scripts_arr, i);
            VALUE code_val = rb_ary_entry(pair, 1);
            ::memcpy(dst + entry.offset, RSTRING_PTR(code_val), entry.length);
        }
    }
    uargs.raw = Qnil;
    uargs.scripts_arr = Qnil;
    rb_gc_start();
    report_boot_progress("Unpacking scripts", 1, 1);
    const std::uint64_t t_unpack_ms = monotonic_ms() - t_unpack0;
    if (options_.on_log) {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "[prof] scripts_unpack read=%llums (%luB) unpack=%llums count=%ld src=%luB gc=%lu %s",
                      static_cast<unsigned long long>(t_read_ms),
                      static_cast<unsigned long>(raw_size),
                      static_cast<unsigned long long>(t_unpack_ms),
                      count,
                      static_cast<unsigned long>(total_src_bytes),
                      static_cast<unsigned long>(query_gc_count()),
                      format_mem_snapshot().c_str());
        log_phase(*this, buf);
    }

    // Identify pre-Main scripts eligible for YARV bytecode caching and GC pause.
    std::size_t pre_main_count = scripts.size();
    for (std::size_t i = 0; i < scripts.size(); ++i) {
        if ((i + 1 == scripts.size()) || scripts[i].name == "Main") {
            pre_main_count = i;
            break;
        }
    }

    const std::string cache_path = iseq_cache_path();
    const std::string ruby_abi = (!cache_path.empty() && pre_main_count > 0)
                                     ? query_ruby_description_abi()
                                     : std::string{};
    const bool use_iseq_cache =
        options_.enable_iseq_cache && pre_main_count > 0 && !cache_path.empty() && !ruby_abi.empty();

    std::uint64_t scripts_hash = kFnv1a64Offset;
    if (use_iseq_cache) {
        const std::uint8_t rw_flag = options_.auto_rewrite_ruby18 ? 1U : 0U;
        scripts_hash = fnv1a64_update(scripts_hash, &rw_flag, 1U);
        for (std::size_t i = 0; i < pre_main_count; ++i) {
            const auto& s = scripts[i];
            const std::uint32_t name_len = static_cast<std::uint32_t>(s.name.size());
            const std::uint32_t body_len = static_cast<std::uint32_t>(s.length);
            scripts_hash = fnv1a64_update(scripts_hash, &name_len, sizeof(name_len));
            scripts_hash = fnv1a64_update(scripts_hash, s.name.data(), s.name.size());
            scripts_hash = fnv1a64_update(scripts_hash, &body_len, sizeof(body_len));
            if (s.length > 0 && script_blob.data()) {
                scripts_hash = fnv1a64_update(scripts_hash, script_blob.data() + s.offset, s.length);
            }
        }
    }

    const std::uint64_t t_eval_start = monotonic_ms();
    std::uint64_t t_batch_start = t_eval_start;
    std::size_t gc_batch_start = options_.on_log ? query_gc_count() : 0;

    std::size_t start_idx = 0;

    // Attempt YARV bytecode cache hit for pre-Main scripts before compiling source.
    if (use_iseq_cache) {
        std::vector<IseqCachedBlob> cached_blobs;
        if (try_load_iseq_cache_file(cache_path, ruby_abi, scripts_hash, pre_main_count, cached_blobs)) {
            detail::GcPauseGuard cache_gc_guard(true);
            // Phase 1: Deserialize all ISeq binaries up front with zero side effects.
            struct LoadAllArgs {
                const std::vector<IseqCachedBlob>* blobs = nullptr;
                VALUE iseqs = Qnil;
            } largs{&cached_blobs, Qnil};

            int load_state = 0;
            rb_protect(
                [](VALUE arg) -> VALUE {
                    auto* la = reinterpret_cast<LoadAllArgs*>(arg);
                    VALUE cRubyVM = rb_const_get(rb_cObject, rb_intern("RubyVM"));
                    VALUE cISeq = rb_const_get(cRubyVM, rb_intern("InstructionSequence"));
                    ID id_load = rb_intern("load_from_binary");
                    VALUE arr = rb_ary_new_capa(static_cast<long>(la->blobs->size()));
                    for (const auto& item : *la->blobs) {
                        VALUE v_bin = rb_str_new(reinterpret_cast<const char*>(item.binary.data()),
                                                 static_cast<long>(item.binary.size()));
                        VALUE iseq = rb_funcall(cISeq, id_load, 1, v_bin);
                        rb_ary_push(arr, iseq);
                    }
                    la->iseqs = arr;
                    return arr;
                },
                reinterpret_cast<VALUE>(&largs), &load_state);

            if (load_state == 0 && TYPE(largs.iseqs) == T_ARRAY &&
                static_cast<std::size_t>(RARRAY_LEN(largs.iseqs)) == pre_main_count) {
                bool eval_ok = true;
                for (std::size_t idx = 0; idx < pre_main_count; ++idx) {
                    if (idx == 0 || ((idx + 1) % 8U) == 0U || (idx + 1) == pre_main_count) {
                        report_boot_progress("Loading script cache", idx + 1, pre_main_count);
                    }
                    VALUE iseq = rb_ary_entry(largs.iseqs, static_cast<long>(idx));
                    int ev_state = 0;
                    rb_protect(
                        [](VALUE seq) -> VALUE { return rb_funcall(seq, rb_intern("eval"), 0); },
                        iseq, &ev_state);
                    if (ev_state != 0) {
                        VALUE err = rb_errinfo();
                        rb_set_errinfo(Qnil);
                        cache_gc_guard.restore();
                        if (!NIL_P(err) && rb_obj_is_kind_of(err, detail::classes().eMaxFrames)) {
                            max_frames_reached_ = true;
                            result.max_frames_reached = true;
                            result.ok = true;
                            return true;
                        }
                        result.ok = false;
                        result.error_class = !NIL_P(err)
                                                 ? detail::rb_value_to_utf8_string(rb_class_name(rb_obj_class(err)))
                                                 : "RuntimeError";
                        result.error_message = !NIL_P(err)
                                                   ? detail::rb_value_to_utf8_string(rb_funcall(err, rb_intern("message"), 0))
                                                   : "ISeq cache eval error";
                        eval_ok = false;
                        break;
                    }
                }
                cache_gc_guard.restore();
                if (!eval_ok) {
                    return false;
                }
                iseq_cache_hit_ = true;
                result.scripts_executed += pre_main_count;
                start_idx = pre_main_count;
                if (options_.on_log) {
                    char buf[224];
                    std::snprintf(buf, sizeof(buf),
                                  "[iseq_cache] HIT entries=%lu ms=%llums path=%s",
                                  static_cast<unsigned long>(pre_main_count),
                                  static_cast<unsigned long long>(monotonic_ms() - t_eval_start),
                                  cache_path.c_str());
                    log_phase(*this, buf);
                }
            } else {
                rb_set_errinfo(Qnil);
                cache_gc_guard.restore();
                log_message("[iseq_cache] decode failed; removing corrupt cache and falling back to source");
                std::remove(cache_path.c_str());
            }
        }
    }

    std::vector<IseqCompiledSource> compiled_for_cache;
    if (use_iseq_cache && start_idx == 0) {
        compiled_for_cache.reserve(pre_main_count);
    }

    // Pause GC while evaluating pre-Main scripts to eliminate redundant full boot sweeps.
    detail::GcPauseGuard pre_main_gc_guard(start_idx < pre_main_count);

    for (std::size_t i = start_idx; i < scripts.size(); ++i) {
        auto& s = scripts[i];
        const std::size_t code_bytes = s.length;
        const bool is_last = (i + 1 == scripts.size());
        const bool entering_main = (i == pre_main_count) || is_last || (s.name == "Main");

        if (entering_main) {
            pre_main_gc_guard.restore();
            if (use_iseq_cache && !iseq_cache_hit_ && !compiled_for_cache.empty() &&
                compiled_for_cache.size() == pre_main_count) {
                const bool wrote = write_iseq_cache_file(
                    cache_path, ruby_abi, scripts_hash, compiled_for_cache);
                if (options_.on_log) {
                    log_message(std::string("[iseq_cache] ") +
                                (wrote ? "SAVED " : "SKIP ") + cache_path);
                }
            }
            std::vector<IseqCompiledSource>().swap(compiled_for_cache);
        }

        std::string script_code;
        if (s.length > 0 && script_blob.data()) {
            script_code.assign(script_blob.data() + s.offset, s.length);
        }
        if (is_last) {
            script_blob.release();
        }
        if (is_last || s.name == "Main") {
            if (options_.enable_plugins && !plugins_loaded_) {
                load_dropin_plugins();
            }
            // Reclaim AST/parser intermediates and compact Ruby heap before entering Main.
            rb_gc_start();
#ifdef __3DS__
            VALUE mGC = rb_const_get(rb_cObject, rb_intern("GC"));
            if (rb_respond_to(mGC, rb_intern("compact"))) {
                int cstate = 0;
                rb_protect([](VALUE gc) -> VALUE { return rb_funcall(gc, rb_intern("compact"), 0); },
                           mGC, &cstate);
                if (cstate != 0) {
                    rb_set_errinfo(Qnil);
                }
            }
#endif
        } else if (i == 0 || ((i + 1) % 4U) == 0U || (i + 1) == pre_main_count) {
            report_boot_progress("Compiling scripts", i + 1, std::max<std::size_t>(1, pre_main_count));
        }

        if (options_.on_log && (is_last || s.name == "Main")) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "[prof] entering_script idx=%lu/%lu name='%s' total_eval=%llums gc=%lu %s",
                          static_cast<unsigned long>(i),
                          static_cast<unsigned long>(scripts.size()),
                          s.name.c_str(),
                          static_cast<unsigned long long>(monotonic_ms() - t_eval_start),
                          static_cast<unsigned long>(query_gc_count()),
                          format_mem_snapshot().c_str());
            log_phase(*this, buf);
        }

        const std::uint64_t ts0 = options_.on_log ? monotonic_ms() : 0;
        const std::size_t gc0 = options_.on_log ? query_gc_count() : 0;
        const std::size_t hp0 = options_.on_log ? query_process_heap_bytes() : 0;

        std::string final_src;
        int final_line = 1;
        const bool capture_for_cache = (use_iseq_cache && !iseq_cache_hit_ && i < pre_main_count);
        const bool ok = run_single_script(
            s.name, script_code, result,
            capture_for_cache ? &final_src : nullptr,
            capture_for_cache ? &final_line : nullptr);
        std::string().swap(script_code);  // release source buffer immediately after eval
        if (ok && capture_for_cache) {
            compiled_for_cache.push_back({s.name, std::move(final_src), final_line});
        }

        if (options_.on_log) {
            const std::uint64_t ts_ms = monotonic_ms() - ts0;
            const std::size_t gc1 = query_gc_count();
            const std::size_t hp1 = query_process_heap_bytes();
            const long hp_delta = static_cast<long>(hp1) - static_cast<long>(hp0);
            if (ts_ms >= 200 || hp_delta >= (2 * 1024 * 1024) || (gc1 - gc0) >= 3) {
                char buf[288];
                std::snprintf(buf, sizeof(buf),
                              "[prof] slow_script idx=%lu name='%s' bytes=%lu ms=%llums gc+%lu heap_d=%+.2fM %s",
                              static_cast<unsigned long>(i),
                              s.name.c_str(),
                              static_cast<unsigned long>(code_bytes),
                              static_cast<unsigned long long>(ts_ms),
                              static_cast<unsigned long>(gc1 - gc0),
                              static_cast<double>(hp_delta) / (1024.0 * 1024.0),
                              format_mem_snapshot().c_str());
                log_phase(*this, buf);
            }
            if (((i + 1) % 50) == 0 || !ok || is_last) {
                const std::uint64_t now = monotonic_ms();
                char buf[256];
                std::snprintf(buf, sizeof(buf),
                              "[prof] scripts_batch n=%lu/%lu batch=%llums cum=%llums gc=%lu (+%lu) %s",
                              static_cast<unsigned long>(i + 1),
                              static_cast<unsigned long>(scripts.size()),
                              static_cast<unsigned long long>(now - t_batch_start),
                              static_cast<unsigned long long>(now - t_eval_start),
                              static_cast<unsigned long>(gc1),
                              static_cast<unsigned long>(gc1 - gc_batch_start),
                              format_mem_snapshot().c_str());
                log_phase(*this, buf);
                t_batch_start = now;
                gc_batch_start = gc1;
            }
        }

        if (!ok) {
            pre_main_gc_guard.restore();
            return result.max_frames_reached;
        }
    }
    pre_main_gc_guard.restore();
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
    const std::uint64_t t_pre0 = monotonic_ms();
    const std::string preload_src(compat::kRgss1PreloadScript);
    if (!run_single_script("(rgss1_preload.rb)", preload_src, result)) {
        return result;
    }
    if (options_.on_log) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "[prof] rgss1_preload=%llums gc=%lu %s",
                      static_cast<unsigned long long>(monotonic_ms() - t_pre0),
                      static_cast<unsigned long>(query_gc_count()),
                      format_mem_snapshot().c_str());
        log_phase(*this, buf);
    }

    // 2. Ruby VFS transparency shim.
    const std::uint64_t t_shim0 = monotonic_ms();
    if (!install_vfs_ruby_shim()) {
        result.error_class = "RuntimeError";
        result.error_message = "Failed to install VFS Ruby shim";
        return result;
    }
    if (options_.on_log) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "[prof] vfs_shim=%llums %s",
                      static_cast<unsigned long long>(monotonic_ms() - t_shim0),
                      format_mem_snapshot().c_str());
        log_phase(*this, buf);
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
#ifdef __3DS__
    // Avoid CRuby 3.1.6 armv6k peephole optimizer null-deref trap during bulk script compilation.
    vm_->eval("RubyVM::InstructionSequence.compile_option = { peephole_optimization: false }",
              "(pocketxp_3ds_compile_opts)", 1);
#endif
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

bool EngineRuntime::autosave_badge_active() const noexcept {
    return autosave_badge_until_ms_ > 0 && uptime_ms() < autosave_badge_until_ms_;
}

void EngineRuntime::notify_autosave_completed() noexcept {
    const std::uint64_t now_ms = uptime_ms();
    last_autosave_uptime_ms_ = now_ms;
    last_autosave_epoch_s_ = static_cast<std::int64_t>(std::time(nullptr));
    autosave_badge_until_ms_ = now_ms + 3000ULL;
}

void EngineRuntime::poll_periodic_autosave() {
    if (!vm_ || autosave_interval_ms_ == 0 || autosave_in_progress_) {
        return;
    }
    // Check on a lightweight cadence (every frame when interval < 1s for fast tests,
    // otherwise every 30 frames to keep per-frame overhead negligible).
    const std::uint64_t stride = (autosave_interval_ms_ < 1000ULL) ? 1ULL : 30ULL;
    if ((frame_index_ % stride) != 0ULL) {
        return;
    }
    const std::uint64_t now_ms = uptime_ms();
    if (now_ms < last_autosave_uptime_ms_ ||
        (now_ms - last_autosave_uptime_ms_) < autosave_interval_ms_) {
        return;
    }
    autosave_in_progress_ = true;
    int state = 0;
    rb_protect(
        [](VALUE) -> VALUE {
            VALUE mPxp = detail::classes().mPocketXP;
            if (!NIL_P(mPxp) && rb_const_defined(mPxp, rb_intern("Autosave"))) {
                VALUE mAuto = rb_const_get(mPxp, rb_intern("Autosave"));
                return rb_funcall(mAuto, rb_intern("__pxp_poll_due"), 0);
            }
            return Qfalse;
        },
        Qnil, &state);
    if (state != 0) {
        rb_set_errinfo(Qnil);
    }
    autosave_in_progress_ = false;
}

void EngineRuntime::load_dropin_plugins() {
    if (!vm_ || plugins_loaded_) {
        return;
    }
    plugins_loaded_ = true;

    std::string base_plugins_dir = options_.plugins_dir;
    std::string slug = options_.game_slug;
    if (base_plugins_dir.empty() && !save_directory_.empty() && save_directory_ != ".") {
        // Derive <save_root>/../plugins from <save_root>/<slug>.
        const std::string saves_root = parent_dir(save_directory_);
        const std::string pocketxp_root = parent_dir(saves_root);
        if (!pocketxp_root.empty()) {
            base_plugins_dir = join_path(pocketxp_root, "plugins");
        }
    }
    if (slug.empty() && !save_directory_.empty()) {
        const std::size_t sep = save_directory_.find_last_of("/\\");
        slug = (sep == std::string::npos) ? save_directory_ : save_directory_.substr(sep + 1);
    }
    if (base_plugins_dir.empty()) {
        return;
    }

    std::vector<std::string> dirs_to_scan;
    dirs_to_scan.push_back(base_plugins_dir);
    if (!slug.empty() && slug != "." && slug != "..") {
        dirs_to_scan.push_back(join_path(base_plugins_dir, slug));
    }

    for (const std::string& dir_path : dirs_to_scan) {
        DIR* dir = ::opendir(dir_path.c_str());
        if (!dir) {
            continue;
        }
        std::vector<std::string> files;
        while (const dirent* ent = ::readdir(dir)) {
            const std::string name = ent->d_name;
            if (name.empty() || name[0] == '.') {
                continue;
            }
            if (file_ext_lower(name) != ".rb") {
                continue;
            }
            const std::string full = join_path(dir_path, name);
            if (is_regular_file(full)) {
                files.push_back(full);
            }
        }
        ::closedir(dir);
        std::sort(files.begin(), files.end());

        for (const std::string& plugin_path : files) {
            std::ifstream ifs(plugin_path, std::ios::binary);
            if (!ifs) {
                const std::string msg = plugin_path + ": unable to read file";
                plugin_errors_.push_back(msg);
                log_message("[plugin] " + msg);
                continue;
            }
            std::string src{std::istreambuf_iterator<char>(ifs),
                            std::istreambuf_iterator<char>{}};
            bool hit_max = false;
            const auto ev = vm_->eval_protected(normalize_script_source(src), plugin_path, 1, &hit_max);
            if (!ev.ok) {
                const std::string msg = plugin_path + ": " + ev.error_class + ": " + ev.error_message;
                plugin_errors_.push_back(msg);
                log_message("[plugin] rescued error in " + msg);
            } else {
                loaded_plugins_.push_back(plugin_path);
                log_message("[plugin] loaded " + plugin_path);
            }
        }
    }
}

bool EngineRuntime::trigger_autosave_now(bool force) {
    if (!vm_ || autosave_in_progress_) {
        return false;
    }
    autosave_in_progress_ = true;
    int state = 0;
    VALUE arg = force ? Qtrue : Qfalse;
    VALUE res = rb_protect(
        [](VALUE force_arg) -> VALUE {
            VALUE mPxp = detail::classes().mPocketXP;
            if (!NIL_P(mPxp) && rb_const_defined(mPxp, rb_intern("Autosave"))) {
                VALUE mAuto = rb_const_get(mPxp, rb_intern("Autosave"));
                return rb_funcall(mAuto, rb_intern("trigger_now"), 1, force_arg);
            }
            return Qfalse;
        },
        arg, &state);
    if (state != 0) {
        rb_set_errinfo(Qnil);
        res = Qfalse;
    }
    autosave_in_progress_ = false;
    return RTEST(res);
}

void EngineRuntime::sync_custom_bottom_screen() {
    if (!vm_ || !bottom_screen_active()) {
        return;
    }
    VALUE mPxp = detail::classes().mPocketXP;
    if (NIL_P(mPxp) || !rb_const_defined(mPxp, rb_intern("BottomScreen"))) {
        set_has_custom_bottom_screen(false);
        return;
    }
    VALUE mBottom = rb_const_get(mPxp, rb_intern("BottomScreen"));
    VALUE bmp_val = rb_ivar_get(mBottom, rb_intern("@bitmap"));
    if (NIL_P(bmp_val) || !rb_obj_is_kind_of(bmp_val, detail::classes().cBitmap)) {
        set_has_custom_bottom_screen(false);
        return;
    }
    detail::BitmapWrap* wrap = detail::get_bitmap_wrap(bmp_val);
    if (!wrap || !wrap->bmp || wrap->bmp->disposed()) {
        set_has_custom_bottom_screen(false);
        return;
    }
    const rgss::Bitmap* bmp = wrap->bmp.get();
    const std::uint64_t rev = bmp->revision();
    if (!bottom_screen_dirty_ && bottom_screen_last_bmp_ == bmp &&
        bottom_screen_last_rev_ == rev) {
        return;
    }

    const std::uint32_t bw = static_cast<std::uint32_t>(std::max<std::int32_t>(0, bmp->width()));
    const std::uint32_t bh = static_cast<std::uint32_t>(std::max<std::int32_t>(0, bmp->height()));
    if (bw == 0 || bh == 0) {
        return;
    }

    bool ok = false;
    const std::uint8_t* direct_rgba = bmp->mutable_pixels();
    if (direct_rgba && bw == kBottomScreenWidth && bh == kBottomScreenHeight) {
        ok = graphics_.present_bottom_screen_rgba(
            direct_rgba, kBottomScreenWidth, kBottomScreenHeight);
    } else {
        std::vector<std::uint8_t> decoded;
        const std::uint8_t* src_rgba = direct_rgba;
        if (!src_rgba) {
            decoded = bmp->raw_data();
            src_rgba = decoded.empty() ? nullptr : decoded.data();
        }
        if (src_rgba) {
            const std::size_t dst_bytes =
                static_cast<std::size_t>(kBottomScreenWidth) * kBottomScreenHeight * 4U;
            bottom_screen_scratch_rgba_.resize(dst_bytes);
            // Fill dark slate background in case source bitmap is smaller than 320x240.
            for (std::size_t i = 0; i < dst_bytes; i += 4U) {
                bottom_screen_scratch_rgba_[i + 0] = 0x0E;
                bottom_screen_scratch_rgba_[i + 1] = 0x15;
                bottom_screen_scratch_rgba_[i + 2] = 0x25;
                bottom_screen_scratch_rgba_[i + 3] = 0xFF;
            }
            const std::uint32_t copy_w = std::min<std::uint32_t>(bw, kBottomScreenWidth);
            const std::uint32_t copy_h = std::min<std::uint32_t>(bh, kBottomScreenHeight);
            for (std::uint32_t y = 0; y < copy_h; ++y) {
                std::memcpy(
                    bottom_screen_scratch_rgba_.data() +
                        static_cast<std::size_t>(y) * kBottomScreenWidth * 4U,
                    src_rgba + static_cast<std::size_t>(y) * bw * 4U,
                    static_cast<std::size_t>(copy_w) * 4U);
            }
            ok = graphics_.present_bottom_screen_rgba(
                bottom_screen_scratch_rgba_.data(), kBottomScreenWidth, kBottomScreenHeight);
        }
    }

    if (ok) {
        bottom_screen_last_bmp_ = bmp;
        bottom_screen_last_rev_ = rev;
        bottom_screen_dirty_ = false;
    }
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
    sync_custom_bottom_screen();
    gfx_ctx_->update();
    const double dt = gfx_ctx_->delta();
    audio_.update(dt > 0.0 ? dt : (1.0 / static_cast<double>(std::max<std::uint32_t>(1, gfx_ctx_->frame_rate()))));
    ++frame_index_;
    poll_periodic_autosave();
    return true;
}

bool EngineRuntime::load_tex_pica_bitmap(const std::string& resolved_path,
                                         std::unique_ptr<rgss::Bitmap>& out_bmp) {
    vfs::VfsEntry st{};
    auto pxp = packed_source(resolved_path, st);
    if (!pxp || st.asset_type != vfs::VfsAssetType::TexPica || st.size < 16) return false;

    const auto size = static_cast<std::size_t>(st.size);
    // Every single-page PICA texture occupies 16 + 12 bytes of metadata
    // followed by a power-of-two payload of at most 4 MiB. Keep the one-read
    // upload path for that case, and avoid inflating entire large grids.
    constexpr std::size_t kSingleHeader = 16 + 12;
    const auto texels = size > kSingleHeader ? size - kSingleHeader : 0;
    const bool single_candidate = texels && texels <= 4u * 1024u * 1024u &&
                                  (texels & (texels - 1)) == 0;
    std::shared_ptr<std::uint8_t> block;
    vfs::TexPicaMeta meta;
    if (size < kStreamTextureBytes || single_candidate) {
        block = allocate_texture_scratch(size);
        std::size_t actual = 0;
        if (!block || pxp->read_file_into(resolved_path, block.get(), size, actual) !=
                          vfs::VfsError::Ok || actual != size ||
            vfs::PxpArchiveVfs::parse_tex_pica_meta(block.get(), size, meta) != vfs::VfsError::Ok) {
            return false;
        }
    } else if (pxp->read_tex_pica_meta(resolved_path, meta) != vfs::VfsError::Ok) {
        return false;
    }
    const pal::TexPicaHeader hdr{meta.orig_width, meta.orig_height, meta.page_count,
                                 meta.page_cols, meta.page_rows, meta.page_stride_x,
                                 meta.page_stride_y, static_cast<pal::PixelFormat>(meta.pixel_format),
                                 meta.flags};
    std::vector<pal::TexPageDesc> descs;
    descs.reserve(meta.pages.size());
    for (const auto& page : meta.pages) {
        descs.push_back({page.page_w_pot, page.page_h_pot, page.logical_w, page.logical_h,
                         page.byte_size});
    }

    // Keep small, frequently sampled sprites in memory. Move their payloads
    // into the bitmap instead of making a second copy of every page.
    if (size < kStreamTextureBytes) {
        std::vector<std::vector<std::uint8_t>> pages;
        pages.reserve(meta.pages.size());
        for (const auto& page : meta.pages) {
            const auto* start = block.get() + page.payload_offset;
            pages.emplace_back(start, start + page.byte_size);
        }
        out_bmp = rgss::Bitmap::from_tex_pica(hdr, descs, std::move(pages), &graphics_);
        return out_bmp != nullptr;
    }

    // A PXP v1 LZ4 block spans all pages. Retain only validated offsets, never
    // a large persistent copy on the Ruby heap. Reload on CPU access/eviction.
    using PageData = rgss::Bitmap::PackedPageData;
    std::weak_ptr<const vfs::PxpArchiveVfs> archive = pxp;
    auto shared_pages = std::make_shared<std::vector<vfs::TexPicaPage>>(std::move(meta.pages));
    auto loader = [archive, resolved_path, shared_pages,
                   initial = std::weak_ptr<std::uint8_t>(block)](std::size_t index) -> PageData {
        auto source = archive.lock();
        if (!source || index >= shared_pages->size()) return {};
        const auto& page = (*shared_pages)[index];
        if (auto bytes = initial.lock()) {
            return {std::shared_ptr<const std::uint8_t>(bytes, bytes.get() + page.payload_offset),
                    page.byte_size};
        }
        auto bytes = allocate_texture_scratch(page.byte_size);
        if (!bytes || source->read_tex_pica_page(resolved_path, page, bytes.get(), page.byte_size) !=
                          vfs::VfsError::Ok) {
            return {};
        }
        return {std::move(bytes), page.byte_size};
    };
    auto batch_visitor = [archive, resolved_path, shared_pages,
                          initial = std::weak_ptr<std::uint8_t>(block)](
                             const std::size_t* page_indices,
                             std::size_t count,
                             const rgss::Bitmap::PackedPageCallback& on_page) -> bool {
        if (count == 0) return true;
        auto source = archive.lock();
        if (!source || !page_indices || !on_page) return false;
        if (auto bytes = initial.lock()) {
            for (std::size_t k = 0; k < count; ++k) {
                const std::size_t idx = page_indices[k];
                if (idx >= shared_pages->size()) return false;
                const auto& page = (*shared_pages)[idx];
                if (!on_page(idx, bytes.get() + page.payload_offset, page.byte_size)) {
                    return false;
                }
            }
            return true;
        }
        std::vector<const vfs::TexPicaPage*> req_pages;
        req_pages.reserve(count);
        for (std::size_t k = 0; k < count; ++k) {
            const std::size_t idx = page_indices[k];
            if (idx >= shared_pages->size()) return false;
            req_pages.push_back(&(*shared_pages)[idx]);
        }
        return source->visit_tex_pica_pages(
                   resolved_path, req_pages.data(), req_pages.size(),
                   [&](std::size_t req_idx, const std::uint8_t* data, std::size_t sz) {
                       return on_page(page_indices[req_idx], data, sz);
                   }) == vfs::VfsError::Ok;
    };
    out_bmp = rgss::Bitmap::from_tex_pica(hdr, descs, {}, &graphics_, std::move(loader),
                                          std::move(batch_visitor));
    // Upload a single page from the still-live scratch block. Multi-page
    // tilesets are uploaded on demand, limited to the visible region.
    if (out_bmp && hdr.page_count == 1) out_bmp->sync_to_backend(graphics_);
    return out_bmp != nullptr;
}

std::unique_ptr<rgss::Bitmap> EngineRuntime::resolve_bitmap(const std::string& logical_path,
                                                            std::string* out_error) {
    const std::uint64_t t0 = options_.on_log ? monotonic_ms() : 0;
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
        if (options_.on_log) {
            char buf[288];
            std::snprintf(buf, sizeof(buf),
                          "[prof] bmp_begin '%s' stored=%lu uncomp=%llu %s",
                          resolved.c_str(),
                          static_cast<unsigned long>(st.stored_size),
                          static_cast<unsigned long long>(st.size),
                          format_mem_snapshot().c_str());
            log_phase(*this, buf);
        }
        std::unique_ptr<rgss::Bitmap> tex_bmp;
        try {
            if (!load_tex_pica_bitmap(resolved, tex_bmp)) {
                if (out_error) *out_error = "invalid or unavailable packed texture: " + resolved;
                return nullptr;
            }
        } catch (const std::bad_alloc&) {
            if (out_error) *out_error = "out of memory loading packed texture: " + resolved;
            return nullptr;
        }
        if (options_.on_log) {
            char buf[288];
            std::snprintf(buf, sizeof(buf),
                          "[prof] bmp_ok '%s' %dx%d pages=%u ms=%llums %s",
                          resolved.c_str(),
                          static_cast<int>(tex_bmp->width()),
                          static_cast<int>(tex_bmp->height()),
                          static_cast<unsigned int>(tex_bmp->pages().size()),
                          static_cast<unsigned long long>(monotonic_ms() - t0),
                          format_mem_snapshot().c_str());
            log_phase(*this, buf);
        }
        return tex_bmp;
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

    if (options_.on_log) {
        char buf[288];
        std::snprintf(buf, sizeof(buf), "[prof] play_audio kind=%d '%s' resolved='%s' %s",
                      static_cast<int>(track), logical_path.c_str(), resolved.c_str(),
                      format_mem_snapshot().c_str());
        log_phase(*this, buf);
    }
    vfs::VfsEntry st{};
    if (vfs_.stat(resolved, st) == vfs::VfsError::Ok &&
        st.asset_type == vfs::VfsAssetType::AudAdpcm) {
        if (track == pal::AudioTrackKind::SE && audio_.play_cached_se(resolved, params)) {
            // Fast path: cache hit with zero VFS reads and zero allocations.
            return true;
        }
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
                if (track == pal::AudioTrackKind::SE) {
                    params.cache_key = resolved;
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

    vfs::VfsEntry pe{};
    const auto pxp = packed_source(resolved, pe);
    std::string real_path = pxp ? std::string{} : resolve_loose_real_path(resolved);
    if (real_path.empty()) {
        // Materialize archive-backed raw .wav/.ogg to a temp file for streaming decoders.
        // Use a small chunked buffer via PxpArchiveVfs::read_slice for raw entries
        // so multi-MiB audio files never spike newlib's main heap.
        const bool is_se = (track == pal::AudioTrackKind::SE);
        std::size_t stream_slot = 0;
        std::string tmp;
        bool reuse_existing = false;
        std::uint64_t materialized_bytes = pe.size;
        if (is_se) {
            // Deterministic per-(VFS-path, size) name so the backend's path-keyed SE cache
            // never collides between distinct archive SE assets or stale rebuilt archives.
            std::string norm_resolved;
            if (!vfs::normalize_vfs_path(resolved, norm_resolved)) {
                norm_resolved = resolved;
            }
            const std::string key_with_size =
                norm_resolved + "#" + std::to_string(static_cast<unsigned long long>(pe.size));
            char hex[17];
            std::snprintf(hex, sizeof(hex), "%016llx",
                          static_cast<unsigned long long>(vfs::fnv1a_64(key_with_size)));
            tmp = join_path(save_directory_, ".pxp_se_" + std::string(hex) + ext);
            struct stat stbuf{};
            if (::stat(tmp.c_str(), &stbuf) == 0 && S_ISREG(stbuf.st_mode) && stbuf.st_size > 0 &&
                (pe.size == 0 || static_cast<std::uint64_t>(stbuf.st_size) == pe.size)) {
                reuse_existing = true;
                materialized_bytes = static_cast<std::uint64_t>(stbuf.st_size);
            }
        } else {
            const std::size_t ti = std::min<std::size_t>(static_cast<std::size_t>(track), 2);
            stream_tmp_slot_[ti] ^= 1u;
            stream_slot = stream_tmp_slot_[ti];
            // Alternate between two temp slots per track to reduce the truncation
            // window across consecutive stream transitions while Core 2 opens the file.
            tmp = join_path(save_directory_, ".pxp_audio_tmp_" + std::to_string(ti) + "_" +
                                                  std::to_string(stream_slot) + ext);
        }

        auto touch_se_temp_lru = [this](const std::string& path, std::uint64_t bytes) {
            // Drain paths deferred from an earlier eviction cycle now that prior
            // queued worker commands have had time to open them.
            if (!se_temp_deferred_unlinks_.empty()) {
                for (const auto& stale : se_temp_deferred_unlinks_) {
                    if (stale != path) {
                        std::remove(stale.c_str());
                    }
                }
                se_temp_deferred_unlinks_.clear();
            }
            for (auto it = se_temp_lru_.begin(); it != se_temp_lru_.end(); ++it) {
                if (it->path == path) {
                    se_temp_bytes_ = (it->bytes <= se_temp_bytes_) ? (se_temp_bytes_ - it->bytes) : 0;
                    se_temp_lru_.erase(it);
                    break;
                }
            }
            se_temp_lru_.push_back(SeTempEntry{path, bytes});
            se_temp_bytes_ += bytes;
            while (se_temp_lru_.size() > 1 &&
                   (se_temp_lru_.size() > kMaxArchiveSeTempFiles ||
                    se_temp_bytes_ > kMaxArchiveSeTempBytes)) {
                const SeTempEntry oldest = se_temp_lru_.front();
                se_temp_lru_.erase(se_temp_lru_.begin());
                se_temp_bytes_ =
                    (oldest.bytes <= se_temp_bytes_) ? (se_temp_bytes_ - oldest.bytes) : 0;
                if (oldest.path != path) {
                    se_temp_deferred_unlinks_.push_back(oldest.path);
                }
            }
        };

        if (reuse_existing) {
            touch_se_temp_lru(tmp, materialized_bytes);
            real_path = tmp;
        } else {
            ensure_parent_dirs(tmp);
            std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
            if (!ofs) {
                return false;
            }
            if (pxp && pe.compression == vfs::VfsCompression::None) {
                std::uint8_t chunk[32768];
                std::uint64_t off = 0;
                while (off < pe.size && ofs) {
                    std::size_t got = 0;
                    if (pxp->read_slice(resolved, off, chunk, sizeof(chunk), got) != vfs::VfsError::Ok ||
                        got == 0) {
                        ofs.setstate(std::ios::failbit);
                        break;
                    }
                    ofs.write(reinterpret_cast<const char*>(chunk), static_cast<std::streamsize>(got));
                    off += got;
                }
                materialized_bytes = off;
            } else {
                std::vector<std::uint8_t> bytes;
                if (vfs_.read_file(resolved, bytes) != vfs::VfsError::Ok || bytes.empty()) {
                    ofs.setstate(std::ios::failbit);
                } else {
                    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                    materialized_bytes = bytes.size();
                }
            }
            ofs.close();
            if (!ofs) {
                std::remove(tmp.c_str());
                return false;
            }
            if (is_se) {
                touch_se_temp_lru(tmp, materialized_bytes);
            } else {
                const std::size_t ti = std::min<std::size_t>(static_cast<std::size_t>(track), 2);
                std::string& slot_path = temp_audio_files_[ti][stream_slot];
                if (!slot_path.empty() && slot_path != tmp) {
                    std::remove(slot_path.c_str());
                }
                slot_path = tmp;
            }
            real_path = tmp;
        }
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
    for (auto& row : temp_audio_files_) {
        for (auto& tmp : row) {
            if (!tmp.empty()) {
                std::remove(tmp.c_str());
                tmp.clear();
            }
        }
    }
    for (auto& entry : se_temp_lru_) {
        if (!entry.path.empty()) {
            std::remove(entry.path.c_str());
        }
    }
    se_temp_lru_.clear();
    se_temp_bytes_ = 0;
    for (auto& stale : se_temp_deferred_unlinks_) {
        if (!stale.empty()) {
            std::remove(stale.c_str());
        }
    }
    se_temp_deferred_unlinks_.clear();
    for (auto& slot : stream_tmp_slot_) {
        slot = 0;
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
