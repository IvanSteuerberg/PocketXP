// SPDX-License-Identifier: MIT
#include "pxp_writer.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <thread>
#include <unordered_set>

#include "audio_packer.hpp"
#include "image_io.hpp"
#include "lz4_codec.hpp"
#include "pocketxp/audio/adpcm_stream.hpp"
#include "rgssad_reader.hpp"
#include "ruby18_patcher.hpp"
#include "tex_packer.hpp"

namespace pxp_pack {
namespace {

namespace fs = std::filesystem;

bool read_disk_file(const fs::path& path, std::vector<std::uint8_t>& out, std::string* err);

struct SourceItem {
    std::string norm_path;
    std::string ext;
    bool from_memory = false;
    fs::path disk_path;
    std::vector<std::uint8_t> memory_bytes;
};

struct WorkOutput {
    bool ok = false;
    std::string error;
    std::string warning;
    std::uint64_t input_bytes = 0;

    std::string original_norm_path;
    std::string preferred_key;
    std::string ext;
    std::uint64_t path_hash = 0;
    AssetType asset_type = AssetType::Raw;
    CompressionType compression = CompressionType::None;
    std::uint16_t asset_flags = 0;
    std::uint32_t uncompressed_size = 0;
    std::vector<std::uint8_t> stored_payload;

    std::uint64_t tex_pages = 0;
    bool tex_paginated = false;
    pocketxp::pal::PixelFormat tex_fmt = pocketxp::pal::PixelFormat::RGBA8888;
    bool aud_converted = false;
    bool aud_raw_fallback = false;
    bool aud_midi_rendered = false;
    bool raw_compressed = false;
    bool script_patched = false;
    bool tex_compressed = false;
};

bool has_path_prefix(std::string_view path, std::string_view prefix) noexcept {
    return path.size() >= prefix.size() && path.compare(0, prefix.size(), prefix) == 0;
}

bool is_se_audio_path(std::string_view norm) noexcept {
    return has_path_prefix(norm, "audio/se/") || has_path_prefix(norm, "audio/me/");
}

bool is_long_music_path(std::string_view norm) noexcept {
    return has_path_prefix(norm, "audio/bgm/") || has_path_prefix(norm, "audio/bgs/");
}

// SoundFont files are pack-time build inputs only; never bundle them into the archive.
bool is_soundfont_file(std::string_view norm) noexcept {
    return path_extension_lower(norm) == ".sf2";
}

// Removes // and /* */ comments from mkxp.json-style JSON while preserving
// string literals (so URLs or "//" inside quoted values stay intact).
std::string strip_json_comments(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool in_string = false;
    bool escaped = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (in_string) {
            out.push_back(c);
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
            out.push_back(c);
            continue;
        }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            i += 2;
            while (i < text.size() && text[i] != '\n') {
                ++i;
            }
            if (i < text.size()) {
                out.push_back('\n');
            }
            continue;
        }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            i += 2;
            while (i + 1 < text.size() && !(text[i] == '*' && text[i + 1] == '/')) {
                ++i;
            }
            if (i + 1 < text.size()) {
                ++i;  // Land on '/', consumed by the loop increment.
            }
            out.push_back(' ');
            continue;
        }
        out.push_back(c);
    }
    return out;
}

// Parses a JSON string literal starting at text[pos] == '"' and advances pos
// past the closing quote. Returns the decoded contents.
std::string parse_json_string_at(std::string_view text, std::size_t& pos) {
    if (pos >= text.size() || text[pos] != '"') {
        return {};
    }
    ++pos;
    std::string out;
    while (pos < text.size()) {
        const char c = text[pos];
        if (c == '"') {
            ++pos;
            return out;
        }
        if (c == '\\' && pos + 1 < text.size()) {
            const char e = text[pos + 1];
            pos += 2;
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(e); break;
            }
            continue;
        }
        out.push_back(c);
        ++pos;
    }
    return out;
}

// Lightweight lookup of a `"key": "string value"` pair in comment-stripped JSON.
std::string find_json_string_value(std::string_view text, std::string_view key) {
    auto skip_ws = [&](std::size_t& p) {
        while (p < text.size() && (text[p] == ' ' || text[p] == '\t' || text[p] == '\r' ||
                                   text[p] == '\n')) {
            ++p;
        }
    };
    std::size_t pos = 0;
    while (pos < text.size()) {
        if (text[pos] != '"') {
            ++pos;
            continue;
        }
        const std::string token = parse_json_string_at(text, pos);
        if (token != key) {
            continue;
        }
        std::size_t p = pos;
        skip_ws(p);
        if (p >= text.size() || text[p] != ':') {
            continue;
        }
        ++p;
        skip_ws(p);
        if (p >= text.size() || text[p] != '"') {
            return {};
        }
        return parse_json_string_at(text, p);
    }
    return {};
}

// Resolves mkxp.json "midiSoundFont" relative to input_dir when the file exists.
bool resolve_mkxp_soundfont(const fs::path& input_dir, std::string& out_path) {
    const fs::path cfg_path = input_dir / "mkxp.json";
    std::error_code ec;
    if (!fs::is_regular_file(cfg_path, ec)) {
        return false;
    }
    std::vector<std::uint8_t> bytes;
    if (!read_disk_file(cfg_path, bytes, nullptr) || bytes.empty() ||
        bytes.size() > 4u * 1024u * 1024u) {
        return false;
    }
    std::string_view view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (view.size() >= 3 && static_cast<unsigned char>(view[0]) == 0xEFu &&
        static_cast<unsigned char>(view[1]) == 0xBBu &&
        static_cast<unsigned char>(view[2]) == 0xBFu) {
        view.remove_prefix(3);
    }
    const std::string cleaned = strip_json_comments(view);
    const std::string configured = find_json_string_value(cleaned, "midiSoundFont");
    if (configured.empty()) {
        return false;
    }
    fs::path sf_path(configured);
    if (sf_path.is_relative()) {
        sf_path = input_dir / sf_path;
    }
    if (!fs::is_regular_file(sf_path, ec)) {
        return false;
    }
    out_path = sf_path.lexically_normal().string();
    return true;
}

// Hybrid audio policy: short SFX (audio/se/, audio/me/, or small non-music files)
// are encoded to AUD_ADPCM for zero-latency playback; long OGG music streams under
// audio/bgm/ and audio/bgs/ (or any large OGG) are preserved verbatim as RAW so the
// runtime can stream them with Tremor without re-compression.
bool hybrid_preserve_raw_audio(std::string_view norm, std::string_view ext, std::size_t size) noexcept {
    if (is_se_audio_path(norm)) {
        return false;
    }
    if (ext == ".ogg" && (is_long_music_path(norm) || size >= kHybridShortAudioBytes)) {
        return true;
    }
    return false;
}

// Hybrid MP3 policy: long MP3 music (audio/bgm/, audio/bgs/, or large MP3 files)
// is transcoded to Ogg Vorbis and preserved as RAW so the runtime can stream it
// with Tremor; short SFX / small non-music MP3 files still become AUD_ADPCM.
bool hybrid_transcode_mp3_to_ogg(std::string_view norm, std::string_view ext, std::size_t size) noexcept {
    if (ext != ".mp3" || is_se_audio_path(norm)) {
        return false;
    }
    return is_long_music_path(norm) || size >= kHybridShortAudioBytes;
}

int collision_priority(std::string_view ext) noexcept {
    if (ext == ".png") return 0;
    if (ext == ".bmp") return 1;
    if (ext == ".gif") return 2;
    if (ext == ".ogg") return 0;
    if (ext == ".wav") return 1;
    if (ext == ".mp3") return 2;
    if (ext == ".mid" || ext == ".midi") return 3;
    return 10;
}

