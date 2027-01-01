// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pxp_pack {

struct RgssadEntry {
    std::string raw_path;
    std::vector<std::uint8_t> data;
};

// Clean-room MIT reader for legacy RGSSAD v1 (RGSS1/RGSS2) and v3 (RGSS3) archives.
bool read_rgssad_archive(const std::string& path,
                         std::vector<RgssadEntry>& out_entries,
                         std::string* out_error = nullptr);

bool is_rgssad_file(const std::string& path) noexcept;

}  // namespace pxp_pack
