// SPDX-License-Identifier: MIT
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>

#include "pocketxp/version.hpp"
#include "pxp_writer.hpp"

namespace {

void print_usage(std::ostream& os) {
    os << "Usage:\n"
       << "  pxp-pack <input_dir_or_rgssad> -o <output.pxp> [--verify] [options]\n"
       << "  pxp-pack --inspect <archive.pxp> [--verify] [--list] [--report <json>] [options]\n\n"
       << "Options:\n"
       << "  -o, --output <path>        Output .pxp archive path (required for packing)\n"
       << "  --threads <N>              Worker threads (default: auto)\n"
       << "  --tex-format <fmt>         auto|rgba5551|rgba4444|rgba8888|etc1a4 (default: auto)\n"
       << "  --audio-mode <mode>        adpcm|hybrid|raw (default: hybrid)\n"
       << "  --audio-max-rate <Hz>      Downsample ADPCM audio above this rate (default: 0 = keep)\n"
       << "  --soundfont <path.sf2>     Offline MIDI SoundFont rendered via fluidsynth (optional)\n"
       << "  --compress-raw <codec>     lz4|none (default: lz4)\n"
       << "  --compress-tex <codec>     lz4|none (default: lz4)\n"
       << "  --rewrite-ruby18           Emit SCRIPT_PATCH overlays for Ruby 1.8 syntax\n"
       << "  --inspect <path>           Validate an existing .pxp archive and print a summary\n"
       << "  --verify                   Decompress and validate all payloads (works with packing or --inspect)\n"
       << "  --list                     With --inspect: print every archive entry with type and sizes\n"
       << "  --quiet, -q                Suppress informational stdout output\n"
       << "  --report <json>            Write pack or inspect summary report JSON to path\n"
       << "  -V, --version              Print pxp-pack version and exit\n"
       << "  -h, --help                 Show this help message\n";
}

bool parse_tex_format(std::string_view v, pxp_pack::TexFormatOption& out) {
    if (v == "auto") { out = pxp_pack::TexFormatOption::Auto; return true; }
    if (v == "rgba5551") { out = pxp_pack::TexFormatOption::Rgba5551; return true; }
    if (v == "rgba4444") { out = pxp_pack::TexFormatOption::Rgba4444; return true; }
    if (v == "rgba8888") { out = pxp_pack::TexFormatOption::Rgba8888; return true; }
    if (v == "etc1a4") { out = pxp_pack::TexFormatOption::Etc1a4; return true; }
    return false;
}

bool parse_audio_mode(std::string_view v, pxp_pack::AudioModeOption& out) {
    if (v == "adpcm") { out = pxp_pack::AudioModeOption::Adpcm; return true; }
    if (v == "raw") { out = pxp_pack::AudioModeOption::Raw; return true; }
    if (v == "hybrid") { out = pxp_pack::AudioModeOption::Hybrid; return true; }
    return false;
}

bool parse_compress_raw(std::string_view v, pxp_pack::CompressionType& out) {
    if (v == "lz4") { out = pxp_pack::CompressionType::Lz4; return true; }
    if (v == "none") { out = pxp_pack::CompressionType::None; return true; }
    return false;
}

bool parse_size_arg(const char* s, std::size_t& out) {
    if (s == nullptr || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    char* end = nullptr;
    const unsigned long long val = std::strtoull(s, &end, 10);
    if (end == s || *end != '\0') {
        return false;
    }
    out = static_cast<std::size_t>(val);
    return true;
}

bool parse_u32_arg(const char* s, std::uint32_t& out) {
    if (s == nullptr || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    char* end = nullptr;
    const unsigned long long val = std::strtoull(s, &end, 10);
    if (end == s || *end != '\0' || val > 0xFFFFFFFFULL) {
        return false;
    }
    out = static_cast<std::uint32_t>(val);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    pxp_pack::PackOptions opts;
    std::string inspect_path;
    bool verify = false;
    bool list_entries = false;
    bool quiet = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "-h" || arg == "--help") {
            print_usage(std::cout);
            return 0;
        }
        if (arg == "-V" || arg == "--version") {
            std::cout << "pxp-pack " << pocketxp::kVersionString << "\n";
            return 0;
        }
        if (arg == "-i" || arg == "--input") {
            if (i + 1 >= argc) {
                std::cerr << "error: missing value for " << arg << "\n";
                return 2;
            }
            opts.input_path = argv[++i];
        } else if (arg == "-o" || arg == "--output") {
            if (i + 1 >= argc) {
                std::cerr << "error: missing value for " << arg << "\n";
                return 2;
            }
            opts.output_path = argv[++i];
        } else if (arg == "--threads") {
            if (i + 1 >= argc || !parse_size_arg(argv[++i], opts.threads)) {
                std::cerr << "error: invalid value for --threads\n";
                return 2;
            }
        } else if (arg == "--tex-format") {
            if (i + 1 >= argc || !parse_tex_format(argv[++i], opts.tex_format)) {
                std::cerr << "error: invalid value for --tex-format\n";
                return 2;
            }
        } else if (arg == "--audio-mode") {
            if (i + 1 >= argc || !parse_audio_mode(argv[++i], opts.audio_mode)) {
                std::cerr << "error: invalid value for --audio-mode\n";
                return 2;
            }
        } else if (arg == "--audio-max-rate") {
            if (i + 1 >= argc || !parse_u32_arg(argv[++i], opts.audio_max_rate)) {
                std::cerr << "error: invalid value for --audio-max-rate\n";
                return 2;
            }
        } else if (arg == "--soundfont") {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                std::cerr << "error: missing value for --soundfont\n";
                return 2;
            }
            opts.soundfont_path = argv[++i];
        } else if (arg == "--compress-raw") {
            if (i + 1 >= argc || !parse_compress_raw(argv[++i], opts.compress_raw)) {
                std::cerr << "error: invalid value for --compress-raw\n";
                return 2;
            }
        } else if (arg == "--compress-tex") {
            if (i + 1 >= argc || !parse_compress_raw(argv[++i], opts.compress_tex)) {
                std::cerr << "error: invalid value for --compress-tex\n";
                return 2;
            }
        } else if (arg == "--rewrite-ruby18") {
            opts.rewrite_ruby18 = true;
        } else if (arg == "--inspect") {
            if (i + 1 >= argc) {
                std::cerr << "error: missing value for --inspect\n";
                return 2;
            }
            inspect_path = argv[++i];
        } else if (arg == "--verify") {
            verify = true;
        } else if (arg == "--list") {
            list_entries = true;
        } else if (arg == "--quiet" || arg == "-q") {
            quiet = true;
        } else if (arg == "--report") {
            if (i + 1 >= argc) {
                std::cerr << "error: missing value for --report\n";
                return 2;
            }
            opts.report_json_path = argv[++i];
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "error: unknown option: " << arg << "\n";
            print_usage(std::cerr);
            return 2;
        } else if (opts.input_path.empty()) {
            opts.input_path = std::string(arg);
        } else {
            std::cerr << "error: unexpected positional argument: " << arg << "\n";
            return 2;
        }
    }