bool read_disk_file(const fs::path& path, std::vector<std::uint8_t>& out, std::string* err) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        if (err) {
            *err = "failed to open file: " + path.string();
        }
        return false;
    }
    const auto sz = ifs.tellg();
    if (sz < 0) {
        if (err) {
            *err = "failed to stat file: " + path.string();
        }
        return false;
    }
    out.resize(static_cast<std::size_t>(sz));
    if (sz > 0) {
        ifs.seekg(0, std::ios::beg);
        ifs.read(reinterpret_cast<char*>(out.data()), sz);
        if (!ifs) {
            if (err) {
                *err = "failed to read file: " + path.string();
            }
            return false;
        }
    }
    return true;
}

WorkOutput process_item(const SourceItem& item, const PackOptions& opts) {
    WorkOutput res;
    res.original_norm_path = item.norm_path;
    res.preferred_key = item.norm_path;
    res.ext = item.ext;

    std::vector<std::uint8_t> raw_owned;
    const std::uint8_t* raw_ptr = nullptr;
    std::size_t raw_size = 0;

    if (item.from_memory) {
        raw_ptr = item.memory_bytes.data();
        raw_size = item.memory_bytes.size();
    } else {
        if (!read_disk_file(item.disk_path, raw_owned, &res.error)) {
            return res;
        }
        raw_ptr = raw_owned.data();
        raw_size = raw_owned.size();
    }
    res.input_bytes = static_cast<std::uint64_t>(raw_size);

    if (is_image_ext(item.ext)) {
        RgbaImage img;
        std::string dec_err;
        if (decode_image_memory(raw_ptr, raw_size, item.ext, img, &dec_err)) {
            TexPackResult tpr;
            std::string pack_err;
            if (pack_texture_pica(img, opts.tex_format, tpr, &pack_err)) {
                res.asset_type = AssetType::TexPica;
                res.preferred_key = strip_extension(item.norm_path);
                res.asset_flags = tpr.asset_flags;
                res.uncompressed_size = static_cast<std::uint32_t>(tpr.payload.size());
                res.tex_pages = tpr.header.page_count;
                res.tex_paginated = (tpr.header.page_count > 1);
                res.tex_fmt = tpr.header.pixel_format;
                if (opts.compress_tex == CompressionType::Lz4 && tpr.payload.size() >= 32) {
                    std::vector<std::uint8_t> comp =
                        lz4_compress_block(tpr.payload.data(), tpr.payload.size());
                    if (comp.size() < tpr.payload.size()) {
                        res.compression = CompressionType::Lz4;
                        res.stored_payload = std::move(comp);
                        res.tex_compressed = true;
                        res.ok = true;
                        return res;
                    }
                }
                res.compression = CompressionType::None;
                res.stored_payload = std::move(tpr.payload);
                res.ok = true;
                return res;
            }
            res.warning = item.norm_path + ": TEX_PICA pack failed (" + pack_err + "), storing raw";
        } else {
            res.warning = item.norm_path + ": image decode failed (" + dec_err + "), storing raw";
        }
    } else if (is_audio_ext(item.ext)) {
        std::string transcode_warning;
        if (opts.audio_mode == AudioModeOption::Hybrid &&
            hybrid_transcode_mp3_to_ogg(item.norm_path, item.ext, raw_size)) {
            std::vector<std::uint8_t> ogg_bytes;
            std::string transcode_err;
            if (transcode_mp3_to_ogg_ffmpeg(raw_ptr, raw_size, ogg_bytes, &transcode_err) &&
                !ogg_bytes.empty()) {
                res.asset_type = AssetType::Raw;
                res.preferred_key = strip_extension(item.norm_path) + ".ogg";
                res.compression = CompressionType::None;
                res.uncompressed_size = static_cast<std::uint32_t>(ogg_bytes.size());
                res.stored_payload = std::move(ogg_bytes);
                res.ok = true;
                return res;
            }
            transcode_warning = item.norm_path + ": MP3->OGG transcode unavailable (" +
                                (transcode_err.empty() ? std::string("ffmpeg failed") : transcode_err) +
                                "), using hybrid fallback";
        }
        AudioModeOption effective_mode = opts.audio_mode;
        if (effective_mode == AudioModeOption::Hybrid) {
            effective_mode = hybrid_preserve_raw_audio(item.norm_path, item.ext, raw_size)
                                 ? AudioModeOption::Raw
                                 : AudioModeOption::Adpcm;
        }
        AudioPackResult apr;
        std::string aud_err;
        if (pack_audio_asset(raw_ptr, raw_size, item.ext, effective_mode, apr, &aud_err,
                             opts.audio_max_rate, opts.soundfont_path)) {
            if (apr.converted_to_adpcm) {
                res.asset_type = AssetType::AudAdpcm;
                res.preferred_key = strip_extension(item.norm_path);
                res.compression = CompressionType::None;
                res.asset_flags = apr.asset_flags;
                res.uncompressed_size = static_cast<std::uint32_t>(apr.payload.size());
                res.stored_payload = std::move(apr.payload);
                res.aud_converted = true;
                res.aud_midi_rendered = apr.midi_rendered;
                res.warning = transcode_warning;
                res.ok = true;
                return res;
            }
            res.aud_raw_fallback = (effective_mode == AudioModeOption::Adpcm);
            if (!apr.warning.empty()) {
                res.warning = item.norm_path + ": " + apr.warning;
            }
            if (!transcode_warning.empty()) {
                res.warning = res.warning.empty()
                                  ? transcode_warning
                                  : (transcode_warning + "; " + res.warning);
            }
            res.asset_type = AssetType::Raw;
            res.preferred_key = item.norm_path;
            res.compression = CompressionType::None;
            res.uncompressed_size = static_cast<std::uint32_t>(apr.payload.size());
            res.stored_payload = std::move(apr.payload);
            res.ok = true;
            return res;
        }
        res.warning = item.norm_path + ": audio pack failed (" + aud_err + "), storing raw";
        if (!transcode_warning.empty()) {
            res.warning = transcode_warning + "; " + res.warning;
        }
    } else if (opts.rewrite_ruby18 && item.ext == ".rb") {
        std::string text(reinterpret_cast<const char*>(raw_ptr), raw_size);
        Ruby18PatchResult patched = rewrite_ruby18_source(text);
        if (patched.rewrite_count > 0) {
            res.asset_type = AssetType::ScriptPatch;
            res.asset_flags = kAssetFlagScriptRuby18Patched;
            res.script_patched = true;
            const auto* p = reinterpret_cast<const std::uint8_t*>(patched.source.data());
            const std::size_t n = patched.source.size();
            res.uncompressed_size = static_cast<std::uint32_t>(n);
            if (opts.compress_raw == CompressionType::Lz4 && n >= 32) {
                std::vector<std::uint8_t> comp = lz4_compress_block(p, n);
                if (comp.size() < n) {
                    res.compression = CompressionType::Lz4;
                    res.stored_payload = std::move(comp);
                    res.raw_compressed = true;
                    res.ok = true;
                    return res;
                }
            }
            res.compression = CompressionType::None;
            res.stored_payload.assign(p, p + n);
            res.ok = true;
            return res;
        }
    }

    // Raw fallback / data assets (.rxdata, .dat, .json, .ttf, .rb, etc.).
    res.asset_type = AssetType::Raw;
    res.preferred_key = item.norm_path;
    res.uncompressed_size = static_cast<std::uint32_t>(raw_size);
    if (opts.compress_raw == CompressionType::Lz4 &&
        is_compressible_raw_ext(item.ext) &&
        raw_size >= 32) {
        std::vector<std::uint8_t> comp = lz4_compress_block(raw_ptr, raw_size);
        if (comp.size() < raw_size) {
            res.compression = CompressionType::Lz4;
            res.stored_payload = std::move(comp);
            res.raw_compressed = true;
            res.ok = true;
            return res;
        }
    }
    res.compression = CompressionType::None;
    res.stored_payload.assign(raw_ptr, raw_ptr + raw_size);
    res.ok = true;
    return res;
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char ch : s) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    std::ostringstream oss;
                    oss << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                        << static_cast<int>(ch);
                    out += oss.str();
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

