// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pocketxp::launcher {

// PocketXP main application TitleID matching packaging/3ds/pocketxp.rsf (UniqueId: 0x050C0).
inline constexpr std::uint64_t kPocketXpTitleId = 0x000400000050C000ULL;

// Optional binary/text header magic accepted inside APT deliver-arg buffers.
inline constexpr char kDeliverArgMagic[] = "PXPBOOT1";

struct BootHandoffResult {
    bool found = false;
    std::string game_path;
    std::string source;  // "apt_deliver_arg" or "next_boot_file"
    std::string error;
};

// Validates and normalizes a direct-boot target path from a forwarder or next_boot.txt.
// Rejects empty strings, control characters, path traversal (`..` segments), and oversized paths.
// When `require_sdmc_prefix` is true, paths must start with `sdmc:/`.
bool validate_handoff_game_path(std::string_view raw_path,
                                std::string& normalized_out,
                                bool require_sdmc_prefix = false,
                                std::string* error_out = nullptr);

// Parses an APT deliver-arg payload (either `PXPBOOT1\0<path>\0` or raw UTF-8 path bytes).
BootHandoffResult parse_deliver_arg_payload(const void* data,
                                            std::size_t size,
                                            bool require_sdmc_prefix = false);

// Reads a one-shot `next_boot.txt` handoff file and IMMEDIATELY deletes it before returning
// so subsequent manual launches always open the normal launcher (preventing boot loops).
// If `require_target_exists` is true, verifies the target file or directory exists on disk.
BootHandoffResult consume_next_boot_file(const std::string& next_boot_path,
                                         bool require_target_exists = true,
                                         bool require_sdmc_prefix = false);

}  // namespace pocketxp::launcher
