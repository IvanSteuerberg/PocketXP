// SPDX-License-Identifier: MIT
#include "pocketxp/launcher/game_library.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

#include "image_decode.hpp"
#include "pocketxp/core/atomic_save.hpp"
#include "pocketxp/rgss/pica_swizzle.hpp"
#include "pocketxp/vfs/loose_dir_vfs.hpp"
#include "pocketxp/vfs/pxp_archive_vfs.hpp"
#include "pocketxp/vfs/rgssad_vfs.hpp"
#include "pocketxp/vfs/save_backup_manager.hpp"

namespace pocketxp::launcher {
namespace {

constexpr char kThumbCacheMagic[4] = {'P', 'X', 'P', 'T'};
constexpr std::uint32_t kThumbCacheVersion = 1;
constexpr std::size_t kThumbCacheHeaderSize = 28;
constexpr std::size_t kMaxRawImageBytes = 4U * 1024U * 1024U;
constexpr std::size_t kMaxPicaPageBytes = 4U * 1024U * 1024U;

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string trim_ascii(std::string_view s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

std::string lower_ext(std::string_view name) {
    const std::size_t dot = name.find_last_of('.');
    const std::size_t sep = name.find_last_of("/\\");
    if (dot == std::string_view::npos || (sep != std::string_view::npos && dot < sep)) {
        return {};
    }
    return lower_ascii(name.substr(dot));
}

std::uint64_t fnv1a_64(std::string_view s) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

void write_u16_le(std::uint8_t* dst, std::uint16_t v) noexcept {
    dst[0] = static_cast<std::uint8_t>(v & 0xFFU);
    dst[1] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
}

void write_u32_le(std::uint8_t* dst, std::uint32_t v) noexcept {
    dst[0] = static_cast<std::uint8_t>(v & 0xFFU);
    dst[1] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    dst[2] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    dst[3] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
}

void write_u64_le(std::uint8_t* dst, std::uint64_t v) noexcept {
    for (unsigned i = 0; i < 8; ++i) {
        dst[i] = static_cast<std::uint8_t>((v >> (i * 8U)) & 0xFFU);
    }
}

std::uint16_t read_u16_le(const std::uint8_t* src) noexcept {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(src[0]) |
                                      (static_cast<std::uint16_t>(src[1]) << 8U));
}

std::uint32_t read_u32_le(const std::uint8_t* src) noexcept {
    return static_cast<std::uint32_t>(src[0]) |
           (static_cast<std::uint32_t>(src[1]) << 8U) |
           (static_cast<std::uint32_t>(src[2]) << 16U) |
           (static_cast<std::uint32_t>(src[3]) << 24U);
}

std::uint64_t read_u64_le(const std::uint8_t* src) noexcept {
    std::uint64_t v = 0;
    for (unsigned i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(src[i]) << (i * 8U);
    }
    return v;
}

bool ensure_parent_dirs(const std::string& path) {
    std::size_t pos = 0;
    if (path.size() >= 6 && lower_ascii(path.substr(0, 6)) == "sdmc:/") {
        pos = 6;
    } else if (!path.empty() && path[0] == '/') {
        pos = 1;
    }
    while (true) {
        const std::size_t slash = path.find('/', pos);
        if (slash == std::string::npos) break;
        const std::string sub = path.substr(0, slash);
        if (!sub.empty()) {
            ::mkdir(sub.c_str(), 0755);
        }
        pos = slash + 1;
    }
    return true;
}

std::array<std::uint8_t, 7> badge_glyph_5x7(char c) noexcept {
    const char up = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    switch (up) {
        case '0': return {{0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}};
        case '1': return {{0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}};
        case '2': return {{0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}};
        case '3': return {{0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}};
        case '4': return {{0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}};
        case '5': return {{0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}};
        case '6': return {{0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}};
        case '7': return {{0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}};
        case '8': return {{0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}};
        case '9': return {{0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}};
        case 'A': return {{0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}};
        case 'B': return {{0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}};
        case 'C': return {{0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}};
        case 'D': return {{0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}};
        case 'E': return {{0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}};
        case 'F': return {{0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}};
        case 'G': return {{0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}};
        case 'H': return {{0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}};
        case 'I': return {{0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}};
        case 'J': return {{0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C}};
        case 'K': return {{0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}};
        case 'L': return {{0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}};
        case 'M': return {{0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}};
        case 'N': return {{0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}};
        case 'O': return {{0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}};
        case 'P': return {{0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}};
        case 'Q': return {{0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}};
        case 'R': return {{0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}};
        case 'S': return {{0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}};
        case 'T': return {{0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}};
        case 'U': return {{0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}};
        case 'V': return {{0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}};
        case 'W': return {{0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}};
        case 'X': return {{0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}};
        case 'Y': return {{0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}};
        case 'Z': return {{0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}};
        default:  return {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
    }
}

std::string extract_initials(std::string_view title, std::string_view slug) {
    std::string_view src = !title.empty() ? title : slug;
    std::string out;
    bool new_word = true;
    for (char ch : src) {
        const unsigned char uc = static_cast<unsigned char>(ch);
        if (std::isalnum(uc)) {
            if (new_word) {
                out.push_back(static_cast<char>(std::toupper(uc)));
                if (out.size() == 2) return out;
                new_word = false;
            }
        } else {
            new_word = true;
        }
    }
    if (out.size() < 2) {
        for (char ch : src) {
            const unsigned char uc = static_cast<unsigned char>(ch);
            if (std::isalnum(uc)) {
                const char up = static_cast<char>(std::toupper(uc));
                if (out.empty()) {
                    out.push_back(up);
                } else if (out.size() == 1) {
                    // Pick second alphanumeric character in the first word.
                    if (out[0] != up || src.size() >= 2) {
                        out.push_back(up);
                        break;
                    }
                }
            }
        }
    }
    if (out.empty()) return "PX";
    return out;
}

pal::PixelFormat to_pal_pixel_format(vfs::PicaPixelFormat fmt) noexcept {
    switch (fmt) {
        case vfs::PicaPixelFormat::Etc1:     return pal::PixelFormat::ETC1;
        case vfs::PicaPixelFormat::Etc1A4:   return pal::PixelFormat::ETC1A4;
        case vfs::PicaPixelFormat::Rgba5551: return pal::PixelFormat::RGBA5551;
        case vfs::PicaPixelFormat::Rgba4444: return pal::PixelFormat::RGBA4444;
        case vfs::PicaPixelFormat::Rgba8888: return pal::PixelFormat::RGBA8888;
    }
    return pal::PixelFormat::RGBA8888;
}

bool is_supported_image_ext(const std::string& ext) noexcept {
    return ext == ".png" || ext == ".bmp" || ext == ".gif";
}

bool decode_vfs_image_entry(const vfs::IVfs& vfs,
                            const vfs::VfsEntry& entry,
                            std::uint32_t dst_w,
                            std::uint32_t dst_h,
                            ThumbnailSource source,
                            ThumbnailImage& out) {
    // Fast bounded TEX_PICA path for .pxp archives: decode only page 0.
    if (entry.asset_type == vfs::VfsAssetType::TexPica) {
        const auto* pxp = dynamic_cast<const vfs::PxpArchiveVfs*>(&vfs);
        if (!pxp) return false;
        vfs::TexPicaMeta meta;
        if (pxp->read_tex_pica_meta(entry.path, meta) != vfs::VfsError::Ok) {
            return false;
        }
        if (meta.pages.empty()) return false;
        const vfs::TexPicaPage& p0 = meta.pages[0];
        if (p0.byte_size == 0 || p0.byte_size > kMaxPicaPageBytes ||
            p0.logical_w == 0 || p0.logical_h == 0 || p0.logical_w > 1024 || p0.logical_h > 1024) {
            return false;
        }
        std::vector<std::uint8_t> page_bytes(p0.byte_size);
        if (pxp->read_tex_pica_page(entry.path, p0, page_bytes.data(), page_bytes.size()) !=
            vfs::VfsError::Ok) {
            return false;
        }
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(p0.logical_w) * p0.logical_h * 4U);
        if (!rgss::pica::unswizzle_pica_to_rgba(page_bytes.data(),
                                                page_bytes.size(),
                                                p0.page_w_pot,
                                                p0.page_h_pot,
                                                p0.logical_w,
                                                p0.logical_h,
                                                to_pal_pixel_format(meta.pixel_format),
                                                rgba.data(),
                                                p0.logical_w)) {
            return false;
        }
        return scale_rgba_to_thumbnail(
            rgba.data(), p0.logical_w, p0.logical_h, dst_w, dst_h, out, source);
    }

    // Standard raw image asset (PNG / BMP / GIF).
    if (entry.size == 0 || entry.size > kMaxRawImageBytes) {
        return false;
    }
    std::vector<std::uint8_t> raw;
    if (vfs.read_file(entry.path, raw) != vfs::VfsError::Ok || raw.empty()) {
        return false;
    }
    rgss::image::DecodedImage decoded;
    if (!rgss::image::decode_image_memory(raw.data(), raw.size(), decoded, nullptr)) {
        return false;
    }
    return scale_rgba_to_thumbnail(
        decoded.rgba.data(), decoded.width, decoded.height, dst_w, dst_h, out, source);
}

bool try_load_cover_override(const std::string& covers_dir,
                             const std::string& slug,
                             std::uint32_t dst_w,
                             std::uint32_t dst_h,
                             ThumbnailImage& out) {
    if (covers_dir.empty() || slug.empty()) return false;
    static constexpr const char* kExts[] = {".png", ".bmp", ".gif"};
    for (const char* ext : kExts) {
        const std::string p = covers_dir + "/" + slug + ext;
        struct stat st {};
        if (::stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (st.st_size <= 0 || static_cast<std::size_t>(st.st_size) > kMaxRawImageBytes) continue;
        rgss::image::DecodedImage decoded;
        if (rgss::image::decode_image_file(p, decoded, nullptr)) {
            if (scale_rgba_to_thumbnail(decoded.rgba.data(),
                                        decoded.width,
                                        decoded.height,
                                        dst_w,
                                        dst_h,
                                        out,
                                        ThumbnailSource::CoverOverride)) {
                return true;
            }
        }
    }
    return false;
}

std::string clean_stem_title(std::string_view filename) {
    std::string base(filename);
    const std::string ext = lower_ext(base);
    if (ext == ".pxp" || ext == ".rgssad" || ext == ".rgss2a" || ext == ".rgss3a") {
        base = base.substr(0, base.size() - ext.size());
    }
    for (char& ch : base) {
        if (ch == '_' || ch == '-') ch = ' ';
    }
    return trim_ascii(base);
}

}  // namespace

std::string sanitize_game_slug(std::string_view game_path) {
    std::string base(game_path);
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) {
        base.pop_back();
    }
    const std::size_t sep = base.find_last_of("/\\");
    if (sep != std::string::npos) {
        base = base.substr(sep + 1);
    }
    const std::string ext = lower_ext(base);
    if (ext == ".pxp" || ext == ".rgssad" || ext == ".rgss2a" || ext == ".rgss3a") {
        base = base.substr(0, base.size() - ext.size());
    }
    std::string slug;
    slug.reserve(base.size());
    bool last_underscore = false;
    for (char ch : base) {
        const unsigned char uc = static_cast<unsigned char>(ch);
        if (std::isalnum(uc)) {
            slug.push_back(static_cast<char>(std::tolower(uc)));
            last_underscore = false;
        } else if (ch == '-' || ch == '_') {
            if (!slug.empty() && !last_underscore) {
                slug.push_back(ch);
                last_underscore = (ch == '_');
            }
        } else if (!slug.empty() && !last_underscore) {
            slug.push_back('_');
            last_underscore = true;
        }
        if (slug.size() >= 40) break;
    }
    while (!slug.empty() && (slug.back() == '_' || slug.back() == '-')) {
        slug.pop_back();
    }
    if (slug.empty()) {
        return "default";
    }
    return slug;
}

const char* format_pill_label(GameFormat fmt) noexcept {
    switch (fmt) {
        case GameFormat::Pxp:       return "PXP";
        case GameFormat::Rgssad:    return "RGSSAD";
        case GameFormat::Directory: return "DIR";
    }
    return "GAME";
}

std::string format_size_short(std::uint64_t bytes, bool is_dir) {
    if (is_dir) return "DIR";
    char buf[32];
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.2f GB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f MB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%llu KB",
                      static_cast<unsigned long long>((bytes + 512ULL) / 1024ULL));
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::string parse_game_ini_title(std::string_view ini_bytes) {
    if (ini_bytes.size() >= 3 && static_cast<unsigned char>(ini_bytes[0]) == 0xEF &&
        static_cast<unsigned char>(ini_bytes[1]) == 0xBB &&
        static_cast<unsigned char>(ini_bytes[2]) == 0xBF) {
        ini_bytes.remove_prefix(3);
    }

    bool in_game_section = true;  // Allow sectionless Game.ini fallback
    bool saw_any_section = false;
    std::string fallback_title;

    std::size_t pos = 0;
    while (pos < ini_bytes.size()) {
        std::size_t nl = ini_bytes.find('\n', pos);
        if (nl == std::string_view::npos) nl = ini_bytes.size();
        std::string line = trim_ascii(ini_bytes.substr(pos, nl - pos));
        pos = (nl < ini_bytes.size()) ? nl + 1 : ini_bytes.size();

        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            saw_any_section = true;
            const std::string sec = lower_ascii(trim_ascii(line.substr(1, line.size() - 2)));
            in_game_section = (sec == "game");
            continue;
        }

        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = lower_ascii(trim_ascii(line.substr(0, eq)));
        if (key != "title") continue;

        std::string val = trim_ascii(line.substr(eq + 1));
        if (val.size() >= 2 &&
            ((val.front() == '"' && val.back() == '"') ||
             (val.front() == '\'' && val.back() == '\''))) {
            val = trim_ascii(val.substr(1, val.size() - 2));
        }
        if (val.empty()) continue;

        if (in_game_section) {
            return val;
        }
        if (fallback_title.empty() && !saw_any_section) {
            fallback_title = val;
        }
    }
    return fallback_title;
}