const char* tex_opt_name(TexFormatOption opt) noexcept {
    switch (opt) {
        case TexFormatOption::Auto: return "auto";
        case TexFormatOption::Rgba5551: return "rgba5551";
        case TexFormatOption::Rgba4444: return "rgba4444";
        case TexFormatOption::Rgba8888: return "rgba8888";
        case TexFormatOption::Etc1a4: return "etc1a4";
    }
    return "auto";
}

const char* audio_mode_name(AudioModeOption opt) noexcept {
    switch (opt) {
        case AudioModeOption::Adpcm: return "adpcm";
        case AudioModeOption::Raw: return "raw";
        case AudioModeOption::Hybrid: return "hybrid";
    }
    return "hybrid";
}

const char* compression_name(CompressionType type) noexcept {
    return type == CompressionType::Lz4 ? "lz4" : "none";
}

bool is_pow2_page_dim(std::uint16_t dim) noexcept {
    if (dim < 8 || dim > pocketxp::pal::TexPicaHeader::kMaxPageDimension) {
        return false;
    }
    return (dim & static_cast<std::uint16_t>(dim - 1)) == 0;
}

std::size_t expected_tex_page_bytes(std::uint16_t w_pot,
                                    std::uint16_t h_pot,
                                    pocketxp::pal::PixelFormat fmt) noexcept {
    const std::size_t pixels = static_cast<std::size_t>(w_pot) * h_pot;
    switch (fmt) {
        case pocketxp::pal::PixelFormat::ETC1: return pixels / 2;
        case pocketxp::pal::PixelFormat::ETC1A4: return pixels;
        case pocketxp::pal::PixelFormat::RGBA5551:
        case pocketxp::pal::PixelFormat::RGBA4444: return pixels * 2;
        case pocketxp::pal::PixelFormat::RGBA8888: return pixels * 4;
    }
    return pixels * 4;
}

// Validates a decompressed TEX_PICA payload beyond the basic parser checks:
// header geometry, 2D page grid consistency, POT page dimensions, per-page
// byte sizes and exact payload length.
bool validate_tex_pica_payload(const std::vector<std::uint8_t>& payload,
                               std::uint16_t asset_flags,
                               const std::string& logical_path,
                               pocketxp::pal::TexPicaHeader& out_header,
                               std::string& out_error) {
    pocketxp::pal::TexPicaHeader h{};
    std::vector<ParsedTexPage> pages;
    std::string perr;
    if (!parse_tex_pica_payload(payload.data(), payload.size(), h, pages, &perr)) {
        out_error = logical_path + ": invalid TEX_PICA payload (" + perr + ")";
        return false;
    }
    if (h.orig_width == 0 || h.orig_height == 0) {
        out_error = logical_path + ": TEX_PICA header has zero dimensions";
        return false;
    }
    if (h.page_stride_x == 0 || h.page_stride_y == 0 ||
        h.page_stride_x > pocketxp::pal::TexPicaHeader::kMaxPageDimension ||
        h.page_stride_y > pocketxp::pal::TexPicaHeader::kMaxPageDimension) {
        out_error = logical_path + ": TEX_PICA header has invalid page stride";
        return false;
    }
    const std::uint32_t expected_cols =
        (static_cast<std::uint32_t>(h.orig_width) + h.page_stride_x - 1u) / h.page_stride_x;
    const std::uint32_t expected_rows =
        (static_cast<std::uint32_t>(h.orig_height) + h.page_stride_y - 1u) / h.page_stride_y;
    if (h.page_cols != expected_cols || h.page_rows != expected_rows ||
        static_cast<std::uint32_t>(h.page_count) != expected_cols * expected_rows) {
        out_error = logical_path + ": TEX_PICA header page grid does not match image dimensions";
        return false;
    }

    const bool entry_paginated = (asset_flags & kAssetFlagTexPaginated) != 0;
    if (entry_paginated != (h.page_count > 1)) {
        out_error = logical_path + ": TEX_PICA entry paginated flag does not match page_count";
        return false;
    }
    const bool entry_top_to_bottom = (asset_flags & kAssetFlagTexTopToBottom) != 0;
    const bool hdr_top_to_bottom = (h.flags & kTexFlagRowOrderTopToBottom) != 0;
    if (entry_top_to_bottom != hdr_top_to_bottom) {
        out_error = logical_path + ": TEX_PICA entry row-order flag does not match header flags";
        return false;
    }

    std::size_t expected_end = kTexPicaHeaderSize;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        const auto& desc = pages[i].desc;
        if (!is_pow2_page_dim(desc.page_w_pot) || !is_pow2_page_dim(desc.page_h_pot)) {
            out_error = logical_path + ": TEX_PICA page " + std::to_string(i) +
                        " has non-power-of-two dimensions";
            return false;
        }
        const std::uint32_t col = static_cast<std::uint32_t>(i) % h.page_cols;
        const std::uint32_t row = static_cast<std::uint32_t>(i) / h.page_cols;
        const std::uint32_t expect_w = std::min<std::uint32_t>(
            h.page_stride_x, static_cast<std::uint32_t>(h.orig_width) - col * h.page_stride_x);
        const std::uint32_t expect_h = std::min<std::uint32_t>(
            h.page_stride_y, static_cast<std::uint32_t>(h.orig_height) - row * h.page_stride_y);
        if (desc.logical_w != expect_w || desc.logical_h != expect_h ||
            desc.logical_w == 0 || desc.logical_h == 0 ||
            desc.logical_w > desc.page_w_pot || desc.logical_h > desc.page_h_pot) {
            out_error = logical_path + ": TEX_PICA page " + std::to_string(i) +
                        " logical dimensions do not match the pagination grid";
            return false;
        }
        const std::size_t expected_bytes =
            expected_tex_page_bytes(desc.page_w_pot, desc.page_h_pot, h.pixel_format);
        if (desc.byte_size != expected_bytes) {
            out_error = logical_path + ": TEX_PICA page " + std::to_string(i) +
                        " byte_size does not match its pixel format and dimensions";
            return false;
        }
        expected_end += kTexPageDescSize + static_cast<std::size_t>(desc.byte_size);
    }
    if (expected_end != payload.size()) {
        out_error = logical_path + ": TEX_PICA payload size does not match its page table";
        return false;
    }
    out_header = h;
    return true;
}

bool validate_aud_adpcm_payload(const std::vector<std::uint8_t>& payload,
                                std::uint16_t asset_flags,
                                const std::string& logical_path,
                                std::string& out_error) {
    pocketxp::pal::AdpcmStreamHeader header{};
    std::size_t data_offset = 0;
    std::string perr;
    if (!pocketxp::audio::parse_adpcm_stream(payload.data(), payload.size(), header, data_offset,
                                            &perr)) {
        out_error = logical_path + ": invalid AUD_ADPCM payload (" + perr + ")";
        return false;
    }
    const bool stereo_flag = (asset_flags & kAssetFlagAudStereo) != 0;
    if (stereo_flag != (header.channels == 2)) {
        out_error = logical_path + ": AUD_ADPCM stereo flag does not match channel count";
        return false;
    }
    const bool loop_flag = (asset_flags & kAssetFlagAudHasLoop) != 0;
    if (loop_flag != (header.loop_length > 0)) {
        out_error = logical_path + ": AUD_ADPCM loop flag does not match loop range";
        return false;
    }
    return true;
}

}  // namespace

