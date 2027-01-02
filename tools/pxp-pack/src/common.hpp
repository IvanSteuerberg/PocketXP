// SPDX-License-Identifier: MIT
#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "pocketxp/pal/graphics.hpp"

namespace pxp_pack {

enum class AssetType : std::uint8_t {
    Raw = 0,
    TexPica = 1,
    AudAdpcm = 2,
    ScriptPatch = 3,
};

enum class CompressionType : std::uint8_t {
    None = 0,
    Lz4 = 1,
};

enum class TexFormatOption : std::uint8_t {
    Auto = 0,
    Rgba5551 = 1,
    Rgba4444 = 2,
    Rgba8888 = 3,
    Etc1a4 = 4,
};

enum class AudioModeOption : std::uint8_t {
    Adpcm = 0,
    Raw = 1,
    // Short SFX (and audio/se/, audio/me/) become AUD_ADPCM; long OGG music
    // (audio/bgm/, audio/bgs/) is preserved verbatim as RAW for Tremor streaming.
    Hybrid = 2,
};

// Threshold for hybrid audio mode: audio larger than this that is not an SE path
// needs a preserved OGG stream rather than ADPCM.
inline constexpr std::size_t kHybridShortAudioBytes = 512u * 1024u;

// FAT32 single-file size limit used to guard SD-card copyability.
inline constexpr std::uint64_t kFat32MaxFileBytes = 4294967295ULL;

// Archive header flags (docs/specs/pxp-archive-format.md).
inline constexpr std::uint32_t kPxpHeaderSize = 64;
inline constexpr std::uint32_t kPxpIndexEntrySize = 32;
inline constexpr std::uint32_t kPxpPayloadAlign = 64;
inline constexpr std::uint16_t kPxpVersionMajor = 1;
inline constexpr std::uint16_t kPxpVersionMinor = 0;
inline constexpr std::uint32_t kPxpFlagHasScriptPatches = 1u << 0;

// TEX_PICA payload header flags (offset 0x0F of serialized TexPicaHeader).
// Row 0 is ALWAYS top row when kTexFlagRowOrderTopToBottom is set.
inline constexpr std::uint8_t kTexFlagRowOrderTopToBottom = 1u << 0;
inline constexpr std::uint8_t kTexFlagHasAlpha = 1u << 1;
inline constexpr std::uint8_t kTexFlagSmoothAlpha = 1u << 2;
inline constexpr std::uint8_t kTexFlagPaginated = 1u << 3;

// Index entry asset_flags bits.
inline constexpr std::uint16_t kAssetFlagTexHasAlpha = 1u << 0;
inline constexpr std::uint16_t kAssetFlagTexSmoothAlpha = 1u << 1;
inline constexpr std::uint16_t kAssetFlagTexPaginated = 1u << 2;
inline constexpr std::uint16_t kAssetFlagTexTopToBottom = 1u << 3;

inline constexpr std::uint16_t kAssetFlagAudHasLoop = 1u << 0;
inline constexpr std::uint16_t kAssetFlagAudStereo = 1u << 1;

inline constexpr std::uint16_t kAssetFlagScriptRuby18Patched = 1u << 0;

// 64-bit FNV-1a hash matching PXP v1 index specification.
inline std::uint64_t fnv1a_64(std::string_view text) noexcept {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char ch : text) {
        hash ^= static_cast<std::uint64_t>(ch);
        hash *= 1099511628211ULL;
    }
    return hash;
}

inline std::uint16_t read_u16_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

inline std::uint32_t read_u32_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t read_u64_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint64_t>(read_u32_le(p)) |
           (static_cast<std::uint64_t>(read_u32_le(p + 4)) << 32);
}

inline void write_u16_le(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

inline void write_i16_le(std::uint8_t* p, std::int16_t v) noexcept {
    std::uint16_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    write_u16_le(p, bits);
}

inline void write_u32_le(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

inline void write_u64_le(std::uint8_t* p, std::uint64_t v) noexcept {
    write_u32_le(p, static_cast<std::uint32_t>(v & 0xFFFFFFFFULL));
    write_u32_le(p + 4, static_cast<std::uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}

inline std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment) noexcept {
    if (alignment == 0) {
        return value;
    }
    const std::uint64_t rem = value % alignment;
    return rem == 0 ? value : (value + (alignment - rem));
}

inline std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

inline std::string normalize_rel_path(std::string_view raw) {
    std::string s;
    s.reserve(raw.size());
    bool prev_slash = false;
    for (char ch : raw) {
        char c = (ch == '\\') ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (c == '/') {
            if (s.empty() || prev_slash) {
                continue;
            }
            prev_slash = true;
            s.push_back('/');
        } else {
            prev_slash = false;
            s.push_back(c);
        }
    }
    while (s.size() >= 2 && s[0] == '.' && s[1] == '/') {
        s.erase(0, 2);
    }
    while (!s.empty() && s.back() == '/') {
        s.pop_back();
    }
    return s;
}

inline std::string path_extension_lower(std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
        return {};
    }
    return to_lower_ascii(path.substr(dot));
}

inline std::string strip_extension(std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
        return std::string(path);
    }
    return std::string(path.substr(0, dot));
}