ThumbnailImage generate_procedural_badge(std::string_view title,
                                         std::string_view slug,
                                         std::uint32_t width,
                                         std::uint32_t height) {
    ThumbnailImage img;
    if (width == 0 || height == 0) return img;
    img.width = width;
    img.height = height;
    img.source = ThumbnailSource::Procedural;
    img.rgba.assign(static_cast<std::size_t>(width) * height * 4U, 0);

    // 6 clean-room dark-mode accent pairs (top RGB, bottom RGB, border RGB).
    struct Palette {
        std::array<std::uint8_t, 3> top;
        std::array<std::uint8_t, 3> bot;
        std::array<std::uint8_t, 3> accent;
    };
    static constexpr Palette kPalettes[6] = {
        {{{24, 58, 92}},   {{14, 24, 44}}, {{56, 189, 248}}},  // Cyan
        {{{20, 74, 62}},   {{13, 30, 34}}, {{52, 211, 153}}},  // Emerald
        {{{76, 42, 98}},   {{26, 18, 46}}, {{192, 132, 252}}}, // Violet
        {{{96, 58, 22}},   {{38, 22, 16}}, {{251, 191, 36}}},  // Amber
        {{{92, 34, 54}},   {{34, 16, 28}}, {{251, 113, 133}}}, // Rose
        {{{36, 54, 102}},  {{16, 22, 46}}, {{96, 165, 250}}},  // Indigo
    };
    const std::uint64_t hash = fnv1a_64(!slug.empty() ? slug : title);
    const Palette& pal = kPalettes[hash % 6U];

    // Smooth vertical gradient background + subtle diagonal sheen + 2px accent border.
    for (std::uint32_t y = 0; y < height; ++y) {
        const float ty = (height > 1) ? static_cast<float>(y) / static_cast<float>(height - 1) : 0.0f;
        for (std::uint32_t x = 0; x < width; ++x) {
            const bool border = (x < 2 || y < 2 || x + 2 >= width || y + 2 >= height);
            const std::size_t off = (static_cast<std::size_t>(y) * width + x) * 4U;
            if (border) {
                img.rgba[off + 0] = pal.accent[0];
                img.rgba[off + 1] = pal.accent[1];
                img.rgba[off + 2] = pal.accent[2];
                img.rgba[off + 3] = 255;
            } else {
                const float sheen = (x + y < (width + height) / 2) ? 8.0f : 0.0f;
                for (int c = 0; c < 3; ++c) {
                    const float v = static_cast<float>(pal.top[c]) * (1.0f - ty) +
                                    static_cast<float>(pal.bot[c]) * ty + sheen;
                    img.rgba[off + c] =
                        static_cast<std::uint8_t>(std::clamp<int>(static_cast<int>(v), 0, 255));
                }
                img.rgba[off + 3] = 255;
            }
        }
    }

    // Accent strip near bottom.
    const std::uint32_t strip_y = (height > 10) ? (height - 8) : 0;
    for (std::uint32_t y = strip_y; y + 2 < height && y < strip_y + 3; ++y) {
        for (std::uint32_t x = 6; x + 6 < width; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * width + x) * 4U;
            img.rgba[off + 0] = pal.accent[0];
            img.rgba[off + 1] = pal.accent[1];
            img.rgba[off + 2] = pal.accent[2];
            img.rgba[off + 3] = 255;
        }
    }

    // Centered crisp 2-letter initials (scaled to fit thumbnail cleanly).
    const std::string initials = extract_initials(title, slug);
    const int scale = std::max(1, static_cast<int>(std::min(width, height) / 22U));
    const int text_w = static_cast<int>(initials.size()) * 6 * scale - scale;
    const int text_h = 7 * scale;
    const int start_x = (static_cast<int>(width) - text_w) / 2;
    const int start_y = (static_cast<int>(height) - text_h) / 2 - 2;

    for (std::size_t ci = 0; ci < initials.size(); ++ci) {
        const auto rows = badge_glyph_5x7(initials[ci]);
        const int gx = start_x + static_cast<int>(ci) * 6 * scale;
        for (int r = 0; r < 7; ++r) {
            for (int col = 0; col < 5; ++col) {
                if (((rows[static_cast<std::size_t>(r)] >> (4 - col)) & 1U) == 0) continue;
                for (int sy = 0; sy < scale; ++sy) {
                    for (int sx = 0; sx < scale; ++sx) {
                        const int px = gx + col * scale + sx;
                        const int py = start_y + r * scale + sy;
                        // Subtle 1px drop shadow.
                        if (px + 1 >= 2 && px + 1 < static_cast<int>(width) - 2 &&
                            py + 1 >= 2 && py + 1 < static_cast<int>(height) - 2) {
                            const std::size_t soff =
                                (static_cast<std::size_t>(py + 1) * width +
                                 static_cast<std::size_t>(px + 1)) *
                                4U;
                            img.rgba[soff + 0] = 8;
                            img.rgba[soff + 1] = 12;
                            img.rgba[soff + 2] = 22;
                            img.rgba[soff + 3] = 255;
                        }
                        if (px >= 2 && px < static_cast<int>(width) - 2 &&
                            py >= 2 && py < static_cast<int>(height) - 2) {
                            const std::size_t off =
                                (static_cast<std::size_t>(py) * width +
                                 static_cast<std::size_t>(px)) *
                                4U;
                            img.rgba[off + 0] = 248;
                            img.rgba[off + 1] = 250;
                            img.rgba[off + 2] = 252;
                            img.rgba[off + 3] = 255;
                        }
                    }
                }
            }
        }
    }

    return img;
}

