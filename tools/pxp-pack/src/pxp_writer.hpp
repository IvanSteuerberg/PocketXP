// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common.hpp"

namespace pxp_pack {

struct PxpHeaderInfo {
    std::uint16_t version_major = 0;
    std::uint16_t version_minor = 0;
    std::uint32_t flags = 0;
    std::uint32_t entry_count = 0;
    std::uint64_t index_offset = 0;
    std::uint64_t strings_offset = 0;
    std::uint64_t strings_size = 0;
};

struct PxpIndexEntryInfo {
    std::uint64_t path_hash = 0;
    std::uint64_t data_offset = 0;
    std::uint32_t stored_size = 0;
    std::uint32_t uncompressed_size = 0;
    std::uint32_t name_offset = 0;
    AssetType asset_type = AssetType::Raw;
    CompressionType compression = CompressionType::None;
    std::uint16_t asset_flags = 0;
    std::string logical_path;
};

// Packs an input project directory or legacy RGSSAD v1/v2/v3 archive into a
// deterministic .pxp v1 container using a multi-threaded worker pool.
bool pack_to_pxp(const PackOptions& options, PackStats& out_stats, std::string* out_error = nullptr);

// Reads and validates a .pxp v1 header, sorted index table, and string table.
bool read_pxp_directory(const std::string& pxp_path,
                        PxpHeaderInfo& out_header,
                        std::vector<PxpIndexEntryInfo>& out_entries,
                        std::string* out_error = nullptr);

// Reads and optionally LZ4-decompresses a single entry's payload bytes.
bool read_pxp_entry_payload(const std::string& pxp_path,
                            const PxpIndexEntryInfo& entry,
                            std::vector<std::uint8_t>& out_payload,
                            std::string* out_error = nullptr);

// Formats a PackStats summary as deterministic JSON.
std::string format_pack_report_json(const PackOptions& options, const PackStats& stats);

// Result of validating and summarizing an existing .pxp v1 archive.
struct InspectReport {
    PxpHeaderInfo header{};
    std::vector<PxpIndexEntryInfo> entries;
    std::uint64_t file_size = 0;

    std::uint64_t raw_count = 0;
    std::uint64_t raw_compressed_count = 0;
    std::uint64_t tex_count = 0;
    std::uint64_t tex_paginated_count = 0;
    std::uint64_t tex_pages_total = 0;
    std::uint64_t tex_etc1_count = 0;
    std::uint64_t tex_etc1a4_count = 0;
    std::uint64_t tex_rgba5551_count = 0;
    std::uint64_t tex_rgba4444_count = 0;
    std::uint64_t tex_rgba8888_count = 0;
    std::uint64_t aud_adpcm_count = 0;
    std::uint64_t script_patch_count = 0;

    std::uint64_t lz4_entry_count = 0;
    std::uint64_t stored_bytes = 0;
    std::uint64_t uncompressed_bytes = 0;
    std::uint64_t lz4_stored_bytes = 0;
    std::uint64_t lz4_uncompressed_bytes = 0;
    std::uint64_t raw_stored_bytes = 0;
    std::uint64_t tex_stored_bytes = 0;
    std::uint64_t tex_uncompressed_bytes = 0;
    std::uint64_t aud_stored_bytes = 0;
    std::uint64_t script_stored_bytes = 0;

    bool payloads_verified = false;
    bool fat32_limit_exceeded = false;
    std::uint64_t warning_count = 0;
    std::string warnings_summary;
};

// Validates a .pxp v1 archive (header, sorted TOC, path hashes, payload bounds)
// and, when verify_payloads is true, decompresses every LZ4 payload and validates
// TEX_PICA and AUD_ADPCM payload headers and sizes.
bool inspect_pxp_archive(const std::string& pxp_path,
                         InspectReport& out,
                         bool verify_payloads,
                         std::string* out_error = nullptr);

// Formats a human-readable inspection summary for terminal output.
std::string format_inspect_summary(const std::string& pxp_path, const InspectReport& report);

// Formats a deterministic per-entry listing table for --inspect --list.
std::string format_inspect_entry_list(const InspectReport& report);

// Formats an InspectReport as deterministic JSON.
std::string format_inspect_report_json(const std::string& pxp_path, const InspectReport& report);

}  // namespace pxp_pack
