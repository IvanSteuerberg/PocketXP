// SPDX-License-Identifier: MIT
#include "pocketxp/rgss/bitmap.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <list>
#include <new>
#include <unordered_map>

#include "fallback_font.hpp"
#include "image_decode.hpp"
#include "pocketxp/rgss/pica_swizzle.hpp"

namespace pocketxp::rgss {
namespace {

constexpr double kPi = 3.14159265358979323846;

inline std::uint8_t to_u8(double v) noexcept {
    if (v <= 0.0) return 0;
    if (v >= 255.0) return 255;
    return static_cast<std::uint8_t>(std::lround(v));
}

inline std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

// Decodes one UTF-8 codepoint starting at `index` and advances `index`.
std::uint32_t next_utf8_codepoint(const std::string& text, std::size_t& index) noexcept {
    const unsigned char c0 = static_cast<unsigned char>(text[index++]);
    if (c0 < 0x80U) {
        return c0;
    }
    if ((c0 & 0xE0U) == 0xC0U && index < text.size()) {
        const unsigned char c1 = static_cast<unsigned char>(text[index]);
        if ((c1 & 0xC0U) == 0x80U) {
            ++index;
            return ((c0 & 0x1FU) << 6U) | (c1 & 0x3FU);
        }
    } else if ((c0 & 0xF0U) == 0xE0U && index + 1 < text.size()) {
        const unsigned char c1 = static_cast<unsigned char>(text[index]);
        const unsigned char c2 = static_cast<unsigned char>(text[index + 1]);
        if ((c1 & 0xC0U) == 0x80U && (c2 & 0xC0U) == 0x80U) {
            index += 2;
            return ((c0 & 0x0FU) << 12U) | ((c1 & 0x3FU) << 6U) | (c2 & 0x3FU);
        }
    } else if ((c0 & 0xF8U) == 0xF0U && index + 2 < text.size()) {
        const unsigned char c1 = static_cast<unsigned char>(text[index]);
        const unsigned char c2 = static_cast<unsigned char>(text[index + 1]);
        const unsigned char c3 = static_cast<unsigned char>(text[index + 2]);
        if ((c1 & 0xC0U) == 0x80U && (c2 & 0xC0U) == 0x80U && (c3 & 0xC0U) == 0x80U) {
            index += 3;
            return ((c0 & 0x07U) << 18U) | ((c1 & 0x3FU) << 12U) | ((c2 & 0x3FU) << 6U) |
                   (c3 & 0x3FU);
        }
    }
    return '?';
}

inline void alpha_over(std::uint8_t* dst,
                       std::uint8_t sr,
                       std::uint8_t sg,
                       std::uint8_t sb,
                       std::uint8_t sa) noexcept {
    if (sa == 0) {
        return;
    }
    const std::uint8_t da = dst[3];
    if (sa == 255 || da == 0) {
        dst[0] = sr;
        dst[1] = sg;
        dst[2] = sb;
        dst[3] = sa;
        return;
    }
    const float fa = static_cast<float>(sa) / 255.0f;
    const float fda = static_cast<float>(da) / 255.0f;
    const float out_a = fa + fda * (1.0f - fa);
    if (out_a <= 0.0f) {
        dst[0] = dst[1] = dst[2] = dst[3] = 0;
        return;
    }
    const float inv_out_a = 1.0f / out_a;
    dst[0] = static_cast<std::uint8_t>(std::clamp(
        std::lround((sr * fa + dst[0] * fda * (1.0f - fa)) * inv_out_a), 0L, 255L));
    dst[1] = static_cast<std::uint8_t>(std::clamp(
        std::lround((sg * fa + dst[1] * fda * (1.0f - fa)) * inv_out_a), 0L, 255L));
    dst[2] = static_cast<std::uint8_t>(std::clamp(
        std::lround((sb * fa + dst[2] * fda * (1.0f - fa)) * inv_out_a), 0L, 255L));
    dst[3] = static_cast<std::uint8_t>(std::clamp(std::lround(out_a * 255.0f), 0L, 255L));
}

inline Rect clip_rect(const Rect& r, std::int32_t max_w, std::int32_t max_h) noexcept {
    const std::int32_t x0 = std::max<std::int32_t>(0, r.x);
    const std::int32_t y0 = std::max<std::int32_t>(0, r.y);
    const std::int32_t x1 = std::min<std::int32_t>(max_w, r.x + r.width);
    const std::int32_t y1 = std::min<std::int32_t>(max_h, r.y + r.height);
    if (x1 <= x0 || y1 <= y0) {
        return Rect(0, 0, 0, 0);
    }
    return Rect(x0, y0, x1 - x0, y1 - y0);
}

// A PICA tile is independently decodable, including all four ETC sub-blocks.
// Coordinates are relative to the logical page, with padding in the row stride.
bool decode_packed_tile(const BitmapPage& page, const std::uint8_t* bytes,
                        std::uint32_t x, std::uint32_t y, std::uint8_t* rgba) {
    const std::size_t tile = (y / 8U) * (page.pot_w / 8U) + x / 8U;
    const auto size = pica::calc_texture_bytes(8, 8, page.format);
    return tile < page.payload_bytes / size &&
           pica::unswizzle_pica_to_rgba(bytes + tile * size, size, 8, 8, 8, 8, page.format, rgba);
}

void rgb_to_hsv(double r, double g, double b, double& h, double& s, double& v) noexcept {
    const double mx = std::max({r, g, b});
    const double mn = std::min({r, g, b});
    const double d = mx - mn;
    v = mx;
    s = (mx > 0.0) ? (d / mx) : 0.0;
    if (d <= 0.0) {
        h = 0.0;
        return;
    }
    if (mx == r) {
        h = std::fmod(((g - b) / d), 6.0);
    } else if (mx == g) {
        h = ((b - r) / d) + 2.0;
    } else {
        h = ((r - g) / d) + 4.0;
    }
    h *= 60.0;
    if (h < 0.0) h += 360.0;
}

void hsv_to_rgb(double h, double s, double v, double& r, double& g, double& b) noexcept {
    if (s <= 0.0) {
        r = g = b = v;
        return;
    }
    double hh = std::fmod(h, 360.0);
    if (hh < 0.0) hh += 360.0;
    hh /= 60.0;
    const int sector = static_cast<int>(hh);
    const double f = hh - sector;
    const double p = v * (1.0 - s);
    const double q = v * (1.0 - s * f);
    const double t = v * (1.0 - s * (1.0 - f));
    switch (sector % 6) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
}

struct GlyphCacheKey {
    std::string family;
    std::uint32_t codepoint = 0;
    std::int32_t size = 0;
    bool bold = false;
    bool italic = false;

    bool operator==(const GlyphCacheKey& other) const noexcept {
        return family == other.family && codepoint == other.codepoint && size == other.size &&
               bold == other.bold && italic == other.italic;
    }
};

struct GlyphCacheKeyHash {
    std::size_t operator()(const GlyphCacheKey& k) const noexcept {
        std::size_t h = std::hash<std::string>{}(k.family);
        h ^= static_cast<std::size_t>(k.codepoint) * 2654435761U + (h << 6U) + (h >> 2U);
        h ^= static_cast<std::size_t>(k.size) + (h << 6U) + (h >> 2U);
        h ^= (k.bold ? 1U : 0U) | (k.italic ? 2U : 0U);
        return h;
    }
};

struct LoadedFontFace {
    std::vector<std::uint8_t> memory_copy;  // Kept alive for FT_New_Memory_Face.
    FT_Face face = nullptr;
    std::int32_t active_size = 0;
};

struct CachedGlyphEntry {
    FontManager::GlyphBitmap glyph;
    std::int32_t ascent = 0;
    std::int32_t line_height = 0;
    std::list<GlyphCacheKey>::iterator lru_it;
};

// Rasterizes a glyph using the embedded clean-room 5x7 font scaled into an 8x16 base cell.
void render_fallback_glyph(const Font& font,
                           std::uint32_t codepoint,
                           FontManager::GlyphBitmap& out,
                           std::int32_t& out_ascent,
                           std::int32_t& out_line_height) {
    const int pixel_size = std::max<std::int32_t>(8, font.size);
    const int scale = std::max(1, static_cast<int>(std::lround(pixel_size / 16.0)));
    const auto& rows = fallback_font::glyph_for_codepoint(codepoint);
    const int extra_w = font.bold ? scale : 0;
    const int slant_max = font.italic ? (2 * scale) : 0;
    const int w = fallback_font::kGlyphWidth * scale + extra_w + slant_max;
    const int h = fallback_font::kGlyphHeight * scale;

    out.width = w;
    out.height = h;
    out.bearing_x = scale;
    out.bearing_y = (fallback_font::kGlyphHeight + 2) * scale;
    out.advance_x = (fallback_font::kCellWidth) * scale + (font.bold ? scale : 0);
    out.coverage.assign(static_cast<std::size_t>(w) * h, 0);

    for (int gy = 0; gy < fallback_font::kGlyphHeight; ++gy) {
        const std::uint8_t row_bits = rows[gy];
        const int slant = font.italic ? ((fallback_font::kGlyphHeight - 1 - gy) * slant_max) /
                                            (fallback_font::kGlyphHeight - 1)
                                      : 0;
        for (int gx = 0; gx < fallback_font::kGlyphWidth; ++gx) {
            if (((row_bits >> (4 - gx)) & 1U) == 0U) continue;
            for (int sy = 0; sy < scale; ++sy) {
                const int dy = gy * scale + sy;
                for (int sx = 0; sx < scale + extra_w; ++sx) {
                    const int dx = gx * scale + sx + slant;
                    if (dx >= 0 && dx < w && dy >= 0 && dy < h) {
                        out.coverage[static_cast<std::size_t>(dy) * w + dx] = 255;
                    }
                }
            }
        }
    }
    out_ascent = 11 * scale;
    out_line_height = fallback_font::kCellHeight * scale;
}

}  // namespace

struct FontManager::Impl {
    static constexpr std::size_t kMaxCachedGlyphs = 512;