bool scale_rgba_to_thumbnail(const std::uint8_t* src_rgba,
                             std::uint32_t src_w,
                             std::uint32_t src_h,
                             std::uint32_t dst_w,
                             std::uint32_t dst_h,
                             ThumbnailImage& out,
                             ThumbnailSource source) {
    if (!src_rgba || src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) {
        return false;
    }

    out.width = dst_w;
    out.height = dst_h;
    out.source = source;
    out.rgba.assign(static_cast<std::size_t>(dst_w) * dst_h * 4U, 0);

    // Fill letterbox background with dark slate.
    for (std::size_t i = 0; i < static_cast<std::size_t>(dst_w) * dst_h; ++i) {
        out.rgba[i * 4U + 0] = 16;
        out.rgba[i * 4U + 1] = 24;
        out.rgba[i * 4U + 2] = 42;
        out.rgba[i * 4U + 3] = 255;
    }

    // Fit aspect ratio inside (dst_w x dst_h) while centering.
    const double scale_x = static_cast<double>(dst_w) / static_cast<double>(src_w);
    const double scale_y = static_cast<double>(dst_h) / static_cast<double>(src_h);
    const double scale = std::min(scale_x, scale_y);
    const std::uint32_t fit_w =
        std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::lround(src_w * scale)), 1, dst_w);
    const std::uint32_t fit_h =
        std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::lround(src_h * scale)), 1, dst_h);
    const std::uint32_t off_x = (dst_w - fit_w) / 2U;
    const std::uint32_t off_y = (dst_h - fit_h) / 2U;

    // Box-averaged sampling per destination pixel for clean downscaling without aliasing.
    for (std::uint32_t dy = 0; dy < fit_h; ++dy) {
        const std::uint32_t sy0 =
            static_cast<std::uint32_t>((static_cast<std::uint64_t>(dy) * src_h) / fit_h);
        const std::uint32_t sy1 = std::max<std::uint32_t>(
            sy0 + 1U,
            static_cast<std::uint32_t>((static_cast<std::uint64_t>(dy + 1U) * src_h) / fit_h));
        const std::uint32_t sy_end = std::min(sy1, src_h);

        for (std::uint32_t dx = 0; dx < fit_w; ++dx) {
            const std::uint32_t sx0 =
                static_cast<std::uint32_t>((static_cast<std::uint64_t>(dx) * src_w) / fit_w);
            const std::uint32_t sx1 = std::max<std::uint32_t>(
                sx0 + 1U,
                static_cast<std::uint32_t>((static_cast<std::uint64_t>(dx + 1U) * src_w) / fit_w));
            const std::uint32_t sx_end = std::min(sx1, src_w);

            std::uint64_t sum_r = 0;
            std::uint64_t sum_g = 0;
            std::uint64_t sum_b = 0;
            std::uint64_t sum_a = 0;
            std::uint64_t count = 0;

            // Subsample large spans so 1024x1024 -> 96x72 stays ultra-fast on ARM11.
            const std::uint32_t step_y = std::max<std::uint32_t>(1U, (sy_end - sy0) / 4U);
            const std::uint32_t step_x = std::max<std::uint32_t>(1U, (sx_end - sx0) / 4U);
            for (std::uint32_t sy = sy0; sy < sy_end; sy += step_y) {
                const std::uint8_t* row = src_rgba + static_cast<std::size_t>(sy) * src_w * 4U;
                for (std::uint32_t sx = sx0; sx < sx_end; sx += step_x) {
                    const std::uint8_t* px = row + static_cast<std::size_t>(sx) * 4U;
                    sum_r += px[0];
                    sum_g += px[1];
                    sum_b += px[2];
                    sum_a += px[3];
                    ++count;
                }
            }
            if (count == 0) continue;

            const std::uint32_t r = static_cast<std::uint32_t>(sum_r / count);
            const std::uint32_t g = static_cast<std::uint32_t>(sum_g / count);
            const std::uint32_t b = static_cast<std::uint32_t>(sum_b / count);
            const std::uint32_t a = static_cast<std::uint32_t>(sum_a / count);

            const std::size_t doff =
                (static_cast<std::size_t>(off_y + dy) * dst_w + (off_x + dx)) * 4U;
            // Alpha-blend onto dark slate background so transparent icons look crisp.
            const std::uint32_t inv = 255U - a;
            out.rgba[doff + 0] = static_cast<std::uint8_t>((r * a + out.rgba[doff + 0] * inv) / 255U);
            out.rgba[doff + 1] = static_cast<std::uint8_t>((g * a + out.rgba[doff + 1] * inv) / 255U);
            out.rgba[doff + 2] = static_cast<std::uint8_t>((b * a + out.rgba[doff + 2] * inv) / 255U);
            out.rgba[doff + 3] = 255;
        }
    }

    return true;
}