std::string format_pack_report_json(const PackOptions& options, const PackStats& stats) {
    const double input_mb = static_cast<double>(stats.input_bytes) / (1024.0 * 1024.0);
    const double output_mb = static_cast<double>(stats.output_bytes) / (1024.0 * 1024.0);
    const double ratio = (stats.input_bytes > 0)
                             ? static_cast<double>(stats.output_bytes) /
                                   static_cast<double>(stats.input_bytes)
                             : 0.0;
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(4);
    oss << "{\n"
        << "  \"input\": \"" << json_escape(options.input_path) << "\",\n"
        << "  \"output\": \"" << json_escape(options.output_path) << "\",\n"
        << "  \"tex_format\": \"" << tex_opt_name(options.tex_format) << "\",\n"
        << "  \"audio_mode\": \"" << audio_mode_name(options.audio_mode) << "\",\n"
        << "  \"audio_max_rate\": " << options.audio_max_rate << ",\n"
        << "  \"compress_raw\": \"" << compression_name(options.compress_raw) << "\",\n"
        << "  \"compress_tex\": \"" << compression_name(options.compress_tex) << "\",\n"
        << "  \"rewrite_ruby18\": " << (options.rewrite_ruby18 ? "true" : "false") << ",\n"
        << "  \"files_scanned\": " << stats.files_scanned << ",\n"
        << "  \"files_packed\": " << stats.files_packed << ",\n"
        << "  \"files_skipped_junk\": " << stats.files_skipped_junk << ",\n"
        << "  \"input_bytes\": " << stats.input_bytes << ",\n"
        << "  \"output_bytes\": " << stats.output_bytes << ",\n"
        << "  \"input_mb\": " << input_mb << ",\n"
        << "  \"output_mb\": " << output_mb << ",\n"
        << "  \"compression_ratio\": " << ratio << ",\n"
        << "  \"raw_count\": " << stats.raw_count << ",\n"
        << "  \"raw_compressed_count\": " << stats.raw_compressed_count << ",\n"
        << "  \"tex_count\": " << stats.tex_count << ",\n"
        << "  \"tex_pages_total\": " << stats.tex_pages_total << ",\n"
        << "  \"tex_paginated_count\": " << stats.tex_paginated_count << ",\n"
        << "  \"tex_etc1_count\": " << stats.tex_etc1_count << ",\n"
        << "  \"tex_etc1a4_count\": " << stats.tex_etc1a4_count << ",\n"
        << "  \"tex_rgba5551_count\": " << stats.tex_rgba5551_count << ",\n"
        << "  \"tex_rgba4444_count\": " << stats.tex_rgba4444_count << ",\n"
        << "  \"tex_rgba8888_count\": " << stats.tex_rgba8888_count << ",\n"
        << "  \"tex_output_bytes\": " << stats.tex_output_bytes << ",\n"
        << "  \"tex_uncompressed_bytes\": " << stats.tex_uncompressed_bytes << ",\n"
        << "  \"tex_compressed_count\": " << stats.tex_compressed_count << ",\n"
        << "  \"aud_adpcm_count\": " << stats.aud_adpcm_count << ",\n"
        << "  \"aud_raw_fallback_count\": " << stats.aud_raw_fallback_count << ",\n"
        << "  \"aud_midi_rendered_count\": " << stats.aud_midi_rendered_count << ",\n"
        << "  \"aud_output_bytes\": " << stats.aud_output_bytes << ",\n"
        << "  \"raw_output_bytes\": " << stats.raw_output_bytes << ",\n"
        << "  \"script_patch_count\": " << stats.script_patch_count << ",\n"
        << "  \"fat32_limit_exceeded\": "
        << (stats.output_bytes >= kFat32MaxFileBytes ? "true" : "false") << ",\n"
        << "  \"warning_count\": " << stats.warning_count << ",\n"
        << "  \"elapsed_ms\": " << stats.elapsed_ms << "\n"
        << "}\n";
    return oss.str();
}

