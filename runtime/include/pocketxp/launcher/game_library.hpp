// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "pocketxp/vfs/vfs.hpp"

namespace pocketxp::launcher {

enum class GameFormat : std::uint8_t {
    Pxp = 0,
    Rgssad = 1,
    Directory = 2,
};

enum class ThumbnailSource : std::uint8_t {
    Procedural = 0,
    Cache = 1,
    CoverOverride = 2,
    IconAsset = 3,
    TitleAsset = 4,
};

struct ThumbnailImage {
    static constexpr std::uint32_t kDefaultWidth = 96;
    static constexpr std::uint32_t kDefaultHeight = 72;

    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgba;  // width * height * 4
    ThumbnailSource source = ThumbnailSource::Procedural;

    bool valid() const noexcept {
        return width > 0 && height > 0 &&
               rgba.size() == static_cast<std::size_t>(width) * height * 4U;
    }
};

struct LauncherEntry {
    std::string path;           // Full path to .pxp, .rgssad/.rgss2a/.rgss3a, or directory
    std::string slug;           // Sanitized slug (e.g. "my_rpg")
    std::string filename;       // Basename on disk
    std::string display_title;  // Parsed from Game.ini Title= or cleaned filename stem
    GameFormat format = GameFormat::Pxp;
    std::uint64_t size_bytes = 0;
    std::uint64_t mtime_epoch = 0;
    std::size_t save_count = 0;
    std::size_t backup_count = 0;
    ThumbnailImage thumbnail;
};

struct LibraryScanOptions {
    std::string games_dir;
    std::string saves_dir;
    std::string covers_dir;
    std::string thumb_cache_dir;
    std::uint32_t thumb_width = ThumbnailImage::kDefaultWidth;
    std::uint32_t thumb_height = ThumbnailImage::kDefaultHeight;
    bool load_thumbnails = true;
};

// Sanitizes a game archive or folder path into a safe lowercase ASCII slug (<= 40 chars).
std::string sanitize_game_slug(std::string_view game_path);

// Returns a short format pill label ("PXP", "RGSSAD", "DIR").
const char* format_pill_label(GameFormat fmt) noexcept;

// Formats a file size compactly ("1.3 GB", "48.2 MB", "612 KB", or "DIR" when is_dir).
std::string format_size_short(std::uint64_t bytes, bool is_dir = false);

// Parses Title= from a Game.ini payload (handles UTF-8 BOM, [Game] section, CRLF, quotes).
std::string parse_game_ini_title(std::string_view ini_bytes);

// Generates a clean-room deterministic procedural badge with the game's initials and accent palette.
ThumbnailImage generate_procedural_badge(std::string_view title,
                                         std::string_view slug,
                                         std::uint32_t width = ThumbnailImage::kDefaultWidth,
                                         std::uint32_t height = ThumbnailImage::kDefaultHeight);

// Aspect-preserving box-sampled RGBA8888 resize onto a dark-slate canvas of (dst_w x dst_h).
bool scale_rgba_to_thumbnail(const std::uint8_t* src_rgba,
                             std::uint32_t src_w,
                             std::uint32_t src_h,
                             std::uint32_t dst_w,
                             std::uint32_t dst_h,
                             ThumbnailImage& out,
                             ThumbnailSource source = ThumbnailSource::IconAsset);

// Extracts an icon or Graphics/Titles/* thumbnail from an open VFS (supporting both raw PNG/BMP/GIF
// and pre-swizzled TEX_PICA inside .pxp with bounded single-page memory).
bool extract_thumbnail_from_vfs(const vfs::IVfs& vfs,
                                std::uint32_t dst_w,
                                std::uint32_t dst_h,
                                ThumbnailImage& out);

// Compact thumbnail cache I/O (<thumb_cache_dir>/<slug>.pxpt, atomic .tmp write).
bool load_cached_thumbnail(const std::string& cache_path,
                           std::uint64_t expected_size,
                           std::uint64_t expected_mtime,
                           std::uint32_t expected_w,
                           std::uint32_t expected_h,
                           ThumbnailImage& out);

bool save_cached_thumbnail(const std::string& cache_path,
                           std::uint64_t source_size,
                           std::uint64_t source_mtime,
                           const ThumbnailImage& thumb);

// Scans `opts.games_dir` for .pxp, .rgssad/.rgss2a/.rgss3a, and loose game directories,
// extracts Game.ini display titles, save/backup counts, and cover/icon/title/procedural thumbnails.
std::vector<LauncherEntry> scan_game_library(const LibraryScanOptions& opts);

}  // namespace pocketxp::launcher