bool extract_thumbnail_from_vfs(const vfs::IVfs& vfs,
                                std::uint32_t dst_w,
                                std::uint32_t dst_h,
                                ThumbnailImage& out) {
    // 1. Check dedicated icon paths first.
    static constexpr const char* kIconCandidates[] = {
        "icon.png",
        "Graphics/Icon.png",
        "Graphics/Icons/icon.png",
        "Graphics/Windowskins/icon.png",
    };
    for (const char* cand : kIconCandidates) {
        vfs::VfsEntry st;
        if (vfs.stat(cand, st) == vfs::VfsError::Ok) {
            if (decode_vfs_image_entry(vfs, st, dst_w, dst_h, ThumbnailSource::IconAsset, out)) {
                return true;
            }
        }
    }

    // 2. Fall back to the first usable asset under Graphics/Titles/.
    std::vector<vfs::VfsEntry> titles = vfs.list_prefix("Graphics/Titles");
    std::sort(titles.begin(), titles.end(), [](const vfs::VfsEntry& a, const vfs::VfsEntry& b) {
        return lower_ascii(a.path) < lower_ascii(b.path);
    });
    for (const auto& entry : titles) {
        const std::string ext = lower_ext(entry.path);
        if (entry.asset_type != vfs::VfsAssetType::TexPica && !is_supported_image_ext(ext)) {
            continue;
        }
        if (decode_vfs_image_entry(vfs, entry, dst_w, dst_h, ThumbnailSource::TitleAsset, out)) {
            return true;
        }
    }

    return false;
}