bool pack_to_pxp(const PackOptions& options, PackStats& out_stats, std::string* out_error) {
    const auto t0 = std::chrono::steady_clock::now();
    out_stats = {};

    if (options.input_path.empty() || options.output_path.empty()) {
        if (out_error) {
            *out_error = "input and output paths are required";
        }
        return false;
    }

    const fs::path in_path(options.input_path);
    std::error_code ec;
    if (!fs::exists(in_path, ec)) {
        if (out_error) {
            *out_error = "input path does not exist: " + options.input_path;
        }
        return false;
    }

    std::vector<SourceItem> items;
    if (fs::is_directory(in_path, ec)) {
        fs::recursive_directory_iterator it(in_path, fs::directory_options::skip_permission_denied, ec);
        if (ec) {
            if (out_error) {
                *out_error = "failed to scan directory: " + ec.message();
            }
            return false;
        }
        for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) {
                break;
            }
            if (!it->is_regular_file(ec)) {
                continue;
            }
            const fs::path rel = fs::relative(it->path(), in_path, ec);
            if (ec) {
                continue;
            }
            const std::string norm = normalize_rel_path(rel.generic_string());
            if (norm.empty()) {
                continue;
            }
            ++out_stats.files_scanned;
            if (is_desktop_junk_path(norm) || is_soundfont_file(norm)) {
                ++out_stats.files_skipped_junk;
                continue;
            }
            SourceItem item;
            item.norm_path = norm;
            item.ext = path_extension_lower(norm);
            item.from_memory = false;
            item.disk_path = it->path();
            items.push_back(std::move(item));
        }
    } else if (is_rgssad_file(options.input_path)) {
        std::vector<RgssadEntry> entries;
        if (!read_rgssad_archive(options.input_path, entries, out_error)) {
            return false;
        }
        items.reserve(entries.size());
        for (auto& e : entries) {
            const std::string norm = normalize_rel_path(e.raw_path);
            if (norm.empty()) {
                continue;
            }
            ++out_stats.files_scanned;
            if (is_desktop_junk_path(norm) || is_soundfont_file(norm)) {
                ++out_stats.files_skipped_junk;
                continue;
            }
            SourceItem item;
            item.norm_path = norm;
            item.ext = path_extension_lower(norm);
            item.from_memory = true;
            item.memory_bytes = std::move(e.data);
            items.push_back(std::move(item));
        }
    } else {
        if (out_error) {
            *out_error = "input must be a project directory or RGSSAD archive: " + options.input_path;
        }
        return false;
    }

    // Sort input items deterministically prior to dispatching workers.
    std::sort(items.begin(), items.end(), [](const SourceItem& a, const SourceItem& b) {
        return a.norm_path < b.norm_path;
    });

    // Resolve an optional SoundFont for offline MIDI rendering: explicit CLI
    // --soundfont wins, otherwise fall back to mkxp.json "midiSoundFont" for
    // loose directory inputs when the referenced .sf2 exists on disk.
    PackOptions effective_options = options;
    if (effective_options.soundfont_path.empty() && fs::is_directory(in_path, ec)) {
        std::string autodetected;
        if (resolve_mkxp_soundfont(in_path, autodetected)) {
            effective_options.soundfont_path = autodetected;
        }
    }

    std::vector<WorkOutput> results(items.size());
    std::size_t thread_count = options.threads;
    if (thread_count == 0) {
        const unsigned int hw = std::thread::hardware_concurrency();
        thread_count = hw > 0 ? static_cast<std::size_t>(hw) : 1u;
    }
    thread_count = std::max<std::size_t>(1u, std::min<std::size_t>(thread_count, items.size() > 0 ? items.size() : 1u));

    std::atomic<std::size_t> next_index{0};
    auto worker_fn = [&]() {
        for (;;) {
            const std::size_t idx = next_index.fetch_add(1, std::memory_order_relaxed);
            if (idx >= items.size()) {
                break;
            }
            results[idx] = process_item(items[idx], effective_options);
        }
    };

    if (thread_count == 1 || items.size() <= 1) {
        worker_fn();
    } else {
        std::vector<std::thread> pool;
        pool.reserve(thread_count);
        for (std::size_t t = 0; t < thread_count; ++t) {
            pool.emplace_back(worker_fn);
        }
        for (auto& th : pool) {
            th.join();
        }
    }

    std::vector<std::string> warnings;
    for (const auto& r : results) {
        if (!r.ok) {
            if (out_error) {
                *out_error = r.original_norm_path + ": " + r.error;
            }
            return false;
        }
        if (!r.warning.empty()) {
            warnings.push_back(r.warning);
        }
        out_stats.input_bytes += r.input_bytes;
        if (r.aud_midi_rendered) {
            ++out_stats.aud_midi_rendered_count;
        }
    }

    // Deterministic logical-key collision resolution (e.g. hero.png + hero.bmp).
    std::vector<std::size_t> order(results.size());
    for (std::size_t i = 0; i < results.size(); ++i) {
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const auto& ra = results[a];
        const auto& rb = results[b];
        if (ra.preferred_key != rb.preferred_key) {
            return ra.preferred_key < rb.preferred_key;
        }
        const int pa = collision_priority(ra.ext);
        const int pb = collision_priority(rb.ext);
        if (pa != pb) {
            return pa < pb;
        }
        return ra.original_norm_path < rb.original_norm_path;
    });

    std::unordered_set<std::string> used_keys;
    used_keys.reserve(results.size() * 2 + 16);
    for (std::size_t idx : order) {
        auto& r = results[idx];
        if (used_keys.insert(r.preferred_key).second) {
            r.path_hash = fnv1a_64(r.preferred_key);
        } else {
            warnings.push_back(r.original_norm_path + ": stem collision with '" + r.preferred_key +
                               "', retaining full path");
            r.preferred_key = r.original_norm_path;
            used_keys.insert(r.preferred_key);
            r.path_hash = fnv1a_64(r.preferred_key);
        }
    }

    // Sort final index table strictly by (path_hash, normalized_path) for O(log N) binary search.
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const auto& ra = results[a];
        const auto& rb = results[b];
        if (ra.path_hash != rb.path_hash) {
            return ra.path_hash < rb.path_hash;
        }
        return ra.preferred_key < rb.preferred_key;
    });

    // Build string table and compute 64-byte aligned payload offsets.
    std::vector<std::uint8_t> string_table;
    std::vector<std::uint32_t> name_offsets(results.size(), 0);
    for (std::size_t idx : order) {
        name_offsets[idx] = static_cast<std::uint32_t>(string_table.size());
        const auto& key = results[idx].preferred_key;
        string_table.insert(string_table.end(), key.begin(), key.end());
        string_table.push_back('\0');
    }

    const std::uint64_t index_offset = kPxpHeaderSize;
    const std::uint64_t strings_offset =
        index_offset + static_cast<std::uint64_t>(order.size()) * kPxpIndexEntrySize;
    const std::uint64_t strings_size = static_cast<std::uint64_t>(string_table.size());
    std::uint64_t cursor = align_up(strings_offset + strings_size, kPxpPayloadAlign);

    std::vector<std::uint8_t> index_bytes(order.size() * kPxpIndexEntrySize, 0);
    std::vector<std::uint64_t> data_offsets(results.size(), 0);
    std::uint32_t header_flags = 0;

    for (std::size_t i = 0; i < order.size(); ++i) {
        const std::size_t idx = order[i];
        const auto& r = results[idx];
        data_offsets[idx] = cursor;
        const std::uint32_t stored_sz = static_cast<std::uint32_t>(r.stored_payload.size());
        cursor = align_up(cursor + stored_sz, kPxpPayloadAlign);

        std::uint8_t* ent = index_bytes.data() + i * kPxpIndexEntrySize;
        write_u64_le(ent + 0x00, r.path_hash);
        write_u64_le(ent + 0x08, data_offsets[idx]);
        write_u32_le(ent + 0x10, stored_sz);
        write_u32_le(ent + 0x14, r.uncompressed_size);
        write_u32_le(ent + 0x18, name_offsets[idx]);
        ent[0x1C] = static_cast<std::uint8_t>(r.asset_type);
        ent[0x1D] = static_cast<std::uint8_t>(r.compression);
        write_u16_le(ent + 0x1E, r.asset_flags);

        if (r.asset_type == AssetType::ScriptPatch) {
            header_flags |= kPxpFlagHasScriptPatches;
            ++out_stats.script_patch_count;
            if (r.raw_compressed) ++out_stats.raw_compressed_count;
        } else if (r.asset_type == AssetType::TexPica) {
            ++out_stats.tex_count;
            out_stats.tex_pages_total += r.tex_pages;
            out_stats.tex_output_bytes += stored_sz;
            out_stats.tex_uncompressed_bytes += r.uncompressed_size;
            if (r.tex_compressed || r.compression == CompressionType::Lz4) {
                ++out_stats.tex_compressed_count;
            }
            if (r.tex_paginated) ++out_stats.tex_paginated_count;
            switch (r.tex_fmt) {
                case pocketxp::pal::PixelFormat::ETC1: ++out_stats.tex_etc1_count; break;
                case pocketxp::pal::PixelFormat::ETC1A4: ++out_stats.tex_etc1a4_count; break;
                case pocketxp::pal::PixelFormat::RGBA5551: ++out_stats.tex_rgba5551_count; break;
                case pocketxp::pal::PixelFormat::RGBA4444: ++out_stats.tex_rgba4444_count; break;
                case pocketxp::pal::PixelFormat::RGBA8888: ++out_stats.tex_rgba8888_count; break;
            }
        } else if (r.asset_type == AssetType::AudAdpcm) {
            ++out_stats.aud_adpcm_count;
            out_stats.aud_output_bytes += stored_sz;
        } else {
            ++out_stats.raw_count;
            out_stats.raw_output_bytes += stored_sz;
            if (r.raw_compressed) ++out_stats.raw_compressed_count;
            if (r.aud_raw_fallback) ++out_stats.aud_raw_fallback_count;
        }
    }

    // Write output archive.
    const fs::path out_path(options.output_path);
    if (out_path.has_parent_path()) {
        fs::create_directories(out_path.parent_path(), ec);
    }
    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        if (out_error) {
            *out_error = "failed to open output file: " + options.output_path;
        }
        return false;
    }

    std::uint8_t header[kPxpHeaderSize]{};
    std::memcpy(header + 0x00, "PXP1", 4);
    write_u16_le(header + 0x04, kPxpVersionMajor);
    write_u16_le(header + 0x06, kPxpVersionMinor);
    write_u32_le(header + 0x08, header_flags);
    write_u32_le(header + 0x0C, static_cast<std::uint32_t>(order.size()));
    write_u64_le(header + 0x10, index_offset);
    write_u64_le(header + 0x18, strings_offset);
    write_u64_le(header + 0x20, strings_size);

    ofs.write(reinterpret_cast<const char*>(header), kPxpHeaderSize);
    if (!index_bytes.empty()) {
        ofs.write(reinterpret_cast<const char*>(index_bytes.data()),
                  static_cast<std::streamsize>(index_bytes.size()));
    }
    if (!string_table.empty()) {
        ofs.write(reinterpret_cast<const char*>(string_table.data()),
                  static_cast<std::streamsize>(string_table.size()));
    }

    std::uint64_t file_pos = strings_offset + strings_size;
    std::uint8_t zero_pad[kPxpPayloadAlign]{};
    for (std::size_t idx : order) {
        const std::uint64_t target = data_offsets[idx];
        if (target > file_pos) {
            const std::size_t pad = static_cast<std::size_t>(target - file_pos);
            ofs.write(reinterpret_cast<const char*>(zero_pad), static_cast<std::streamsize>(pad));
            file_pos = target;
        }
        const auto& payload = results[idx].stored_payload;
        if (!payload.empty()) {
            ofs.write(reinterpret_cast<const char*>(payload.data()),
                      static_cast<std::streamsize>(payload.size()));
            file_pos += payload.size();
        }
    }

    ofs.flush();
    if (!ofs) {
        if (out_error) {
            *out_error = "write error while producing .pxp archive";
        }
        return false;
    }

    out_stats.files_packed = static_cast<std::uint64_t>(order.size());
    out_stats.output_bytes = file_pos;
    if (out_stats.output_bytes >= kFat32MaxFileBytes) {
        warnings.push_back(
            "output archive is " + std::to_string(out_stats.output_bytes) + " bytes, which reaches or exceeds the FAT32 4 GiB file-size limit (4294967295 bytes); it cannot be copied to an SD card");
    }
    out_stats.warning_count = static_cast<std::uint64_t>(warnings.size());
    if (!warnings.empty()) {
        std::ostringstream ws;
        const std::size_t limit = std::min<std::size_t>(warnings.size(), 16);
        for (std::size_t i = 0; i < limit; ++i) {
            if (i > 0) ws << "\n";
            ws << "  warning: " << warnings[i];
        }
        if (warnings.size() > limit) {
            ws << "\n  ... and " << (warnings.size() - limit) << " more warnings";
        }
        out_stats.warnings_summary = ws.str();
    }

    const auto t1 = std::chrono::steady_clock::now();
    out_stats.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (!options.report_json_path.empty()) {
        const fs::path rep_path(options.report_json_path);
        if (rep_path.has_parent_path()) {
            fs::create_directories(rep_path.parent_path(), ec);
        }
        std::ofstream rofs(rep_path, std::ios::binary | std::ios::trunc);
        if (!rofs) {
            if (out_error) {
                *out_error = "failed to write report JSON: " + options.report_json_path;
            }
            return false;
        }
        const std::string json = format_pack_report_json(options, out_stats);
        rofs.write(json.data(), static_cast<std::streamsize>(json.size()));
    }

    return true;
}