    FT_Library ft_lib = nullptr;
    std::unordered_map<std::string, LoadedFontFace> faces;
    std::string default_family;
    std::list<GlyphCacheKey> lru;
    std::unordered_map<GlyphCacheKey, CachedGlyphEntry, GlyphCacheKeyHash> cache;

    Impl() { FT_Init_FreeType(&ft_lib); }
    ~Impl() {
        clear();
        if (ft_lib) {
            FT_Done_FreeType(ft_lib);
            ft_lib = nullptr;
        }
    }

    void clear() {
        cache.clear();
        lru.clear();
        for (auto& kv : faces) {
            if (kv.second.face) {
                FT_Done_Face(kv.second.face);
            }
        }
        faces.clear();
        default_family.clear();
    }

    LoadedFontFace* resolve_face(const Font& font, std::string& resolved_key) {
        if (faces.empty()) {
            resolved_key = "__fallback__";
            return nullptr;
        }
        for (const auto& name : font.names) {
            const std::string key = to_lower_ascii(name);
            auto it = faces.find(key);
            if (it != faces.end() && it->second.face) {
                resolved_key = key;
                return &it->second;
            }
        }
        if (!default_family.empty()) {
            auto it = faces.find(default_family);
            if (it != faces.end() && it->second.face) {
                resolved_key = default_family;
                return &it->second;
            }
        }
        resolved_key = "__fallback__";
        return nullptr;
    }

    void touch_lru(const GlyphCacheKey& key, CachedGlyphEntry& entry) {
        lru.erase(entry.lru_it);
        lru.push_front(key);
        entry.lru_it = lru.begin();
    }

    void insert_cache(const GlyphCacheKey& key,
                      const GlyphBitmap& glyph,
                      std::int32_t ascent,
                      std::int32_t line_height) {
        if (cache.size() >= kMaxCachedGlyphs && !lru.empty()) {
            const GlyphCacheKey& oldest = lru.back();
            cache.erase(oldest);
            lru.pop_back();
        }
        lru.push_front(key);
        cache[key] = CachedGlyphEntry{glyph, ascent, line_height, lru.begin()};
    }
};

FontManager::FontManager() : impl_(std::make_unique<Impl>()) {}
FontManager::~FontManager() = default;

bool FontManager::register_font_file(const std::string& family_name, const std::string& path) {
    if (!impl_->ft_lib || family_name.empty()) {
        return false;
    }
    FT_Face face = nullptr;
    if (FT_New_Face(impl_->ft_lib, path.c_str(), 0, &face) != 0) {
        return false;
    }
    const std::string key = to_lower_ascii(family_name);
    unregister_font(key);
    LoadedFontFace loaded;
    loaded.face = face;
    impl_->faces[key] = std::move(loaded);
    if (impl_->default_family.empty()) {
        impl_->default_family = key;
    }
    return true;
}

bool FontManager::register_font_memory(const std::string& family_name,
                                       const std::uint8_t* data,
                                       std::size_t size) {
    if (!impl_->ft_lib || family_name.empty() || !data || size == 0) {
        return false;
    }
    std::vector<std::uint8_t> copy(data, data + size);
    FT_Face face = nullptr;
    if (FT_New_Memory_Face(impl_->ft_lib, copy.data(), static_cast<FT_Long>(copy.size()), 0,
                           &face) != 0) {
        return false;
    }
    const std::string key = to_lower_ascii(family_name);
    unregister_font(key);
    LoadedFontFace loaded;
    loaded.memory_copy = std::move(copy);
    loaded.face = face;
    impl_->faces[key] = std::move(loaded);
    if (impl_->default_family.empty()) {
        impl_->default_family = key;
    }
    return true;
}

void FontManager::unregister_font(const std::string& family_name) {
    const std::string key = to_lower_ascii(family_name);
    auto it = impl_->faces.find(key);
    if (it != impl_->faces.end()) {
        if (it->second.face) {
            FT_Done_Face(it->second.face);
        }
        impl_->faces.erase(it);
        if (impl_->default_family == key) {
            impl_->default_family = impl_->faces.empty() ? std::string{} : impl_->faces.begin()->first;
        }
        impl_->cache.clear();
        impl_->lru.clear();
    }
}

void FontManager::clear() { impl_->clear(); }

bool FontManager::has_truetype_fonts() const noexcept { return !impl_->faces.empty(); }

std::size_t FontManager::cached_glyph_count() const noexcept { return impl_->cache.size(); }

bool FontManager::render_glyph(const Font& font,
                               std::uint32_t codepoint,
                               GlyphBitmap& out,
                               std::int32_t& out_ascent,
                               std::int32_t& out_line_height) {
    std::string family_key;
    LoadedFontFace* loaded = impl_->resolve_face(font, family_key);
    const std::int32_t px_size = std::max<std::int32_t>(6, font.size);
    const GlyphCacheKey cache_key{family_key, codepoint, px_size, font.bold, font.italic};

    auto cit = impl_->cache.find(cache_key);
    if (cit != impl_->cache.end()) {
        impl_->touch_lru(cache_key, cit->second);
        out = cit->second.glyph;
        out_ascent = cit->second.ascent;
        out_line_height = cit->second.line_height;
        return true;
    }

    if (!loaded || !loaded->face) {
        render_fallback_glyph(font, codepoint, out, out_ascent, out_line_height);
        impl_->insert_cache(cache_key, out, out_ascent, out_line_height);
        return true;
    }

    if (loaded->active_size != px_size) {
        FT_Set_Pixel_Sizes(loaded->face, 0, static_cast<FT_UInt>(px_size));
        loaded->active_size = px_size;
    }

    if (font.italic) {
        FT_Matrix shear{};
        shear.xx = 0x10000L;
        shear.xy = static_cast<FT_Fixed>(0.22 * 65536.0);
        shear.yx = 0;
        shear.yy = 0x10000L;
        FT_Set_Transform(loaded->face, &shear, nullptr);
    } else {
        FT_Set_Transform(loaded->face, nullptr, nullptr);
    }

    if (FT_Load_Char(loaded->face, codepoint, FT_LOAD_RENDER) != 0) {
        render_fallback_glyph(font, codepoint, out, out_ascent, out_line_height);
        impl_->insert_cache(cache_key, out, out_ascent, out_line_height);
        return true;
    }

    FT_GlyphSlot slot = loaded->face->glyph;
    const int src_w = static_cast<int>(slot->bitmap.width);
    const int src_h = static_cast<int>(slot->bitmap.rows);
    const int extra_w = font.bold ? 1 : 0;
    const int w = src_w + (src_w > 0 ? extra_w : 0);
    const int h = src_h;

    out.width = w;
    out.height = h;
    out.bearing_x = slot->bitmap_left;
    out.bearing_y = slot->bitmap_top;
    out.advance_x = static_cast<std::int32_t>(slot->advance.x >> 6) + extra_w;
    out.coverage.assign(static_cast<std::size_t>(std::max(0, w)) * std::max(0, h), 0);

    for (int y = 0; y < src_h; ++y) {
        const unsigned char* src_row = slot->bitmap.buffer + y * slot->bitmap.pitch;
        for (int x = 0; x < src_w; ++x) {
            const std::uint8_t val = src_row[x];
            std::uint8_t& dst = out.coverage[static_cast<std::size_t>(y) * w + x];
            dst = std::max(dst, val);
            if (font.bold) {
                std::uint8_t& dst_b = out.coverage[static_cast<std::size_t>(y) * w + x + 1];
                dst_b = std::max(dst_b, val);
            }
        }
    }

    out_ascent = static_cast<std::int32_t>(loaded->face->size->metrics.ascender >> 6);
    out_line_height = static_cast<std::int32_t>(loaded->face->size->metrics.height >> 6);
    if (out_line_height <= 0) {
        out_line_height = px_size;
    }
    impl_->insert_cache(cache_key, out, out_ascent, out_line_height);
    return true;
}

Rect FontManager::measure_text(const Font& font, const std::string& text) {
    std::int32_t width = 0;
    std::int32_t line_height = std::max<std::int32_t>(16, font.size);
    std::size_t i = 0;
    while (i < text.size()) {
        const std::uint32_t cp = next_utf8_codepoint(text, i);
        GlyphBitmap glyph;
        std::int32_t ascent = 0;
        std::int32_t lh = line_height;
        render_glyph(font, cp, glyph, ascent, lh);
        width += glyph.advance_x;
        line_height = std::max(line_height, lh);
    }
    return Rect(0, 0, width, line_height);
}

FontManager& FontManager::global() {
    static FontManager instance;
    return instance;
}

// ============================================================================
// Bitmap
// ============================================================================

Bitmap::Bitmap(std::int32_t width, std::int32_t height, pal::IGraphicsBackend* backend)
    : bound_backend_(backend) {
    if (width > 0 && height > 0) {
        init_mutable_grid(width, height);
    }
}

Bitmap::~Bitmap() { dispose(); }

Bitmap::Bitmap(Bitmap&& other) noexcept
    : width_(other.width_),
      height_(other.height_),
      page_cols_(other.page_cols_),
      page_rows_(other.page_rows_),
      page_stride_x_(other.page_stride_x_),
      page_stride_y_(other.page_stride_y_),
      static_packed_(other.static_packed_),
      disposed_(other.disposed_),
      font_(std::move(other.font_)),
      packed_page_loader_(std::move(other.packed_page_loader_)),
      packed_page_batch_visitor_(std::move(other.packed_page_batch_visitor_)),
      pixels_(std::move(other.pixels_)),
      pages_(std::move(other.pages_)),
      bound_backend_(other.bound_backend_) {
    other.width_ = 0;
    other.height_ = 0;
    other.page_cols_ = 0;
    other.page_rows_ = 0;
    other.disposed_ = true;
    other.packed_page_loader_ = nullptr;
    other.packed_page_batch_visitor_ = nullptr;
    other.bound_backend_ = nullptr;
}

Bitmap& Bitmap::operator=(Bitmap&& other) noexcept {
    if (this != &other) {
        dispose();
        width_ = other.width_;
        height_ = other.height_;
        page_cols_ = other.page_cols_;
        page_rows_ = other.page_rows_;
        page_stride_x_ = other.page_stride_x_;
        page_stride_y_ = other.page_stride_y_;
        static_packed_ = other.static_packed_;
        disposed_ = other.disposed_;
        font_ = std::move(other.font_);
        packed_page_loader_ = std::move(other.packed_page_loader_);
        packed_page_batch_visitor_ = std::move(other.packed_page_batch_visitor_);
        pixels_ = std::move(other.pixels_);
        pages_ = std::move(other.pages_);
        bound_backend_ = other.bound_backend_;
        other.width_ = 0;
        other.height_ = 0;
        other.page_cols_ = 0;
        other.page_rows_ = 0;
        other.disposed_ = true;
        other.packed_page_loader_ = nullptr;
        other.packed_page_batch_visitor_ = nullptr;
        other.bound_backend_ = nullptr;
    }
    return *this;
}

std::size_t Bitmap::resident_packed_bytes() const noexcept {
    std::size_t total = 0;
    for (const auto& page : pages_) {
        total += page.raw_bytes.size();
    }
    return total;
}

const std::uint8_t* Bitmap::packed_page_bytes(std::size_t index, PackedPageData& scratch) const {
    if (disposed_ || index >= pages_.size()) return nullptr;
    const auto& page = pages_[index];
    if (!page.raw_bytes.empty()) return page.raw_bytes.data();
    if (page.handle && bound_backend_) {
        // Borrow only for this immediate CPU read (never across create_texture
        // or other backend mutations that could LRU-evict the live texture).
        if (const auto* bytes = bound_backend_->packed_texture_data(page.handle, page.payload_bytes)) {
            return bytes;
        }
    }
    if (!packed_page_loader_) return nullptr;
    try {
        scratch = packed_page_loader_(index);
    } catch (const std::bad_alloc&) {
        // A failed reload is retryable. Keep the original backing intact.
        return nullptr;
    }
    return scratch.size == page.payload_bytes ? scratch.bytes.get() : nullptr;
}

void Bitmap::init_mutable_grid(std::int32_t width, std::int32_t height) {
    width_ = width;
    height_ = height;
    static_packed_ = false;
    disposed_ = false;

    const std::uint32_t max_dim = pal::TexPicaHeader::kMaxPageDimension;
    page_stride_x_ = static_cast<std::uint16_t>(std::min<std::uint32_t>(width, max_dim));
    page_stride_y_ = static_cast<std::uint16_t>(std::min<std::uint32_t>(height, max_dim));
    page_cols_ = static_cast<std::uint16_t>((static_cast<std::uint32_t>(width) + max_dim - 1U) / max_dim);
    page_rows_ = static_cast<std::uint16_t>((static_cast<std::uint32_t>(height) + max_dim - 1U) / max_dim);

    pixels_.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U, 0);
    pages_.clear();
    pages_.reserve(static_cast<std::size_t>(page_cols_) * page_rows_);
    for (std::uint16_t r = 0; r < page_rows_; ++r) {
        const std::uint32_t sy = static_cast<std::uint32_t>(r) * max_dim;
        const std::uint16_t lh = static_cast<std::uint16_t>(
            std::min<std::uint32_t>(max_dim, static_cast<std::uint32_t>(height) - sy));
        for (std::uint16_t c = 0; c < page_cols_; ++c) {
            const std::uint32_t sx = static_cast<std::uint32_t>(c) * max_dim;
            const std::uint16_t lw = static_cast<std::uint16_t>(
                std::min<std::uint32_t>(max_dim, static_cast<std::uint32_t>(width) - sx));
            BitmapPage page;
            page.col = c;
            page.row = r;
            page.src_x = sx;
            page.src_y = sy;
            page.logical_w = lw;
            page.logical_h = lh;
            page.pot_w = pica::next_pica_pot(lw);
            page.pot_h = pica::next_pica_pot(lh);
            page.format = pal::PixelFormat::RGBA8888;
            page.pre_swizzled = false;
            page.dirty = true;
            page.dirty_rect = Rect(0, 0, lw, lh);
            pages_.push_back(std::move(page));
        }
    }
}