bool load_cached_thumbnail(const std::string& cache_path,
                           std::uint64_t expected_size,
                           std::uint64_t expected_mtime,
                           std::uint32_t expected_w,
                           std::uint32_t expected_h,
                           ThumbnailImage& out) {
    std::FILE* fp = std::fopen(cache_path.c_str(), "rb");
    if (!fp) return false;

    std::uint8_t hdr[kThumbCacheHeaderSize];
    if (std::fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        std::fclose(fp);
        return false;
    }
    if (std::memcmp(hdr, kThumbCacheMagic, 4) != 0) {
        std::fclose(fp);
        return false;
    }
    const std::uint32_t ver = read_u32_le(hdr + 4);
    const std::uint64_t src_size = read_u64_le(hdr + 8);
    const std::uint64_t src_mtime = read_u64_le(hdr + 16);
    const std::uint16_t w = read_u16_le(hdr + 24);
    const std::uint16_t h = read_u16_le(hdr + 26);

    if (ver != kThumbCacheVersion || src_size != expected_size || src_mtime != expected_mtime ||
        w != expected_w || h != expected_h || w == 0 || h == 0 || w > 256 || h > 256) {
        std::fclose(fp);
        return false;
    }

    const std::size_t bytes = static_cast<std::size_t>(w) * h * 4U;
    std::vector<std::uint8_t> rgba(bytes);
    if (std::fread(rgba.data(), 1, bytes, fp) != bytes) {
        std::fclose(fp);
        return false;
    }
    std::fclose(fp);

    out.width = w;
    out.height = h;
    out.rgba = std::move(rgba);
    out.source = ThumbnailSource::Cache;
    return true;
}

