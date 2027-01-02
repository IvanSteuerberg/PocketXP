// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pocketxp::net {

constexpr const char* kDefaultGitHubOwner = "IvanSteuerberg";
constexpr const char* kDefaultGitHubRepo = "PocketXP";
constexpr const char* kDefaultLatestReleaseApiUrl =
    "https://api.github.com/repos/IvanSteuerberg/PocketXP/releases/latest";

struct SemVer {
    int major = 0;
    int minor = 0;
    int patch = 0;
    std::string prerelease;
};

struct ReleaseAsset {
    std::string name;
    std::string download_url;
    std::uint64_t size_bytes = 0;
};

struct ReleaseInfo {
    std::string tag_name;
    std::string html_url;
    std::string body;
    bool prerelease = false;
    std::vector<ReleaseAsset> assets;
};

struct UpdateCheckResult {
    bool ok = false;
    bool update_available = false;
    ReleaseInfo latest{};
    std::string error_message;
};

// Transport callback for fetching HTTPS text/binary payloads (e.g. libcurl + mbedtls TLS 1.2+ on 3DS,
// or deterministic mock transport in host unit tests).
using HttpGetFn = std::function<bool(const std::string& url,
                                     std::vector<std::uint8_t>& out_body,
                                     std::string* out_error)>;

// Parses semantic versions like "v0.1.0", "0.2.3", or "v1.0.0-rc.1".
bool parse_semver(std::string_view text, SemVer& out) noexcept;

// Returns < 0 if a < b, 0 if a == b, > 0 if a > b (SemVer 2.0 precedence).
int compare_semver(const SemVer& a, const SemVer& b) noexcept;

// Convenience helper: true when both parse cleanly and candidate > current.
bool is_newer_version(std::string_view current, std::string_view candidate) noexcept;

// Parses a GitHub REST `/releases/latest` JSON payload into ReleaseInfo.
bool parse_github_latest_release_json(std::string_view json_text,
                                      ReleaseInfo& out,
                                      std::string* out_error = nullptr);

// Finds an asset by exact name first, or falling back to a case-insensitive suffix (e.g. ".3dsx").
const ReleaseAsset* find_release_asset(const ReleaseInfo& info,
                                       std::string_view exact_or_suffix) noexcept;

// Pure clean-room FIPS 180-4 SHA-256 hex digest (lowercase 64 hex chars).
std::string sha256_hex(const std::uint8_t* data, std::size_t size);
std::string sha256_hex(std::string_view text);
bool sha256_file_hex(const std::string& path,
                     std::string& out_hex,
                     std::string* out_error = nullptr);

// Extracts the expected 64-char hex digest for `filename` from a `sha256sum` formatted manifest.
bool parse_sha256sums_entry(std::string_view sums_text,
                            std::string_view filename,
                            std::string& out_hex);

// Verifies a file on disk matches `expected_hex` (case-insensitive 64-char hex SHA-256).
bool verify_file_sha256(const std::string& path,
                        std::string_view expected_hex,
                        std::string* out_error = nullptr);

// Validates `.3dsx` magic ("3DSX"), optional SHA-256 digest, stages to `<target>.new`
// with fflush/fsync, backs up the live binary to `<target>.prev`, and swaps atomically
// (rolling back cleanly on FAT32/rename errors).
bool stage_and_swap_3dsx(const std::string& target_3dsx_path,
                         const std::uint8_t* new_bytes,
                         std::size_t new_size,
                         std::string_view expected_sha256_hex = {},
                         std::string* out_error = nullptr);

// Checks GitHub Releases via the provided HTTPS transport and reports whether a newer
// stable release is available compared to `current_version`.
UpdateCheckResult check_github_release_update(std::string_view current_version,
                                              const HttpGetFn& http_get,
                                              const std::string& api_url = kDefaultLatestReleaseApiUrl);

}  // namespace pocketxp::net