bool read_pxp_directory(const std::string& pxp_path,
                        PxpHeaderInfo& out_header,
                        std::vector<PxpIndexEntryInfo>& out_entries,
                        std::string* out_error) {
    out_header = {};
    out_entries.clear();

    std::ifstream ifs(pxp_path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        if (out_error) *out_error = "failed to open .pxp archive: " + pxp_path;
        return false;
    }
    const auto sz = ifs.tellg();
    if (sz < static_cast<std::streamoff>(kPxpHeaderSize)) {
        if (out_error) *out_error = ".pxp file smaller than 64-byte header";
        return false;
    }
    const std::uint64_t file_size = static_cast<std::uint64_t>(sz);
    ifs.seekg(0, std::ios::beg);

    std::uint8_t hdr[kPxpHeaderSize]{};
    ifs.read(reinterpret_cast<char*>(hdr), kPxpHeaderSize);
    if (ifs.gcount() != static_cast<std::streamsize>(kPxpHeaderSize) ||
        std::memcmp(hdr, "PXP1", 4) != 0) {
        if (out_error) *out_error = "invalid PXP1 magic";
        return false;
    }

    out_header.version_major = read_u16_le(hdr + 0x04);
    out_header.version_minor = read_u16_le(hdr + 0x06);
    out_header.flags = read_u32_le(hdr + 0x08);
    out_header.entry_count = read_u32_le(hdr + 0x0C);
    out_header.index_offset = read_u64_le(hdr + 0x10);
    out_header.strings_offset = read_u64_le(hdr + 0x18);
    out_header.strings_size = read_u64_le(hdr + 0x20);

    const std::uint64_t index_bytes_len =
        static_cast<std::uint64_t>(out_header.entry_count) * kPxpIndexEntrySize;
    if (out_header.index_offset > file_size || index_bytes_len > file_size - out_header.index_offset ||
        out_header.strings_offset > file_size || out_header.strings_size > file_size - out_header.strings_offset) {
        if (out_error) *out_error = ".pxp table offsets exceed file bounds";
        return false;
    }

    std::vector<std::uint8_t> idx_buf(static_cast<std::size_t>(index_bytes_len));
    if (!idx_buf.empty()) {
        ifs.seekg(static_cast<std::streamoff>(out_header.index_offset), std::ios::beg);
        ifs.read(reinterpret_cast<char*>(idx_buf.data()), static_cast<std::streamsize>(idx_buf.size()));
        if (!ifs) {
            if (out_error) *out_error = "failed to read .pxp index table";
            return false;
        }
    }

    std::string str_buf(static_cast<std::size_t>(out_header.strings_size), '\0');
    if (!str_buf.empty()) {
        ifs.seekg(static_cast<std::streamoff>(out_header.strings_offset), std::ios::beg);
        ifs.read(str_buf.data(), static_cast<std::streamsize>(str_buf.size()));
        if (!ifs) {
            if (out_error) *out_error = "failed to read .pxp string table";
            return false;
        }
    }

    out_entries.reserve(out_header.entry_count);
    for (std::uint32_t i = 0; i < out_header.entry_count; ++i) {
        const std::uint8_t* ent = idx_buf.data() + static_cast<std::size_t>(i) * kPxpIndexEntrySize;
        PxpIndexEntryInfo info;
        info.path_hash = read_u64_le(ent + 0x00);
        info.data_offset = read_u64_le(ent + 0x08);
        info.stored_size = read_u32_le(ent + 0x10);
        info.uncompressed_size = read_u32_le(ent + 0x14);
        info.name_offset = read_u32_le(ent + 0x18);
        info.asset_type = static_cast<AssetType>(ent[0x1C]);
        info.compression = static_cast<CompressionType>(ent[0x1D]);
        info.asset_flags = read_u16_le(ent + 0x1E);

        if (info.name_offset >= str_buf.size()) {
            if (out_error) *out_error = ".pxp entry name_offset out of bounds";
            return false;
        }
        const std::size_t nul = str_buf.find('\0', info.name_offset);
        if (nul == std::string::npos) {
            if (out_error) *out_error = ".pxp string entry missing null terminator";
            return false;
        }
        info.logical_path = str_buf.substr(info.name_offset, nul - info.name_offset);
        if (info.data_offset > file_size || info.stored_size > file_size - info.data_offset) {
            if (out_error) *out_error = ".pxp entry payload exceeds file bounds";
            return false;
        }
        out_entries.push_back(std::move(info));
    }

    return true;
}

bool read_pxp_entry_payload(const std::string& pxp_path,
                            const PxpIndexEntryInfo& entry,
                            std::vector<std::uint8_t>& out_payload,
                            std::string* out_error) {
    out_payload.clear();
    std::ifstream ifs(pxp_path, std::ios::binary);
    if (!ifs) {
        if (out_error) *out_error = "failed to open .pxp archive: " + pxp_path;
        return false;
    }
    ifs.seekg(static_cast<std::streamoff>(entry.data_offset), std::ios::beg);
    std::vector<std::uint8_t> stored(entry.stored_size);
    if (entry.stored_size > 0) {
        ifs.read(reinterpret_cast<char*>(stored.data()), static_cast<std::streamsize>(entry.stored_size));
        if (!ifs) {
            if (out_error) *out_error = "failed to read .pxp entry payload";
            return false;
        }
    }
    if (entry.compression == CompressionType::Lz4) {
        return lz4_decompress_block(
            stored.data(), stored.size(), entry.uncompressed_size, out_payload, out_error);
    }
    if (entry.compression == CompressionType::None) {
        out_payload = std::move(stored);
        return true;
    }
    if (out_error) *out_error = "unsupported .pxp compression type";
    return false;
}

std::string format_inspect_summary(const std::string& pxp_path, const InspectReport& report) {
    const double file_mb = static_cast<double>(report.file_size) / (1024.0 * 1024.0);
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    oss << "pxp-pack inspect: " << pxp_path << "\n"
        << "  archive:  PXP v" << report.header.version_major << "."
        << report.header.version_minor << ", " << report.header.entry_count << " entries, "
        << report.file_size << " bytes (" << file_mb << " MB), flags=0x" << std::hex
        << std::setw(8) << std::setfill('0') << report.header.flags << std::dec
        << std::setfill(' ') << "\n"
        << "  verified: "
        << (report.payloads_verified
                ? "yes (LZ4, TEX_PICA and AUD_ADPCM payloads validated)"
                : "no (pass --verify to decompress and validate payloads)")
        << "\n"
        << "  textures: " << report.tex_count;
    if (report.payloads_verified) {
        oss << " (" << report.tex_pages_total << " pages, " << report.tex_paginated_count
            << " paginated)"
            << " [ETC1=" << report.tex_etc1_count
            << " ETC1A4=" << report.tex_etc1a4_count
            << " RGBA5551=" << report.tex_rgba5551_count
            << " RGBA4444=" << report.tex_rgba4444_count
            << " RGBA8888=" << report.tex_rgba8888_count << "]";
    } else {
        oss << " (page/format breakdown requires --verify)";
    }
    oss << "\n"
        << "  audio:    " << report.aud_adpcm_count << " ADPCM (" << report.aud_stored_bytes
        << " bytes)\n"
        << "  raw:      " << report.raw_count << " (" << report.raw_compressed_count << " LZ4, "
        << report.raw_stored_bytes << " bytes)"
        << " | script patches: " << report.script_patch_count << " (" << report.script_stored_bytes
        << " bytes)\n"
        << "  bytes:    " << report.stored_bytes << " stored / " << report.uncompressed_bytes
        << " uncompressed; LZ4: " << report.lz4_entry_count << " entries ("
        << report.lz4_stored_bytes << " -> " << report.lz4_uncompressed_bytes << " bytes)\n"
        << "  warnings: " << report.warning_count << "\n";
    if (!report.warnings_summary.empty()) {
        oss << report.warnings_summary << "\n";
    }
    return oss.str();
}