bool save_cached_thumbnail(const std::string& cache_path,
                           std::uint64_t source_size,
                           std::uint64_t source_mtime,
                           const ThumbnailImage& thumb) {
    if (!thumb.valid() || thumb.width > 256 || thumb.height > 256) {
        return false;
    }
    ensure_parent_dirs(cache_path);

    std::vector<std::uint8_t> payload(kThumbCacheHeaderSize + thumb.rgba.size());
    std::memcpy(payload.data(), kThumbCacheMagic, 4);
    write_u32_le(payload.data() + 4, kThumbCacheVersion);
    write_u64_le(payload.data() + 8, source_size);
    write_u64_le(payload.data() + 16, source_mtime);
    write_u16_le(payload.data() + 24, static_cast<std::uint16_t>(thumb.width));
    write_u16_le(payload.data() + 26, static_cast<std::uint16_t>(thumb.height));
    std::memcpy(payload.data() + kThumbCacheHeaderSize, thumb.rgba.data(), thumb.rgba.size());

    return core::write_atomic_with_backups(cache_path, payload.data(), payload.size(), 0, nullptr);
}

std::vector<LauncherEntry> scan_game_library(const LibraryScanOptions& opts) {
    std::vector<LauncherEntry> entries;
    if (opts.games_dir.empty()) return entries;

    DIR* dir = ::opendir(opts.games_dir.c_str());
    if (!dir) return entries;

    struct dirent* de = nullptr;
    while ((de = ::readdir(dir)) != nullptr) {
        const std::string name = de->d_name;
        if (name.empty() || name[0] == '.') continue;

        const std::string full = opts.games_dir + "/" + name;
        struct stat st {};
        if (::stat(full.c_str(), &st) != 0) continue;

        GameFormat fmt = GameFormat::Pxp;
        if (S_ISDIR(st.st_mode)) {
            fmt = GameFormat::Directory;
        } else if (S_ISREG(st.st_mode)) {
            const std::string ext = lower_ext(name);
            if (ext == ".pxp") {
                fmt = GameFormat::Pxp;
            } else if (ext == ".rgssad" || ext == ".rgss2a" || ext == ".rgss3a") {
                fmt = GameFormat::Rgssad;
            } else {
                continue;
            }
        } else {
            continue;
        }

        LauncherEntry entry;
        entry.path = full;
        entry.filename = name;
        entry.slug = sanitize_game_slug(full);
        entry.format = fmt;
        entry.size_bytes =
            (fmt == GameFormat::Directory) ? 0ULL : static_cast<std::uint64_t>(st.st_size);
        entry.mtime_epoch = static_cast<std::uint64_t>(st.st_mtime);
        entry.display_title = clean_stem_title(name);
        if (entry.display_title.empty()) {
            entry.display_title = name;
        }

        // Open a lightweight VFS instance to extract Game.ini Title= and thumbnail if needed.
        std::unique_ptr<vfs::IVfs> vfs;
        bool vfs_ok = false;
        if (fmt == GameFormat::Pxp) {
            auto pxp = std::make_unique<vfs::PxpArchiveVfs>();
            if (pxp->open(full) == vfs::VfsError::Ok) {
                vfs = std::move(pxp);
                vfs_ok = true;
            }
        } else if (fmt == GameFormat::Rgssad) {
            auto rgssad = std::make_unique<vfs::RgssadVfs>();
            if (rgssad->open(full) == vfs::VfsError::Ok) {
                vfs = std::move(rgssad);
                vfs_ok = true;
            }
        } else {
            auto loose = std::make_unique<vfs::LooseDirVfs>();
            if (loose->mount(full) == vfs::VfsError::Ok) {
                vfs = std::move(loose);
                vfs_ok = true;
            }
        }

        if (vfs_ok && vfs) {
            std::vector<std::uint8_t> ini_bytes;
            if (vfs->read_file("Game.ini", ini_bytes) == vfs::VfsError::Ok && !ini_bytes.empty()) {
                const std::string parsed = parse_game_ini_title(std::string_view(
                    reinterpret_cast<const char*>(ini_bytes.data()), ini_bytes.size()));
                if (!parsed.empty()) {
                    entry.display_title = parsed;
                }
            }
        }

        // Count live saves and rolling backups in <saves_dir>/<slug>.
        if (!opts.saves_dir.empty()) {
            const std::string save_dir = opts.saves_dir + "/" + entry.slug;
            const auto backups = vfs::SaveBackupManager::list_backups(save_dir);
            for (const auto& b : backups) {
                if (b.is_backup) {
                    ++entry.backup_count;
                } else {
                    ++entry.save_count;
                }
            }
        }

        // Resolve thumbnail: cover override -> cache -> VFS icon/title -> procedural badge.
        if (opts.load_thumbnails) {
            bool got_thumb = try_load_cover_override(
                opts.covers_dir, entry.slug, opts.thumb_width, opts.thumb_height, entry.thumbnail);

            const std::string cache_file =
                opts.thumb_cache_dir.empty()
                    ? std::string{}
                    : (opts.thumb_cache_dir + "/" + entry.slug + ".pxpt");

            if (!got_thumb && !cache_file.empty()) {
                got_thumb = load_cached_thumbnail(cache_file,
                                                  entry.size_bytes,
                                                  entry.mtime_epoch,
                                                  opts.thumb_width,
                                                  opts.thumb_height,
                                                  entry.thumbnail);
            }

            if (!got_thumb && vfs_ok && vfs) {
                got_thumb = extract_thumbnail_from_vfs(
                    *vfs, opts.thumb_width, opts.thumb_height, entry.thumbnail);
                if (got_thumb && !cache_file.empty()) {
                    save_cached_thumbnail(
                        cache_file, entry.size_bytes, entry.mtime_epoch, entry.thumbnail);
                }
            }

            if (!got_thumb) {
                entry.thumbnail = generate_procedural_badge(
                    entry.display_title, entry.slug, opts.thumb_width, opts.thumb_height);
            }
        }

        entries.push_back(std::move(entry));
    }
    ::closedir(dir);

    std::sort(entries.begin(), entries.end(), [](const LauncherEntry& a, const LauncherEntry& b) {
        const std::string la = lower_ascii(a.display_title);
        const std::string lb = lower_ascii(b.display_title);
        if (la != lb) return la < lb;
        return a.filename < b.filename;
    });

    return entries;
}

}  // namespace pocketxp::launcher