std::unique_ptr<Bitmap> Bitmap::from_rgba(const std::uint8_t* rgba,
                                          std::uint32_t width,
                                          std::uint32_t height,
                                          pal::IGraphicsBackend* backend) {
    if (!rgba || width == 0 || height == 0) {
        return nullptr;
    }
    auto bmp = std::make_unique<Bitmap>(static_cast<std::int32_t>(width),
                                        static_cast<std::int32_t>(height), backend);
    std::memcpy(bmp->pixels_.data(), rgba, bmp->pixels_.size());
    return bmp;
}

std::unique_ptr<Bitmap> Bitmap::load_memory(const std::uint8_t* data,
                                            std::size_t size,
                                            pal::IGraphicsBackend* backend,
                                            std::string* error) {
    image::DecodedImage decoded;
    if (!image::decode_image_memory(data, size, decoded, error)) {
        return nullptr;
    }
    return from_rgba(decoded.rgba.data(), decoded.width, decoded.height, backend);
}

std::unique_ptr<Bitmap> Bitmap::load_file(const std::string& path,
                                          pal::IGraphicsBackend* backend,
                                          std::string* error) {
    image::DecodedImage decoded;
    if (!image::decode_image_file(path, decoded, error)) {
        return nullptr;
    }
    return from_rgba(decoded.rgba.data(), decoded.width, decoded.height, backend);
}

std::unique_ptr<Bitmap> Bitmap::from_tex_pica(
    const pal::TexPicaHeader& header,
    const std::vector<pal::TexPageDesc>& page_descs,
    std::vector<std::vector<std::uint8_t>> page_payloads,
    pal::IGraphicsBackend* backend,
    PackedPageLoader loader,
    PackedPageBatchVisitor batch_visitor) {
    const std::size_t expected =
        static_cast<std::size_t>(header.page_cols) * static_cast<std::size_t>(header.page_rows);
    if (header.orig_width == 0 || header.orig_height == 0 || header.page_cols == 0 ||
        header.page_rows == 0 || header.page_count != expected || page_descs.size() != expected ||
        (loader ? !page_payloads.empty() : page_payloads.size() != expected)) {
        return nullptr;
    }

    auto bmp = std::make_unique<Bitmap>();
    bmp->width_ = header.orig_width;
    bmp->height_ = header.orig_height;
    bmp->page_cols_ = header.page_cols;
    bmp->page_rows_ = header.page_rows;
    bmp->page_stride_x_ = header.page_stride_x ? header.page_stride_x
                                               : pal::TexPicaHeader::kMaxPageDimension;
    bmp->page_stride_y_ = header.page_stride_y ? header.page_stride_y
                                               : pal::TexPicaHeader::kMaxPageDimension;
    bmp->static_packed_ = true;
    bmp->disposed_ = false;
    bmp->bound_backend_ = backend;
    bmp->packed_page_loader_ = std::move(loader);
    bmp->packed_page_batch_visitor_ = std::move(batch_visitor);
    bmp->pages_.reserve(expected);

    for (std::uint16_t r = 0; r < header.page_rows; ++r) {
        for (std::uint16_t c = 0; c < header.page_cols; ++c) {
            const std::size_t idx = static_cast<std::size_t>(r) * header.page_cols + c;
            const auto& desc = page_descs[idx];
            if (!desc.logical_w || !desc.logical_h ||
                desc.logical_w > desc.page_w_pot || desc.logical_h > desc.page_h_pot ||
                desc.page_w_pot != pica::next_pica_pot(desc.logical_w) ||
                desc.page_h_pot != pica::next_pica_pot(desc.logical_h) ||
                desc.byte_size != pica::calc_texture_bytes(desc.page_w_pot, desc.page_h_pot,
                                                           header.pixel_format) ||
                (!bmp->packed_page_loader_ && page_payloads[idx].size() != desc.byte_size)) {
                return nullptr;
            }
            BitmapPage page;
            page.col = c;
            page.row = r;
            page.src_x = static_cast<std::uint32_t>(c) * bmp->page_stride_x_;
            page.src_y = static_cast<std::uint32_t>(r) * bmp->page_stride_y_;
            page.logical_w = desc.logical_w;
            page.logical_h = desc.logical_h;
            page.pot_w = desc.page_w_pot;
            page.pot_h = desc.page_h_pot;
            page.format = header.pixel_format;
            page.pre_swizzled = true;
            page.dirty = true;
            page.dirty_rect = Rect(0, 0, desc.logical_w, desc.logical_h);
            page.payload_bytes = desc.byte_size;
            if (!bmp->packed_page_loader_) page.raw_bytes = std::move(page_payloads[idx]);
            bmp->pages_.push_back(std::move(page));
        }
    }
    return bmp;
}

