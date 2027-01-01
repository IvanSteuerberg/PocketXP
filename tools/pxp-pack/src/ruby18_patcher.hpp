// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string>

namespace pxp_pack {

struct Ruby18PatchResult {
    std::string source;
    std::uint32_t rewrite_count = 0;
};

// Conservative, string/comment-aware Ruby 1.8 -> Ruby 3.x compatibility pass.
// Only applies safe unambiguous transformations (File.exists? -> File.exist?,
// Dir.exists? -> Dir.exist?, and colon-form `when expr:` -> `when expr then`).
Ruby18PatchResult rewrite_ruby18_source(const std::string& input);

}  // namespace pxp_pack