std::string format_inspect_entry_list(const InspectReport& report) {
    auto type_label = [](AssetType t) -> const char* {
        switch (t) {
            case AssetType::Raw: return "RAW";
            case AssetType::TexPica: return "TEX_PICA";
            case AssetType::AudAdpcm: return "AUD_ADPCM";
            case AssetType::ScriptPatch: return "SCRIPT_PATCH";
        }
        return "UNKNOWN";
    };
    std::ostringstream oss;
    oss << "Entries (" << report.entries.size() << "):\n";
    for (const auto& e : report.entries) {
        oss << "  " << std::left << std::setw(12) << type_label(e.asset_type) << " "
            << std::setw(4) << (e.compression == CompressionType::Lz4 ? "LZ4" : "NONE") << " "
            << std::right << std::setw(10) << e.stored_size << " / "
            << std::setw(10) << e.uncompressed_size << "  "
            << e.logical_path << "\n";
    }
    return oss.str();
}

std::string format_inspect_report_json(const std::string& pxp_path, const InspectReport& report) {
    const double file_mb = static_cast<double>(report.file_size) / (1024.0 * 1024.0);
    std::ostringstream oss;
    oss << "{\n"
        << "  \"archive\": \"" << json_escape(pxp_path) << "\",\n"
        << "  \"version_major\": " << report.header.version_major << ",\n"
        << "  \"version_minor\": " << report.header.version_minor << ",\n"
        << "  \"flags\": " << report.header.flags << ",\n"
        << "  \"entry_count\": " << report.header.entry_count << ",\n"
        << "  \"index_offset\": " << report.header.index_offset << ",\n"
        << "  \"strings_offset\": " << report.header.strings_offset << ",\n"
        << "  \"strings_size\": " << report.header.strings_size << ",\n"
        << "  \"file_size\": " << report.file_size << ",\n"
        << "  \"file_mb\": " << std::fixed << std::setprecision(4) << file_mb << ",\n"
        << "  \"payloads_verified\": " << (report.payloads_verified ? "true" : "false") << ",\n"
        << "  \"fat32_limit_exceeded\": " << (report.fat32_limit_exceeded ? "true" : "false")
        << ",\n"
        << "  \"warning_count\": " << report.warning_count << ",\n"
        << "  \"raw_count\": " << report.raw_count << ",\n"
        << "  \"raw_compressed_count\": " << report.raw_compressed_count << ",\n"
        << "  \"tex_count\": " << report.tex_count << ",\n"
        << "  \"tex_paginated_count\": " << report.tex_paginated_count << ",\n"
        << "  \"tex_pages_total\": " << report.tex_pages_total << ",\n"
        << "  \"tex_etc1_count\": " << report.tex_etc1_count << ",\n"
        << "  \"tex_etc1a4_count\": " << report.tex_etc1a4_count << ",\n"
        << "  \"tex_rgba5551_count\": " << report.tex_rgba5551_count << ",\n"
        << "  \"tex_rgba4444_count\": " << report.tex_rgba4444_count << ",\n"
        << "  \"tex_rgba8888_count\": " << report.tex_rgba8888_count << ",\n"
        << "  \"aud_adpcm_count\": " << report.aud_adpcm_count << ",\n"
        << "  \"script_patch_count\": " << report.script_patch_count << ",\n"
        << "  \"lz4_entry_count\": " << report.lz4_entry_count << ",\n"
        << "  \"stored_bytes\": " << report.stored_bytes << ",\n"
        << "  \"uncompressed_bytes\": " << report.uncompressed_bytes << ",\n"
        << "  \"lz4_stored_bytes\": " << report.lz4_stored_bytes << ",\n"
        << "  \"lz4_uncompressed_bytes\": " << report.lz4_uncompressed_bytes << ",\n"
        << "  \"raw_stored_bytes\": " << report.raw_stored_bytes << ",\n"
        << "  \"tex_stored_bytes\": " << report.tex_stored_bytes << ",\n"
        << "  \"tex_uncompressed_bytes\": " << report.tex_uncompressed_bytes << ",\n"
        << "  \"aud_stored_bytes\": " << report.aud_stored_bytes << ",\n"
        << "  \"script_stored_bytes\": " << report.script_stored_bytes << "\n"
        << "}\n";
    return oss.str();
}