void Bitmap::attach_backend(pal::IGraphicsBackend* backend) {
    if (bound_backend_ == backend) {
        return;
    }
    release_gpu_textures();
    bound_backend_ = backend;
}

void Bitmap::detach_backend() noexcept {
    release_gpu_textures();
    bound_backend_ = nullptr;
    packed_page_loader_ = nullptr;
    packed_page_batch_visitor_ = nullptr;
}

void Bitmap::release_gpu_textures() noexcept {
    for (auto& page : pages_) {
        if (page.handle && bound_backend_) {
            bound_backend_->destroy_texture(page.handle);
        }
        page.handle = {};
        page.dirty = true;
        page.dirty_rect = Rect(0, 0, page.logical_w, page.logical_h);
    }
}

void Bitmap::dispose() noexcept {
    release_gpu_textures();
    packed_page_loader_ = {};
    packed_page_batch_visitor_ = {};
    pixels_.clear();
    pixels_.shrink_to_fit();
    pages_.clear();
    pages_.shrink_to_fit();
    width_ = 0;
    height_ = 0;
    page_cols_ = 0;
    page_rows_ = 0;
    page_stride_x_ = 0;
    page_stride_y_ = 0;
    static_packed_ = false;
    disposed_ = true;
}

const BitmapPage* Bitmap::page_at(std::uint16_t col, std::uint16_t row) const noexcept {
    if (col >= page_cols_ || row >= page_rows_) {
        return nullptr;
    }
    return &pages_[static_cast<std::size_t>(row) * page_cols_ + col];
}

std::vector<std::uint8_t> Bitmap::decode_all_to_rgba() const {
    if (disposed_ || width_ <= 0 || height_ <= 0) {
        return {};
    }
    if (!static_packed_) {
        return pixels_;
    }
    return decode_region(rect());
}

// Snapshot only the source pixels needed by a blit. A packed tileset can be
// much larger than the available heap, even when copying a single sprite.
std::vector<std::uint8_t> Bitmap::decode_region(const Rect& region) const {
    if (region.is_empty() || region.x < 0 || region.y < 0 ||
        region.width > width_ - region.x || region.height > height_ - region.y) {
        return {};
    }
    const auto stride = static_cast<std::size_t>(region.width);
    const auto rows = static_cast<std::size_t>(region.height);
    if (stride > std::numeric_limits<std::size_t>::max() / 4U / rows) return {};
    std::vector<std::uint8_t> rgba;
    if (stride * rows * 4U > rgba.max_size()) return {};
    try {
        rgba.resize(stride * rows * 4U);
    } catch (const std::bad_alloc&) {
        return {};
    }
    if (!static_packed_) {
        // Self-blits need a snapshot even when the bitmap is already mutable.
        for (std::size_t y = 0; y < rows; ++y) {
            const auto src = ((region.y + y) * width_ + region.x) * 4U;
            std::memcpy(rgba.data() + y * stride * 4U, pixels_.data() + src, stride * 4U);
        }
        return rgba;
    }

    const auto left = static_cast<std::uint32_t>(region.x);
    const auto top = static_cast<std::uint32_t>(region.y);
    const auto right = static_cast<std::uint32_t>(region.x + region.width);
    const auto bottom = static_cast<std::uint32_t>(region.y + region.height);

    auto decode_one_page = [&](std::size_t idx, const std::uint8_t* bytes) -> bool {
        const auto& page = pages_[idx];
        const auto end_x = page.src_x + page.logical_w;
        const auto end_y = page.src_y + page.logical_h;
        const auto x0 = std::max(left, page.src_x);
        const auto y0 = std::max(top, page.src_y);
        const auto x1 = std::min(right, end_x);
        const auto y1 = std::min(bottom, end_y);
        if (x0 == page.src_x && y0 == page.src_y && x1 == end_x && y1 == end_y) {
            const auto offset = ((y0 - top) * stride + (x0 - left)) * 4U;
            return pica::unswizzle_pica_to_rgba(bytes, page.payload_bytes, page.pot_w, page.pot_h,
                                                page.logical_w, page.logical_h, page.format,
                                                rgba.data() + offset, region.width);
        }

        // Decode one 8x8 tile at a time at the edges of the requested region.
        std::uint8_t tile[8 * 8 * 4];
        const auto first_x = x0 - (x0 - page.src_x) % 8U;
        const auto first_y = y0 - (y0 - page.src_y) % 8U;
        for (auto ty = first_y; ty < y1; ty += 8U) {
            for (auto tx = first_x; tx < x1; tx += 8U) {
                if (!decode_packed_tile(page, bytes, tx - page.src_x, ty - page.src_y, tile)) {
                    return false;
                }
                const auto x = std::max(x0, tx);
                const auto n = (std::min(x1, tx + 8U) - x) * 4U;
                for (auto y = std::max(y0, ty); y < std::min(y1, ty + 8U); ++y) {
                    const auto src = ((y - ty) * 8U + (x - tx)) * 4U;
                    const auto dst = ((y - top) * stride + (x - left)) * 4U;
                    std::memcpy(rgba.data() + dst, tile + src, n);
                }
            }
        }
        return true;
    };

    std::vector<std::size_t> cold_pages;
    for (std::size_t i = 0; i < pages_.size(); ++i) {
        const auto& page = pages_[i];
        const auto end_x = page.src_x + page.logical_w;
        const auto end_y = page.src_y + page.logical_h;
        if (end_x > static_cast<std::uint32_t>(width_) ||
            end_y > static_cast<std::uint32_t>(height_)) return {};
        if (end_x <= left || page.src_x >= right || end_y <= top || page.src_y >= bottom) continue;

        const std::uint8_t* resident = nullptr;
        if (!page.raw_bytes.empty()) {
            resident = page.raw_bytes.data();
        } else if (page.handle && bound_backend_) {
            resident = bound_backend_->packed_texture_data(page.handle, page.payload_bytes);
        }
        if (resident) {
            if (!decode_one_page(i, resident)) return {};
        } else if (packed_page_batch_visitor_) {
            cold_pages.push_back(i);
        } else {
            PackedPageData scratch;
            const auto* bytes = packed_page_bytes(i, scratch);
            if (!bytes || !decode_one_page(i, bytes)) return {};
        }
    }

    if (cold_pages.size() == 1) {
        PackedPageData scratch;
        const auto* bytes = packed_page_bytes(cold_pages[0], scratch);
        if (!bytes || !decode_one_page(cold_pages[0], bytes)) return {};
    } else if (cold_pages.size() > 1) {
        std::size_t visited = 0;
        const bool ok = packed_page_batch_visitor_(
            cold_pages.data(), cold_pages.size(),
            [&](std::size_t page_index, const std::uint8_t* data, std::size_t size) -> bool {
                if (!data || page_index >= pages_.size() ||
                    size != pages_[page_index].payload_bytes) {
                    return false;
                }
                ++visited;
                return decode_one_page(page_index, data);
            });
        if (!ok || visited != cold_pages.size()) return {};
    }
    return rgba;
}

bool Bitmap::ensure_mutable() {
    if (disposed_ || width_ <= 0 || height_ <= 0) {
        return false;
    }
    if (!static_packed_) {
        return true;
    }
    // Copy-on-write promotion from static packed TEX_PICA pages to mutable linear RGBA8.
    std::vector<std::uint8_t> decoded = decode_all_to_rgba();
    if (decoded.empty()) return false;
    packed_page_loader_ = {};
    packed_page_batch_visitor_ = {};
    release_gpu_textures();
    pixels_ = std::move(decoded);
    static_packed_ = false;
    for (auto& page : pages_) {
        page.raw_bytes.clear();
        page.raw_bytes.shrink_to_fit();
        page.format = pal::PixelFormat::RGBA8888;
        page.pre_swizzled = false;
        page.dirty = true;
        page.dirty_rect = Rect(0, 0, page.logical_w, page.logical_h);
    }
    return true;
}