    if (!inspect_path.empty()) {
        if (!opts.input_path.empty() || !opts.output_path.empty()) {
            std::cerr << "error: --inspect cannot be combined with packing input/output\n";
            return 2;
        }
        pxp_pack::InspectReport report;
        std::string error;
        if (!pxp_pack::inspect_pxp_archive(inspect_path, report, verify, &error)) {
            std::cerr << "pxp-pack inspect failed: " << error << "\n";
            return 1;
        }
        if (!quiet) {
            std::cout << pxp_pack::format_inspect_summary(inspect_path, report);
            if (list_entries) {
                std::cout << pxp_pack::format_inspect_entry_list(report);
            }
        }
        if (!opts.report_json_path.empty()) {
            const std::filesystem::path rep_path(opts.report_json_path);
            std::error_code ec;
            if (rep_path.has_parent_path()) {
                std::filesystem::create_directories(rep_path.parent_path(), ec);
            }
            std::ofstream rofs(rep_path, std::ios::binary | std::ios::trunc);
            if (!rofs) {
                std::cerr << "error: failed to write inspect JSON report: "
                          << opts.report_json_path << "\n";
                return 1;
            }
            const std::string json =
                pxp_pack::format_inspect_report_json(inspect_path, report);
            rofs.write(json.data(), static_cast<std::streamsize>(json.size()));
            if (!rofs) {
                std::cerr << "error: failed to write inspect JSON report: "
                          << opts.report_json_path << "\n";
                return 1;
            }
        }
        return 0;
    }