inline bool is_desktop_junk_path(std::string_view norm_path) {
    const std::size_t slash = norm_path.find_last_of('/');
    const std::string_view base =
        (slash == std::string_view::npos) ? norm_path : norm_path.substr(slash + 1);
    if (base == "thumbs.db" || base == ".ds_store" || base == "desktop.ini") {
        return true;
    }
    const std::string ext = path_extension_lower(norm_path);
    return ext == ".exe" || ext == ".dll" || ext == ".lnk" || ext == ".pdb" ||
           ext == ".mhtml" || ext == ".pdf" || ext == ".pyc" || ext == ".so" ||
           ext == ".dylib" || ext == ".pxp";
}

inline bool is_image_ext(std::string_view ext) noexcept {
    return ext == ".png" || ext == ".bmp" || ext == ".gif";
}

inline bool is_audio_ext(std::string_view ext) noexcept {
    return ext == ".wav" || ext == ".ogg" || ext == ".mp3" || ext == ".mid" || ext == ".midi";
}

inline bool is_compressible_raw_ext(std::string_view ext) noexcept {
    return ext == ".rxdata" || ext == ".dat" || ext == ".json" || ext == ".ttf" ||
           ext == ".otf" || ext == ".rb" || ext == ".txt" || ext == ".ini" ||
           ext == ".xml" || ext == ".yaml" || ext == ".yml";
}

inline const char* pixel_format_name(pocketxp::pal::PixelFormat fmt) noexcept {
    switch (fmt) {
        case pocketxp::pal::PixelFormat::ETC1: return "ETC1";
        case pocketxp::pal::PixelFormat::ETC1A4: return "ETC1A4";
        case pocketxp::pal::PixelFormat::RGBA5551: return "RGBA5551";
        case pocketxp::pal::PixelFormat::RGBA4444: return "RGBA4444";
        case pocketxp::pal::PixelFormat::RGBA8888: return "RGBA8888";
    }
    return "UNKNOWN";
}

struct PackOptions {
    std::string input_path;
    std::string output_path;
    std::size_t threads = 0;  // 0 = auto-detect hardware concurrency
    TexFormatOption tex_format = TexFormatOption::Auto;
    AudioModeOption audio_mode = AudioModeOption::Hybrid;
    CompressionType compress_raw = CompressionType::Lz4;
    CompressionType compress_tex = CompressionType::Lz4;
    std::uint32_t audio_max_rate = 0;  // 0 = keep original sample rate
    // Optional .sf2 SoundFont used for offline MIDI rendering via fluidsynth.
    // Empty = auto-detect from mkxp.json (loose directory input) or skip rendering.
    std::string soundfont_path;
    bool rewrite_ruby18 = false;
    std::string report_json_path;
};

struct PackStats {
    std::uint64_t files_scanned = 0;
    std::uint64_t files_packed = 0;
    std::uint64_t files_skipped_junk = 0;
    std::uint64_t input_bytes = 0;
    std::uint64_t output_bytes = 0;
    std::uint64_t raw_count = 0;
    std::uint64_t raw_compressed_count = 0;
    std::uint64_t tex_count = 0;
    std::uint64_t tex_pages_total = 0;
    std::uint64_t tex_paginated_count = 0;
    std::uint64_t tex_etc1_count = 0;
    std::uint64_t tex_etc1a4_count = 0;
    std::uint64_t tex_rgba5551_count = 0;
    std::uint64_t tex_rgba4444_count = 0;
    std::uint64_t tex_rgba8888_count = 0;
    std::uint64_t tex_output_bytes = 0;
    std::uint64_t tex_uncompressed_bytes = 0;
    std::uint64_t tex_compressed_count = 0;
    std::uint64_t aud_adpcm_count = 0;
    std::uint64_t aud_raw_fallback_count = 0;
    std::size_t aud_midi_rendered_count = 0;
    std::uint64_t aud_output_bytes = 0;
    std::uint64_t raw_output_bytes = 0;
    std::uint64_t script_patch_count = 0;
    double elapsed_ms = 0.0;
    std::string warnings_summary;
    std::uint64_t warning_count = 0;
};

}  // namespace pxp_pack