void Bitmap::union_rect(Rect& dst, const Rect& add) noexcept {
    if (add.is_empty()) return;
    if (dst.is_empty()) {
        dst = add;
        return;
    }
    const std::int32_t x0 = std::min(dst.x, add.x);
    const std::int32_t y0 = std::min(dst.y, add.y);
    const std::int32_t x1 = std::max(dst.x + dst.width, add.x + add.width);
    const std::int32_t y1 = std::max(dst.y + dst.height, add.y + add.height);
    dst = Rect(x0, y0, x1 - x0, y1 - y0);
}

void Bitmap::mark_dirty(const Rect& region) {
    if (disposed_ || region.is_empty()) return;
    const Rect clipped = clip_rect(region, width_, height_);
    if (clipped.is_empty()) return;
    ++revision_;

    for (auto& page : pages_) {
        const std::int32_t px0 = static_cast<std::int32_t>(page.src_x);
        const std::int32_t py0 = static_cast<std::int32_t>(page.src_y);
        const std::int32_t ix0 = std::max(clipped.x, px0);
        const std::int32_t iy0 = std::max(clipped.y, py0);
        const std::int32_t ix1 = std::min(clipped.x + clipped.width, px0 + page.logical_w);
        const std::int32_t iy1 = std::min(clipped.y + clipped.height, py0 + page.logical_h);
        if (ix1 > ix0 && iy1 > iy0) {
            const Rect local(ix0 - px0, iy0 - py0, ix1 - ix0, iy1 - iy0);
            if (!page.dirty) {
                page.dirty = true;
                page.dirty_rect = local;
            } else {
                union_rect(page.dirty_rect, local);
            }
        }
    }
}

bool Bitmap::upload_page(BitmapPage& page, pal::IGraphicsBackend& backend) {
    if (bound_backend_ != &backend) {
        attach_backend(&backend);
    }

    // A backend may evict an otherwise valid handle between frames.
    if (page.handle && !backend.texture_alive(page.handle)) page.handle = {};
    if (static_packed_) {
        if (!page.handle) {
            const std::size_t page_index =
                static_cast<std::size_t>(page.row) * page_cols_ + page.col;
            PackedPageData scratch;
            const auto* bytes = packed_page_bytes(page_index, scratch);
            if (!bytes) return false;
            pal::BitmapDesc desc;
            desc.width = page.logical_w;
            desc.height = page.logical_h;
            desc.format = page.format;
            desc.pre_swizzled = true;
            desc.mutable_cpu = false;
            page.handle = backend.create_texture(desc, bytes, page.payload_bytes);
        }
        page.dirty = false;
        page.dirty_rect.empty();
        return page.handle.valid();
    }

    const std::uint32_t full_stride = static_cast<std::uint32_t>(width_) * 4U;
    if (!page.handle) {
        pal::BitmapDesc desc;
        desc.width = page.logical_w;
        desc.height = page.logical_h;
        desc.format = pal::PixelFormat::RGBA8888;
        desc.pre_swizzled = false;
        desc.mutable_cpu = true;
        // A full-width page already has the stride required by create_texture.
        // In particular, avoid duplicating a screen-sized RGBA buffer.
        const std::size_t stride = static_cast<std::size_t>(page.logical_w) * 4U;
        const std::size_t bytes = stride * page.logical_h;
        const auto* start = pixels_.data() +
            (static_cast<std::size_t>(page.src_y) * width_ + page.src_x) * 4U;
        if (stride == full_stride) {
            page.handle = backend.create_texture(desc, start, bytes);
        } else {
            std::vector<std::uint8_t> tight(bytes);
            for (std::size_t y = 0; y < page.logical_h; ++y) {
                std::memcpy(tight.data() + y * stride, start + y * full_stride, stride);
            }
            page.handle = backend.create_texture(desc, tight.data(), tight.size());
        }
        page.dirty = false;
        page.dirty_rect.empty();
        return page.handle.valid();
    }

    if (page.dirty && !page.dirty_rect.is_empty()) {
        const Rect dr = clip_rect(page.dirty_rect, page.logical_w, page.logical_h);
        if (!dr.is_empty()) {
            const pal::ViewportRect vr{dr.x, dr.y, dr.width, dr.height};
            const std::uint8_t* src =
                pixels_.data() +
                (static_cast<std::size_t>(page.src_y + dr.y) * width_ + page.src_x + dr.x) * 4U;
            const std::size_t data_size =
                static_cast<std::size_t>(dr.height - 1) * full_stride +
                static_cast<std::size_t>(dr.width) * 4U;
            if (!backend.update_texture_region(page.handle, vr, src, data_size, full_stride)) {
                backend.destroy_texture(page.handle);
                page.handle = {};
                return upload_page(page, backend);
            }
        }
        page.dirty = false;
        page.dirty_rect.empty();
    }
    return page.handle.valid();
}

void Bitmap::sync_to_backend(pal::IGraphicsBackend& backend, const Rect* region) {
    if (disposed_) return;
    if (bound_backend_ != &backend) {
        attach_backend(&backend);
    }

    if (static_packed_ && packed_page_batch_visitor_) {
        std::vector<std::size_t> missing_pages;
        for (std::size_t i = 0; i < pages_.size(); ++i) {
            auto& page = pages_[i];
            if (region) {
                const std::int32_t px0 = static_cast<std::int32_t>(page.src_x);
                const std::int32_t py0 = static_cast<std::int32_t>(page.src_y);
                const bool overlaps =
                    region->x < px0 + page.logical_w && region->x + region->width > px0 &&
                    region->y < py0 + page.logical_h && region->y + region->height > py0;
                if (!overlaps) continue;
            }
            if (page.handle && !backend.texture_alive(page.handle)) {
                page.handle = {};
            }
            if (!page.handle && page.raw_bytes.empty()) {
                missing_pages.push_back(i);
            } else {
                upload_page(page, backend);
            }
        }
        if (missing_pages.size() == 1) {
            upload_page(pages_[missing_pages[0]], backend);
        } else if (missing_pages.size() > 1) {
            packed_page_batch_visitor_(
                missing_pages.data(), missing_pages.size(),
                [&](std::size_t page_index, const std::uint8_t* data, std::size_t size) -> bool {
                    if (!data || page_index >= pages_.size()) return false;
                    auto& page = pages_[page_index];
                    if (size != page.payload_bytes) return false;
                    pal::BitmapDesc desc;
                    desc.width = page.logical_w;
                    desc.height = page.logical_h;
                    desc.format = page.format;
                    desc.pre_swizzled = true;
                    desc.mutable_cpu = false;
                    page.handle = backend.create_texture(desc, data, page.payload_bytes);
                    page.dirty = false;
                    page.dirty_rect.empty();
                    return page.handle.valid();
                });
        }
        return;
    }

    for (auto& page : pages_) {
        if (region) {
            const std::int32_t px0 = static_cast<std::int32_t>(page.src_x);
            const std::int32_t py0 = static_cast<std::int32_t>(page.src_y);
            const bool overlaps =
                region->x < px0 + page.logical_w && region->x + region->width > px0 &&
                region->y < py0 + page.logical_h && region->y + region->height > py0;
            if (!overlaps) continue;
        }
        upload_page(page, backend);
    }
}

void Bitmap::emit_paged_quads(const Rect& src_rect,
                              float dst_x,
                              float dst_y,
                              float ox,
                              float oy,
                              float zoom_x,
                              float zoom_y,
                              float angle_deg,
                              bool mirror,
                              std::uint8_t opacity,
                              pal::BlendType blend_type,
                              const std::array<float, 4>& color,
                              const std::array<float, 4>& tone,
                              std::int32_t z,
                              pal::IGraphicsBackend& backend,
                              std::vector<pal::SpriteDrawCmd>& out_cmds) {
    if (disposed_ || opacity == 0 || src_rect.is_empty()) return;
    const Rect clipped = clip_rect(src_rect, width_, height_);
    if (clipped.is_empty()) return;

    const std::int32_t src_right = clipped.x + clipped.width;
    const std::int32_t src_bottom = clipped.y + clipped.height;
    const float clipped_shift_x = static_cast<float>(clipped.x - src_rect.x);
    const float clipped_shift_y = static_cast<float>(clipped.y - src_rect.y);

    for (auto& page : pages_) {
        const std::int32_t px0 = static_cast<std::int32_t>(page.src_x);
        const std::int32_t py0 = static_cast<std::int32_t>(page.src_y);
        const std::int32_t ix0 = std::max(clipped.x, px0);
        const std::int32_t iy0 = std::max(clipped.y, py0);
        const std::int32_t ix1 = std::min(src_right, px0 + page.logical_w);
        const std::int32_t iy1 = std::min(src_bottom, py0 + page.logical_h);
        if (ix1 <= ix0 || iy1 <= iy0) continue;

        if (!upload_page(page, backend)) continue;

        const float sub_x = static_cast<float>(ix0 - src_rect.x);
        const float sub_y = static_cast<float>(iy0 - src_rect.y);
        const float sub_w = static_cast<float>(ix1 - ix0);
        const float sub_h = static_cast<float>(iy1 - iy0);
        (void)clipped_shift_x;
        (void)clipped_shift_y;

        pal::SpriteDrawCmd cmd;
        cmd.texture = page.handle;
        cmd.src_x = static_cast<float>(ix0 - px0);
        cmd.src_y = static_cast<float>(iy0 - py0);
        cmd.src_w = sub_w;
        cmd.src_h = sub_h;
        cmd.dst_x = dst_x;
        cmd.dst_y = dst_y;
        cmd.ox = mirror ? (ox - (static_cast<float>(src_rect.width) - sub_x - sub_w)) : (ox - sub_x);
        cmd.oy = oy - sub_y;
        cmd.zoom_x = zoom_x;
        cmd.zoom_y = zoom_y;
        cmd.angle_deg = angle_deg;
        cmd.mirror = mirror;
        cmd.opacity = opacity;
        cmd.blend_type = blend_type;
        cmd.color = color;
        cmd.tone = tone;
        cmd.z = z;
        out_cmds.push_back(cmd);
    }
}