    if (list_entries) {
        std::cerr << "error: --list requires --inspect\n";
        return 2;
    }

    if (opts.input_path.empty() || opts.output_path.empty()) {
        print_usage(std::cerr);
        return 2;
    }

    if (!opts.soundfont_path.empty()) {
        std::error_code sf_ec;
        if (!std::filesystem::is_regular_file(std::filesystem::path(opts.soundfont_path), sf_ec)) {
            std::cerr << "error: --soundfont file not found: " << opts.soundfont_path << "\n";
            return 2;
        }
    }

    pxp_pack::PackStats stats;
    std::string error;
    if (!pxp_pack::pack_to_pxp(opts, stats, &error)) {
        std::cerr << "pxp-pack failed: " << error << "\n";
        return 1;
    }

    pxp_pack::InspectReport verify_report;
    if (verify) {
        std::string verify_err;
        if (!pxp_pack::inspect_pxp_archive(opts.output_path, verify_report, true, &verify_err)) {
            std::cerr << "pxp-pack post-pack verify failed: " << verify_err << "\n";
            return 1;
        }
    }

    if (!quiet) {
        const double in_mb = static_cast<double>(stats.input_bytes) / (1024.0 * 1024.0);
        const double out_mb = static_cast<double>(stats.output_bytes) / (1024.0 * 1024.0);
        std::cout << std::fixed << std::setprecision(2)
                  << "pxp-pack complete in " << stats.elapsed_ms << " ms\n"
                  << "  input:    " << stats.files_packed << " packed, "
                  << stats.files_skipped_junk << " skipped (" << in_mb << " MB)\n"
                  << "  output:   " << opts.output_path << " (" << out_mb << " MB)\n"
                  << "  textures: " << stats.tex_count << " (" << stats.tex_pages_total
                  << " pages, " << stats.tex_paginated_count << " paginated, "
                  << stats.tex_compressed_count << " LZ4)"
                  << " [ETC1=" << stats.tex_etc1_count
                  << " ETC1A4=" << stats.tex_etc1a4_count
                  << " RGBA5551=" << stats.tex_rgba5551_count
                  << " RGBA4444=" << stats.tex_rgba4444_count
                  << " RGBA8888=" << stats.tex_rgba8888_count << "]\n"
                  << "            " << stats.tex_output_bytes << " stored / "
                  << stats.tex_uncompressed_bytes << " uncompressed bytes\n"
                  << "  audio:    " << stats.aud_adpcm_count << " ADPCM ("
                  << stats.aud_output_bytes << " bytes), " << stats.aud_raw_fallback_count
                  << " raw fallback\n";
        if (stats.aud_midi_rendered_count > 0) {
            std::cout << "  midi:     " << stats.aud_midi_rendered_count
                      << " MIDI rendered to AUD_ADPCM via SoundFont\n";
        }
        std::cout << "  raw:      " << stats.raw_count << " (" << stats.raw_compressed_count
                  << " LZ4, " << stats.raw_output_bytes << " bytes)"
                  << " | script patches: " << stats.script_patch_count << "\n";
        if (verify) {
            std::cout << "  verified: yes (" << verify_report.header.entry_count
                      << " entries, LZ4/TEX_PICA/AUD_ADPCM payloads validated)\n";
        }
        std::cout << "  warnings: " << stats.warning_count << "\n";
        if (!stats.warnings_summary.empty()) {
            std::cout << stats.warnings_summary << "\n";
        }
    }
    if (stats.output_bytes >= pxp_pack::kFat32MaxFileBytes) {
        std::cerr << "warning: output archive " << stats.output_bytes
                  << " bytes reaches or exceeds the FAT32 4 GiB limit ("
                  << pxp_pack::kFat32MaxFileBytes << " bytes); it cannot be copied to an SD card\n";
    }
    return 0;
}
