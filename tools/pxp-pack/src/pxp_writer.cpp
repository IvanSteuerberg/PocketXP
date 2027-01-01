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
#include "rgssad_reader.hpp"
#include "ruby18_patcher.hpp"
#include "tex_packer.hpp"

namespace pxp_pack {
namespace {

namespace fs = std::filesystem;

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
        AudioModeOption effective_mode = opts.audio_mode;
        if (effective_mode == AudioModeOption::Hybrid) {
            effective_mode = hybrid_preserve_raw_audio(item.norm_path, item.ext, raw_size)
                                 ? AudioModeOption::Raw
                                 : AudioModeOption::Adpcm;
        }
        AudioPackResult apr;
        std::string aud_err;
        if (pack_audio_asset(raw_ptr, raw_size, item.ext, effective_mode, apr, &aud_err,
                             opts.audio_max_rate)) {
            if (apr.converted_to_adpcm) {
                res.asset_type = AssetType::AudAdpcm;
                res.preferred_key = strip_extension(item.norm_path);
                res.compression = CompressionType::None;
                res.asset_flags = apr.asset_flags;
                res.uncompressed_size = static_cast<std::uint32_t>(apr.payload.size());
                res.stored_payload = std::move(apr.payload);
                res.aud_converted = true;
                res.ok = true;
                return res;
            }
            res.aud_raw_fallback = (effective_mode == AudioModeOption::Adpcm);
            if (!apr.warning.empty()) {
                res.warning = item.norm_path + ": " + apr.warning;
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
            if (is_desktop_junk_path(norm)) {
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
            if (is_desktop_junk_path(norm)) {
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
            results[idx] = process_item(items[idx], options);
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

}  // namespace pxp_pack