bool Bitmap::blt(std::int32_t x,
                 std::int32_t y,
                 const Bitmap& src,
                 const Rect& src_rect,
                 std::int32_t opacity) {
    if (disposed_ || src.disposed_ || opacity <= 0 || src_rect.is_empty()) {
        return false;
    }
    const Rect sc = clip_rect(src_rect, src.width_, src.height_);
    if (sc.is_empty()) return false;

    const std::int32_t adj_dx = x + (sc.x - src_rect.x);
    const std::int32_t adj_dy = y + (sc.y - src_rect.y);
    const Rect dc = clip_rect(Rect(adj_dx, adj_dy, sc.width, sc.height), width_, height_);
    if (dc.is_empty()) return false;

    if (!ensure_mutable()) return false;

    std::int32_t copy_sx = sc.x + (dc.x - adj_dx);
    std::int32_t copy_sy = sc.y + (dc.y - adj_dy);
    std::int32_t pitch = src.width_;
    std::vector<std::uint8_t> src_temp;
    const std::uint8_t* src_buf = src.pixels_.data();
    if (src.static_packed_ || this == &src) {
        src_temp = src.decode_region(Rect(copy_sx, copy_sy, dc.width, dc.height));
        if (src_temp.empty()) return false;
        src_buf = src_temp.data();
        pitch = dc.width;
        copy_sx = copy_sy = 0;
    }

    const std::uint8_t op = static_cast<std::uint8_t>(std::clamp<std::int32_t>(opacity, 0, 255));
    for (std::int32_t row = 0; row < dc.height; ++row) {
        const std::uint8_t* srow =
            src_buf + (static_cast<std::size_t>(copy_sy + row) * pitch + copy_sx) * 4U;
        std::uint8_t* drow =
            pixels_.data() + (static_cast<std::size_t>(dc.y + row) * width_ + dc.x) * 4U;
        for (std::int32_t col = 0; col < dc.width; ++col) {
            const std::size_t off = static_cast<std::size_t>(col) * 4U;
            const std::uint8_t sa = static_cast<std::uint8_t>((srow[off + 3] * op + 127) / 255);
            alpha_over(drow + off, srow[off], srow[off + 1], srow[off + 2], sa);
        }
    }
    mark_dirty(dc);
    return true;
}

bool Bitmap::stretch_blt(const Rect& dest_rect,
                         const Bitmap& src,
                         const Rect& src_rect,
                         std::int32_t opacity) {
    if (disposed_ || src.disposed_ || opacity <= 0 || dest_rect.is_empty() || src_rect.is_empty()) {
        return false;
    }
    const Rect sc = clip_rect(src_rect, src.width_, src.height_);
    if (sc.is_empty()) return false;
    const Rect dc = clip_rect(dest_rect, width_, height_);
    if (dc.is_empty()) return false;

    if (!ensure_mutable()) return false;

    const double scale_x = static_cast<double>(src_rect.width) / dest_rect.width;
    const double scale_y = static_cast<double>(src_rect.height) / dest_rect.height;
    const auto sample_x = [&](std::int32_t dx) {
        return std::clamp(
            static_cast<std::int32_t>(std::floor(src_rect.x + (dx - dest_rect.x + 0.5) * scale_x)),
            sc.x, sc.x + sc.width - 1);
    };
    const auto sample_y = [&](std::int32_t dy) {
        return std::clamp(
            static_cast<std::int32_t>(std::floor(src_rect.y + (dy - dest_rect.y + 0.5) * scale_y)),
            sc.y, sc.y + sc.height - 1);
    };
    Rect window = src.rect();
    std::vector<std::uint8_t> src_temp;
    const std::uint8_t* src_buf = src.pixels_.data();
    if (src.static_packed_ || this == &src) {
        // Nearest-neighbor sampling is monotone. Compute the bounds after
        // clipping without changing the original transform or rounding.
        const auto x0 = sample_x(dc.x);
        const auto y0 = sample_y(dc.y);
        window = Rect(x0, y0, sample_x(dc.x + dc.width - 1) - x0 + 1,
                      sample_y(dc.y + dc.height - 1) - y0 + 1);
        src_temp = src.decode_region(window);
        if (src_temp.empty()) return false;
        src_buf = src_temp.data();
    }

    const std::uint8_t op = static_cast<std::uint8_t>(std::clamp<std::int32_t>(opacity, 0, 255));
    for (std::int32_t dy = dc.y; dy < dc.y + dc.height; ++dy) {
        const auto sy = static_cast<std::size_t>(sample_y(dy) - window.y);
        std::uint8_t* drow = pixels_.data() + static_cast<std::size_t>(dy) * width_ * 4U;
        const std::uint8_t* srow = src_buf + sy * window.width * 4U;
        for (std::int32_t dx = dc.x; dx < dc.x + dc.width; ++dx) {
            const std::size_t soff = static_cast<std::size_t>(sample_x(dx) - window.x) * 4U;
            const std::size_t doff = static_cast<std::size_t>(dx) * 4U;
            const std::uint8_t sa = static_cast<std::uint8_t>((srow[soff + 3] * op + 127) / 255);
            alpha_over(drow + doff, srow[soff], srow[soff + 1], srow[soff + 2], sa);
        }
    }
    mark_dirty(dc);
    return true;
}

void Bitmap::fill_rect(std::int32_t x,
                       std::int32_t y,
                       std::int32_t w,
                       std::int32_t h,
                       const Color& color) {
    if (disposed_ || w <= 0 || h <= 0) return;
    const Rect dc = clip_rect(Rect(x, y, w, h), width_, height_);
    if (dc.is_empty() || !ensure_mutable()) return;

    const std::uint8_t r = to_u8(color.red());
    const std::uint8_t g = to_u8(color.green());
    const std::uint8_t b = to_u8(color.blue());
    const std::uint8_t a = to_u8(color.alpha());
    for (std::int32_t row = dc.y; row < dc.y + dc.height; ++row) {
        std::uint8_t* dst =
            pixels_.data() + (static_cast<std::size_t>(row) * width_ + dc.x) * 4U;
        for (std::int32_t col = 0; col < dc.width; ++col) {
            const std::size_t off = static_cast<std::size_t>(col) * 4U;
            dst[off] = r;
            dst[off + 1] = g;
            dst[off + 2] = b;
            dst[off + 3] = a;
        }
    }
    mark_dirty(dc);
}

void Bitmap::gradient_fill_rect(std::int32_t x,
                                std::int32_t y,
                                std::int32_t w,
                                std::int32_t h,
                                const Color& color1,
                                const Color& color2,
                                bool vertical) {
    if (disposed_ || w <= 0 || h <= 0) return;
    const Rect dc = clip_rect(Rect(x, y, w, h), width_, height_);
    if (dc.is_empty() || !ensure_mutable()) return;

    for (std::int32_t row = dc.y; row < dc.y + dc.height; ++row) {
        std::uint8_t* dst = pixels_.data() + static_cast<std::size_t>(row) * width_ * 4U;
        for (std::int32_t col = dc.x; col < dc.x + dc.width; ++col) {
            double t = 0.0;
            if (vertical) {
                t = (h > 1) ? static_cast<double>(row - y) / (h - 1) : 0.0;
            } else {
                t = (w > 1) ? static_cast<double>(col - x) / (w - 1) : 0.0;
            }
            t = std::clamp(t, 0.0, 1.0);
            const std::size_t off = static_cast<std::size_t>(col) * 4U;
            dst[off] = to_u8(color1.red() + (color2.red() - color1.red()) * t);
            dst[off + 1] = to_u8(color1.green() + (color2.green() - color1.green()) * t);
            dst[off + 2] = to_u8(color1.blue() + (color2.blue() - color1.blue()) * t);
            dst[off + 3] = to_u8(color1.alpha() + (color2.alpha() - color1.alpha()) * t);
        }
    }
    mark_dirty(dc);
}

void Bitmap::clear() {
    if (disposed_ || !ensure_mutable()) return;
    std::memset(pixels_.data(), 0, pixels_.size());
    mark_dirty(rect());
}

void Bitmap::clear_rect(std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h) {
    fill_rect(x, y, w, h, Color(0, 0, 0, 0));
}

