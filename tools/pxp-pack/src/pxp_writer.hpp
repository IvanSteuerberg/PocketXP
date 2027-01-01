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

}  // namespace pxp_pack