bool inspect_pxp_archive(const std::string& pxp_path,
                         InspectReport& out,
                         bool verify_payloads,
                         std::string* out_error) {
    out = {};
    out.payloads_verified = false;

    std::error_code ec;
    const auto fs_size = fs::file_size(fs::path(pxp_path), ec);
    if (ec) {
        if (out_error) *out_error = "failed to stat .pxp archive: " + pxp_path;
        return false;
    }

    PxpHeaderInfo header{};
    std::vector<PxpIndexEntryInfo> entries;
    std::string err;
    if (!read_pxp_directory(pxp_path, header, entries, &err)) {
        if (out_error) *out_error = err;
        return false;
    }

    if (header.version_major != kPxpVersionMajor) {
        if (out_error) {
            *out_error = "unsupported .pxp version " + std::to_string(header.version_major) + "." +
                         std::to_string(header.version_minor);
        }
        return false;
    }
    if (header.index_offset < kPxpHeaderSize) {
        if (out_error) *out_error = ".pxp index table overlaps the 64-byte header";
        return false;
    }
    const std::uint64_t index_bytes =
        static_cast<std::uint64_t>(header.entry_count) * kPxpIndexEntrySize;
    if (header.strings_offset < header.index_offset + index_bytes) {
        if (out_error) *out_error = ".pxp string table overlaps the index table";
        return false;
    }

    out.header = header;
    out.entries = entries;
    out.file_size = static_cast<std::uint64_t>(fs_size);

    std::vector<std::string> warnings;
    auto add_warning = [&](std::string w) { warnings.push_back(std::move(w)); };

    if ((header.flags & ~kPxpFlagHasScriptPatches) != 0) {
        std::ostringstream ws;
        ws << "archive header has unknown flag bits 0x" << std::hex
           << (header.flags & ~kPxpFlagHasScriptPatches);
        add_warning(ws.str());
    }
    if (header.index_offset != kPxpHeaderSize) {
        add_warning("index table does not start immediately after the 64-byte header");
    }

    if (header.strings_offset > out.file_size ||
        header.strings_size > out.file_size - header.strings_offset) {
        if (out_error) *out_error = ".pxp string table exceeds file bounds";
        return false;
    }
    const std::uint64_t tables_end = header.strings_offset + header.strings_size;
    std::uint64_t max_payload_end = tables_end;
    std::unordered_set<std::string> seen_paths;
    seen_paths.reserve(entries.size() * 2 + 16);

    auto fail = [&](const std::string& message) {
        if (out_error) *out_error = message;
        return false;
    };

    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        if (e.logical_path.empty()) {
            return fail(".pxp entry " + std::to_string(i) + " has an empty path");
        }
        if (normalize_rel_path(e.logical_path) != e.logical_path) {
            return fail(".pxp entry '" + e.logical_path + "' path is not normalized");
        }
        if (fnv1a_64(e.logical_path) != e.path_hash) {
            return fail(".pxp entry '" + e.logical_path +
                        "': FNV-1a path_hash mismatch (TOC corrupted)");
        }
        if (i > 0) {
            const auto& prev = entries[i - 1];
            if (e.path_hash < prev.path_hash) {
                return fail(".pxp index table is not sorted by path_hash at entry '" +
                            e.logical_path + "'");
            }
            if (e.path_hash == prev.path_hash && !(prev.logical_path < e.logical_path)) {
                return fail(".pxp index table is not sorted by path at entry '" +
                            e.logical_path + "'");
            }
        }
        if (!seen_paths.insert(e.logical_path).second) {
            return fail(".pxp duplicate index entry path: " + e.logical_path);
        }
        if (static_cast<std::uint8_t>(e.asset_type) >
            static_cast<std::uint8_t>(AssetType::ScriptPatch)) {
            return fail(".pxp entry '" + e.logical_path + "' has an invalid asset_type");
        }
        if (static_cast<std::uint8_t>(e.compression) >
            static_cast<std::uint8_t>(CompressionType::Lz4)) {
            return fail(".pxp entry '" + e.logical_path + "' has an invalid compression type");
        }
        if (e.compression == CompressionType::None && e.uncompressed_size != e.stored_size) {
            return fail(".pxp entry '" + e.logical_path +
                        "' is uncompressed but stored_size != uncompressed_size");
        }
        if (e.data_offset < tables_end) {
            return fail(".pxp entry '" + e.logical_path +
                        "' payload offset overlaps the archive tables");
        }
        if (e.data_offset > out.file_size ||
            static_cast<std::uint64_t>(e.stored_size) > out.file_size - e.data_offset) {
            return fail(".pxp entry '" + e.logical_path + "' payload exceeds file bounds");
        }
        if ((e.data_offset % kPxpPayloadAlign) != 0) {
            add_warning("entry '" + e.logical_path + "' payload offset is not 64-byte aligned");
        }
        max_payload_end = std::max(max_payload_end,
                                   e.data_offset + static_cast<std::uint64_t>(e.stored_size));

        out.stored_bytes += e.stored_size;
        out.uncompressed_bytes += e.uncompressed_size;
        if (e.compression == CompressionType::Lz4) {
            ++out.lz4_entry_count;
            out.lz4_stored_bytes += e.stored_size;
            out.lz4_uncompressed_bytes += e.uncompressed_size;
        }
        switch (e.asset_type) {
            case AssetType::TexPica:
                ++out.tex_count;
                out.tex_stored_bytes += e.stored_size;
                out.tex_uncompressed_bytes += e.uncompressed_size;
                break;
            case AssetType::AudAdpcm:
                ++out.aud_adpcm_count;
                out.aud_stored_bytes += e.stored_size;
                break;
            case AssetType::ScriptPatch:
                ++out.script_patch_count;
                out.script_stored_bytes += e.stored_size;
                if (e.compression == CompressionType::Lz4) {
                    ++out.raw_compressed_count;
                }
                break;
            case AssetType::Raw:
            default:
                ++out.raw_count;
                out.raw_stored_bytes += e.stored_size;
                if (e.compression == CompressionType::Lz4) {
                    ++out.raw_compressed_count;
                }
                break;
        }
    }

    // Verify non-empty payload byte ranges do not overlap each other.
    {
        struct Span {
            std::uint64_t begin;
            std::uint64_t end;
            std::size_t entry_idx;
        };
        std::vector<Span> spans;
        spans.reserve(entries.size());
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].stored_size > 0) {
                spans.push_back({entries[i].data_offset,
                                 entries[i].data_offset + entries[i].stored_size,
                                 i});
            }
        }
        std::sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) {
            if (a.begin != b.begin) return a.begin < b.begin;
            return a.end < b.end;
        });
        for (std::size_t i = 1; i < spans.size(); ++i) {
            if (spans[i].begin < spans[i - 1].end) {
                return fail(".pxp entry '" + entries[spans[i].entry_idx].logical_path +
                            "' payload overlaps entry '" +
                            entries[spans[i - 1].entry_idx].logical_path + "'");
            }
        }
    }

    if (out.file_size > max_payload_end) {
        add_warning("archive has " + std::to_string(out.file_size - max_payload_end) +
                    " trailing bytes beyond the last payload");
    }
    const bool has_patch_flag = (header.flags & kPxpFlagHasScriptPatches) != 0;
    if (has_patch_flag != (out.script_patch_count > 0)) {
        add_warning(std::string("header SCRIPT_PATCH flag is ") +
                    (has_patch_flag ? "set but no SCRIPT_PATCH entries exist"
                                    : "clear but SCRIPT_PATCH entries exist"));
    }
    out.fat32_limit_exceeded = (out.file_size >= kFat32MaxFileBytes);
    if (out.fat32_limit_exceeded) {
        add_warning("archive is " + std::to_string(out.file_size) +
                    " bytes, which reaches or exceeds the FAT32 4 GiB file-size limit (" +
                    std::to_string(kFat32MaxFileBytes) +
                    " bytes); it cannot be copied to an SD card");
    }

    if (verify_payloads) {
        std::ifstream ifs(pxp_path, std::ios::binary);
        if (!ifs) {
            return fail("failed to open .pxp archive: " + pxp_path);
        }
        for (const auto& e : entries) {
            std::vector<std::uint8_t> stored(e.stored_size);
            if (e.stored_size > 0) {
                ifs.clear();
                ifs.seekg(static_cast<std::streamoff>(e.data_offset), std::ios::beg);
                ifs.read(reinterpret_cast<char*>(stored.data()),
                         static_cast<std::streamsize>(e.stored_size));
                if (!ifs) {
                    return fail("failed to read payload for entry '" + e.logical_path + "'");
                }
            }
            std::vector<std::uint8_t> payload;
            if (e.compression == CompressionType::Lz4) {
                std::string lz4_err;
                if (!lz4_decompress_block(stored.data(), stored.size(), e.uncompressed_size,
                                          payload, &lz4_err)) {
                    return fail("entry '" + e.logical_path + "': LZ4 decompression failed (" +
                                lz4_err + ")");
                }
            } else {
                payload = std::move(stored);
            }
            if (payload.size() != static_cast<std::size_t>(e.uncompressed_size)) {
                return fail("entry '" + e.logical_path +
                            "' payload size does not match uncompressed_size");
            }

            if (e.asset_type == AssetType::TexPica) {
                pocketxp::pal::TexPicaHeader th{};
                std::string terr;
                if (!validate_tex_pica_payload(payload, e.asset_flags, e.logical_path, th, terr)) {
                    return fail(terr);
                }
                if (th.page_count > 1) {
                    ++out.tex_paginated_count;
                }
                out.tex_pages_total += th.page_count;
                switch (th.pixel_format) {
                    case pocketxp::pal::PixelFormat::ETC1: ++out.tex_etc1_count; break;
                    case pocketxp::pal::PixelFormat::ETC1A4: ++out.tex_etc1a4_count; break;
                    case pocketxp::pal::PixelFormat::RGBA5551: ++out.tex_rgba5551_count; break;
                    case pocketxp::pal::PixelFormat::RGBA4444: ++out.tex_rgba4444_count; break;
                    case pocketxp::pal::PixelFormat::RGBA8888: ++out.tex_rgba8888_count; break;
                }
            } else if (e.asset_type == AssetType::AudAdpcm) {
                std::string aerr;
                if (!validate_aud_adpcm_payload(payload, e.asset_flags, e.logical_path, aerr)) {
                    return fail(aerr);
                }
            }
        }
        out.payloads_verified = true;
    }

    out.warning_count = static_cast<std::uint64_t>(warnings.size());
    if (!warnings.empty()) {
        std::ostringstream ws;
        const std::size_t limit = std::min<std::size_t>(warnings.size(), 16);
        for (std::size_t i = 0; i < limit; ++i) {
            if (i > 0) ws << "\n";
            ws << "  warning: " << warnings[i];
        }
        if (warnings.size() > limit) {
            ws << "\n  ... and " << (warnings.size() - limit) << " more warnings";
        }
        out.warnings_summary = ws.str();
    }
    return true;
}

}  // namespace pxp_pack