Color Bitmap::get_pixel(std::int32_t x, std::int32_t y) const {
    if (disposed_ || x < 0 || y < 0 || x >= width_ || y >= height_) {
        return Color(0, 0, 0, 0);
    }
    if (static_packed_) {
        for (std::size_t i = 0; i < pages_.size(); ++i) {
            const BitmapPage& page = pages_[i];
            if (x >= static_cast<std::int32_t>(page.src_x) &&
                x < static_cast<std::int32_t>(page.src_x + page.logical_w) &&
                y >= static_cast<std::int32_t>(page.src_y) &&
                y < static_cast<std::int32_t>(page.src_y + page.logical_h)) {
                PackedPageData scratch;
                const auto* bytes = packed_page_bytes(i, scratch);
                if (!bytes) return Color(0, 0, 0, 0);
                // All PICA formats consist of independently decodable 8x8 tiles.
                const std::uint32_t px = static_cast<std::uint32_t>(x) - page.src_x;
                const std::uint32_t py = static_cast<std::uint32_t>(y) - page.src_y;
                std::uint8_t rgba[8 * 8 * 4];
                if (!decode_packed_tile(page, bytes, px, py, rgba)) {
                    return Color(0, 0, 0, 0);
                }
                const auto off = ((py % 8U) * 8U + px % 8U) * 4U;
                return Color(rgba[off], rgba[off + 1], rgba[off + 2], rgba[off + 3]);
            }
        }
        return Color(0, 0, 0, 0);
    }
    const std::size_t off = (static_cast<std::size_t>(y) * width_ + x) * 4U;
    return Color(pixels_[off], pixels_[off + 1], pixels_[off + 2], pixels_[off + 3]);
}

void Bitmap::set_pixel(std::int32_t x, std::int32_t y, const Color& color) {
    if (disposed_ || x < 0 || y < 0 || x >= width_ || y >= height_) return;
    if (!ensure_mutable()) return;
    const std::size_t off = (static_cast<std::size_t>(y) * width_ + x) * 4U;
    pixels_[off] = to_u8(color.red());
    pixels_[off + 1] = to_u8(color.green());
    pixels_[off + 2] = to_u8(color.blue());
    pixels_[off + 3] = to_u8(color.alpha());
    mark_dirty(Rect(x, y, 1, 1));
}

void Bitmap::hue_change(double degrees) {
    if (disposed_ || !std::isfinite(degrees) || std::fmod(std::fabs(degrees), 360.0) == 0.0) return;
    if (!ensure_mutable()) return;
    const std::size_t count = static_cast<std::size_t>(width_) * height_;
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t off = i * 4U;
        if (pixels_[off + 3] == 0) continue;
        double h = 0.0;
        double s = 0.0;
        double v = 0.0;
        rgb_to_hsv(pixels_[off] / 255.0, pixels_[off + 1] / 255.0, pixels_[off + 2] / 255.0, h, s,
                   v);
        if (s > 0.0) {
            double nr = 0.0;
            double ng = 0.0;
            double nb = 0.0;
            hsv_to_rgb(h + degrees, s, v, nr, ng, nb);
            pixels_[off] = to_u8(nr * 255.0);
            pixels_[off + 1] = to_u8(ng * 255.0);
            pixels_[off + 2] = to_u8(nb * 255.0);
        }
    }
    mark_dirty(rect());
}

void Bitmap::blur() {
    if (disposed_ || width_ <= 0 || height_ <= 0 || !ensure_mutable()) return;
    const std::vector<std::uint8_t> src = pixels_;
    for (std::int32_t y = 0; y < height_; ++y) {
        const std::int32_t y0 = std::max<std::int32_t>(0, y - 1);
        const std::int32_t y2 = std::min<std::int32_t>(height_ - 1, y + 1);
        const std::uint8_t* row0 = src.data() + static_cast<std::size_t>(y0) * width_ * 4U;
        const std::uint8_t* row1 = src.data() + static_cast<std::size_t>(y) * width_ * 4U;
        const std::uint8_t* row2 = src.data() + static_cast<std::size_t>(y2) * width_ * 4U;
        std::uint8_t* dst_row = pixels_.data() + static_cast<std::size_t>(y) * width_ * 4U;

        for (std::int32_t x = 0; x < width_; ++x) {
            const std::size_t x0 = static_cast<std::size_t>(std::max<std::int32_t>(0, x - 1)) * 4U;
            const std::size_t x1 = static_cast<std::size_t>(x) * 4U;
            const std::size_t x2 = static_cast<std::size_t>(std::min<std::int32_t>(width_ - 1, x + 1)) * 4U;

            std::uint32_t acc_r = 0;
            std::uint32_t acc_g = 0;
            std::uint32_t acc_b = 0;
            std::uint32_t acc_a = 0;
            const std::uint8_t* rows[3] = {row0, row1, row2};
            const std::size_t cols[3] = {x0, x1, x2};
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    const std::uint8_t* p = rows[r] + cols[c];
                    const std::uint32_t a = p[3];
                    acc_r += static_cast<std::uint32_t>(p[0]) * a;
                    acc_g += static_cast<std::uint32_t>(p[1]) * a;
                    acc_b += static_cast<std::uint32_t>(p[2]) * a;
                    acc_a += a;
                }
            }
            std::uint8_t* out = dst_row + x1;
            if (acc_a > 0U) {
                const std::uint32_t half_a = acc_a / 2U;
                out[0] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (acc_r + half_a) / acc_a));
                out[1] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (acc_g + half_a) / acc_a));
                out[2] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (acc_b + half_a) / acc_a));
                out[3] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (acc_a + 4U) / 9U));
            } else {
                out[0] = out[1] = out[2] = out[3] = 0;
            }
        }
    }
    mark_dirty(rect());
}

void Bitmap::radial_blur(double angle_deg, std::int32_t division) {
    if (disposed_ || width_ <= 0 || height_ <= 0 || !std::isfinite(angle_deg) || division < 2 ||
        !ensure_mutable()) {
        return;
    }
    if (std::fabs(angle_deg) < 1e-6) {
        return;
    }
    const std::int32_t clamped_div = std::clamp<std::int32_t>(division, 2, 360);
    const std::vector<std::uint8_t> src = pixels_;
    const double cx = (width_ - 1) * 0.5;
    const double cy = (height_ - 1) * 0.5;
    const double total_rad = angle_deg * (kPi / 180.0);

    std::vector<double> cos_t(static_cast<std::size_t>(clamped_div));
    std::vector<double> sin_t(static_cast<std::size_t>(clamped_div));
    for (std::int32_t i = 0; i < clamped_div; ++i) {
        const double theta =
            -0.5 * total_rad + total_rad * (static_cast<double>(i) / (clamped_div - 1));
        cos_t[static_cast<std::size_t>(i)] = std::cos(theta);
        sin_t[static_cast<std::size_t>(i)] = std::sin(theta);
    }

    const std::uint32_t div_u = static_cast<std::uint32_t>(clamped_div);
    for (std::int32_t y = 0; y < height_; ++y) {
        const double ry = y - cy;
        for (std::int32_t x = 0; x < width_; ++x) {
            const double rx = x - cx;
            std::uint32_t acc_r = 0;
            std::uint32_t acc_g = 0;
            std::uint32_t acc_b = 0;
            std::uint32_t acc_a = 0;
            for (std::int32_t i = 0; i < clamped_div; ++i) {
                const std::size_t ti = static_cast<std::size_t>(i);
                const std::int32_t sx =
                    static_cast<std::int32_t>(std::lround(cx + rx * cos_t[ti] - ry * sin_t[ti]));
                const std::int32_t sy =
                    static_cast<std::int32_t>(std::lround(cy + rx * sin_t[ti] + ry * cos_t[ti]));
                if (sx < 0 || sy < 0 || sx >= width_ || sy >= height_) continue;
                const std::size_t soff = (static_cast<std::size_t>(sy) * width_ + sx) * 4U;
                const std::uint32_t a = src[soff + 3];
                acc_r += static_cast<std::uint32_t>(src[soff]) * a;
                acc_g += static_cast<std::uint32_t>(src[soff + 1]) * a;
                acc_b += static_cast<std::uint32_t>(src[soff + 2]) * a;
                acc_a += a;
            }
            const std::size_t doff = (static_cast<std::size_t>(y) * width_ + x) * 4U;
            if (acc_a > 0U) {
                const std::uint32_t half_a = acc_a / 2U;
                pixels_[doff] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (acc_r + half_a) / acc_a));
                pixels_[doff + 1] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (acc_g + half_a) / acc_a));
                pixels_[doff + 2] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (acc_b + half_a) / acc_a));
                pixels_[doff + 3] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (acc_a + div_u / 2U) / div_u));
            } else {
                pixels_[doff] = pixels_[doff + 1] = pixels_[doff + 2] = pixels_[doff + 3] = 0;
            }
        }
    }
    mark_dirty(rect());
}

std::vector<std::uint8_t> Bitmap::raw_data() const { return decode_all_to_rgba(); }

bool Bitmap::set_raw_data(const std::uint8_t* data, std::size_t size) {
    if (disposed_ || !data || !ensure_mutable() || size != pixels_.size()) {
        return false;
    }
    std::memcpy(pixels_.data(), data, size);
    mark_dirty(rect());
    return true;
}

Rect Bitmap::text_size(const std::string& text, FontManager* font_manager) const {
    if (disposed_ || text.empty()) {
        return Rect(0, 0, 0, std::max<std::int32_t>(0, font_.size));
    }
    FontManager& fm = font_manager ? *font_manager : FontManager::global();
    return fm.measure_text(font_, text);
}

void Bitmap::draw_text(std::int32_t x,
                       std::int32_t y,
                       std::int32_t w,
                       std::int32_t h,
                       const std::string& text,
                       std::int32_t align,
                       FontManager* font_manager) {
    if (disposed_ || w <= 0 || h <= 0 || text.empty() || !ensure_mutable()) {
        return;
    }
    FontManager& fm = font_manager ? *font_manager : FontManager::global();
    const Rect measured = fm.measure_text(font_, text);
    // Clip horizontally to the requested draw rect while allowing vertical glyph
    // extents (descenders, outline, shadow, and tall font metrics) to render
    // within the bitmap bounds, matching SDL_ttf/RGSS1 extended runtime behavior.
    const Rect clip = clip_rect(Rect(x, 0, w, height_), width_, height_);
    if (clip.is_empty()) return;

    std::int32_t pen_x = x;
    if (align == 1) {
        pen_x = x + (w - measured.width) / 2;
    } else if (align == 2) {
        pen_x = x + (w - measured.width);
    }

    const std::uint8_t fg_r = to_u8(font_.color.red());
    const std::uint8_t fg_g = to_u8(font_.color.green());
    const std::uint8_t fg_b = to_u8(font_.color.blue());
    const std::uint8_t fg_a = to_u8(font_.color.alpha());

    const std::uint8_t out_r = to_u8(font_.out_color.red());
    const std::uint8_t out_g = to_u8(font_.out_color.green());
    const std::uint8_t out_b = to_u8(font_.out_color.blue());
    const std::uint8_t out_a = to_u8(font_.out_color.alpha());

    struct PositionedGlyph {
        FontManager::GlyphBitmap bmp;
        std::int32_t x = 0;
        std::int32_t y = 0;
    };
    std::vector<PositionedGlyph> glyphs;
    std::int32_t ascent = std::max<std::int32_t>(1, font_.size * 3 / 4);
    std::int32_t line_h = std::max<std::int32_t>(1, measured.height);

    std::size_t idx = 0;
    while (idx < text.size()) {
        const std::uint32_t cp = next_utf8_codepoint(text, idx);
        FontManager::GlyphBitmap bmp;
        std::int32_t g_asc = ascent;
        std::int32_t g_lh = line_h;
        fm.render_glyph(font_, cp, bmp, g_asc, g_lh);
        ascent = std::max(ascent, g_asc);
        line_h = std::max(line_h, g_lh);
        glyphs.push_back(PositionedGlyph{std::move(bmp), pen_x, 0});
        pen_x += glyphs.back().bmp.advance_x;
    }

    const std::int32_t baseline = y + (h - line_h) / 2 + ascent;
    for (auto& g : glyphs) {
        g.x += g.bmp.bearing_x;
        g.y = baseline - g.bmp.bearing_y;
    }

    // Compute a tight clipped bounding box for the line (including outline/shadow margins)
    // so outline and shadow composite ONCE per pixel via max-coverage instead of
    // double-blending overlapping 8-neighbor passes (critical for semi-transparent out_color).
    std::int32_t min_x = clip.x + clip.width;
    std::int32_t min_y = clip.y + clip.height;
    std::int32_t max_x = clip.x;
    std::int32_t max_y = clip.y;
    const std::int32_t pad = (font_.outline && font_.shadow) ? 2 : ((font_.outline || font_.shadow) ? 1 : 0);
    for (const auto& g : glyphs) {
        if (g.bmp.width <= 0 || g.bmp.height <= 0) continue;
        min_x = std::min(min_x, g.x - pad);
        min_y = std::min(min_y, g.y - pad);
        max_x = std::max(max_x, g.x + g.bmp.width + pad);
        max_y = std::max(max_y, g.y + g.bmp.height + pad);
    }
    const std::int32_t bx0 = std::max(clip.x, min_x);
    const std::int32_t by0 = std::max(clip.y, min_y);
    const std::int32_t bx1 = std::min(clip.x + clip.width, max_x);
    const std::int32_t by1 = std::min(clip.y + clip.height, max_y);
    if (bx0 >= bx1 || by0 >= by1) {
        return;
    }

    const std::int32_t bw = bx1 - bx0;
    const std::int32_t bh = by1 - by0;
    const std::size_t mask_len = static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh);
    std::vector<std::uint8_t> fg_cov(mask_len, 0);
    for (const auto& g : glyphs) {
        if (g.bmp.width <= 0 || g.bmp.height <= 0) continue;
        for (std::int32_t row = 0; row < g.bmp.height; ++row) {
            const std::int32_t dy = g.y + row;
            if (dy < by0 || dy >= by1) continue;
            const std::size_t dst_row = static_cast<std::size_t>(dy - by0) * static_cast<std::size_t>(bw);
            const std::size_t src_row = static_cast<std::size_t>(row) * static_cast<std::size_t>(g.bmp.width);
            for (std::int32_t col = 0; col < g.bmp.width; ++col) {
                const std::int32_t dx = g.x + col;
                if (dx < bx0 || dx >= bx1) continue;
                const std::uint8_t c = g.bmp.coverage[src_row + static_cast<std::size_t>(col)];
                std::uint8_t& slot = fg_cov[dst_row + static_cast<std::size_t>(dx - bx0)];
                if (c > slot) slot = c;
            }
        }
    }

    Rect dirty{};
    auto composite_mask = [&](const std::vector<std::uint8_t>& mask,
                              std::uint8_t r, std::uint8_t gr, std::uint8_t b, std::uint8_t a) {
        if (a == 0) return;
        for (std::int32_t row = 0; row < bh; ++row) {
            const std::int32_t dy = by0 + row;
            const std::size_t mrow = static_cast<std::size_t>(row) * static_cast<std::size_t>(bw);
            for (std::int32_t col = 0; col < bw; ++col) {
                const std::uint8_t cov = mask[mrow + static_cast<std::size_t>(col)];
                if (cov == 0) continue;
                const std::int32_t dx = bx0 + col;
                const std::uint8_t eff_a = static_cast<std::uint8_t>((cov * a + 127) / 255);
                alpha_over(pixels_.data() + (static_cast<std::size_t>(dy) * width_ + dx) * 4U,
                           r, gr, b, eff_a);
                union_rect(dirty, Rect(dx, dy, 1, 1));
            }
        }
    };

    if (font_.shadow && fg_a > 0) {
        const std::uint8_t sa = static_cast<std::uint8_t>(fg_a * 0.65);
        // Offset shadow by (+2,+2) when outline is active so it peeks cleanly beneath the 1px border.
        const std::int32_t s_off = (font_.outline && out_a > 0) ? 2 : 1;
        std::vector<std::uint8_t> shadow_cov(mask_len, 0);
        for (const auto& g : glyphs) {
            if (g.bmp.width <= 0 || g.bmp.height <= 0) continue;
            for (std::int32_t row = 0; row < g.bmp.height; ++row) {
                const std::int32_t dy = g.y + row + s_off;
                if (dy < by0 || dy >= by1) continue;
                const std::size_t dst_row = static_cast<std::size_t>(dy - by0) * static_cast<std::size_t>(bw);
                const std::size_t src_row = static_cast<std::size_t>(row) * static_cast<std::size_t>(g.bmp.width);
                for (std::int32_t col = 0; col < g.bmp.width; ++col) {
                    const std::int32_t dx = g.x + col + s_off;
                    if (dx < bx0 || dx >= bx1) continue;
                    const std::uint8_t c = g.bmp.coverage[src_row + static_cast<std::size_t>(col)];
                    std::uint8_t& slot = shadow_cov[dst_row + static_cast<std::size_t>(dx - bx0)];
                    if (c > slot) slot = c;
                }
            }
        }
        composite_mask(shadow_cov, 0, 0, 0, sa);
    }

    if (font_.outline && out_a > 0) {
        static constexpr int kOffsets[8][2] = {
            {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1},
        };
        std::vector<std::uint8_t> out_cov(mask_len, 0);
        for (const auto& g : glyphs) {
            if (g.bmp.width <= 0 || g.bmp.height <= 0) continue;
            for (std::int32_t row = 0; row < g.bmp.height; ++row) {
                const std::size_t src_row = static_cast<std::size_t>(row) * static_cast<std::size_t>(g.bmp.width);
                for (std::int32_t col = 0; col < g.bmp.width; ++col) {
                    const std::uint8_t c = g.bmp.coverage[src_row + static_cast<std::size_t>(col)];
                    if (c == 0) continue;
                    for (const auto& off : kOffsets) {
                        const std::int32_t dx = g.x + col + off[0];
                        const std::int32_t dy = g.y + row + off[1];
                        if (dx < bx0 || dx >= bx1 || dy < by0 || dy >= by1) continue;
                        std::uint8_t& slot = out_cov[static_cast<std::size_t>(dy - by0) *
                                                         static_cast<std::size_t>(bw) +
                                                     static_cast<std::size_t>(dx - bx0)];
                        if (c > slot) slot = c;
                    }
                }
            }
        }
        composite_mask(out_cov, out_r, out_g, out_b, out_a);
    }

    composite_mask(fg_cov, fg_r, fg_g, fg_b, fg_a);

    if (!dirty.is_empty()) {
        mark_dirty(dirty);
    }
}

}  // namespace pocketxp::rgss
