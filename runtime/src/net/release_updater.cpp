// SPDX-License-Identifier: MIT
#include "pocketxp/net/release_updater.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#if (defined(__unix__) || defined(__APPLE__)) && !defined(__3DS__)
#include <unistd.h>
#endif

#if defined(__3DS__)
#include <3ds.h>
#if defined(POCKETXP_ENABLE_3DS_CURL) && POCKETXP_ENABLE_3DS_CURL
#include <curl/curl.h>
#endif
#endif

#include "pocketxp/config/mkxp_config.hpp"

namespace pocketxp::net {
namespace {

std::string lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

bool parse_nonneg_int(std::string_view s, int& out) noexcept {
    if (s.empty()) return false;
    std::uint64_t val = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        val = val * 10ULL + static_cast<std::uint64_t>(c - '0');
        if (val > 99999999ULL) return false;
    }
    out = static_cast<int>(val);
    return true;
}

std::vector<std::string_view> split_dots(std::string_view s) {
    std::vector<std::string_view> parts;
    std::size_t pos = 0;
    while (pos <= s.size()) {
        const std::size_t dot = s.find('.', pos);
        if (dot == std::string_view::npos) {
            parts.push_back(s.substr(pos));
            break;
        }
        parts.push_back(s.substr(pos, dot - pos));
        pos = dot + 1;
    }
    return parts;
}

// ============================================================================
// Pure clean-room FIPS 180-4 SHA-256 implementation
// ============================================================================

constexpr std::array<std::uint32_t, 64> kSha256K = {{
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
}};

inline std::uint32_t rotr32(std::uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32U - n));
}

class Sha256Context {
public:
    void update(const std::uint8_t* data, std::size_t len) noexcept {
        if (!data || len == 0) return;
        total_bits_ += static_cast<std::uint64_t>(len) * 8ULL;
        std::size_t idx = 0;
        if (buf_len_ > 0) {
            const std::size_t take = std::min<std::size_t>(64U - buf_len_, len);
            std::memcpy(buf_.data() + buf_len_, data, take);
            buf_len_ += take;
            idx += take;
            if (buf_len_ == 64U) {
                compress(buf_.data());
                buf_len_ = 0;
            }
        }
        while (idx + 64U <= len) {
            compress(data + idx);
            idx += 64U;
        }
        if (idx < len) {
            buf_len_ = len - idx;
            std::memcpy(buf_.data(), data + idx, buf_len_);
        }
    }

    std::string finalize_hex() {
        buf_[buf_len_++] = 0x80U;
        if (buf_len_ > 56U) {
            std::memset(buf_.data() + buf_len_, 0, 64U - buf_len_);
            compress(buf_.data());
            buf_len_ = 0;
        }
        std::memset(buf_.data() + buf_len_, 0, 56U - buf_len_);
        for (int i = 0; i < 8; ++i) {
            buf_[56 + i] = static_cast<std::uint8_t>((total_bits_ >> ((7 - i) * 8)) & 0xFFU);
        }
        compress(buf_.data());

        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (std::uint32_t word : state_) {
            for (int shift = 28; shift >= 0; shift -= 4) {
                out.push_back(kHex[(word >> shift) & 0xFU]);
            }
        }
        return out;
    }

private:
    void compress(const std::uint8_t block[64]) noexcept {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4 + 0]) << 24U) |
                   (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16U) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8U) |
                   static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + S1 + ch + kSha256K[i] + w[i];
            const std::uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = S0 + maj;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_ = {{
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    }};
    std::array<std::uint8_t, 64> buf_{};
    std::size_t buf_len_ = 0;
    std::uint64_t total_bits_ = 0;
};

bool file_exists_regular(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    return ifs.good();
}

bool rename_replacing(const std::string& src, const std::string& dst) noexcept {
    if (std::rename(src.c_str(), dst.c_str()) == 0) {
        return true;
    }
    // FAT32 / newlib on 3DS can reject rename() when destination already exists.
    std::remove(dst.c_str());
    return std::rename(src.c_str(), dst.c_str()) == 0;
}

bool is_hex64(std::string_view s) noexcept {
    if (s.size() != 64U) return false;
    for (char c : s) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!std::isxdigit(uc)) return false;
    }
    return true;
}

}  // namespace

bool parse_semver(std::string_view text, SemVer& out) noexcept {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) {
        text.remove_prefix(1);
    }
    if (text.empty()) return false;

    // Strip optional build metadata (+...).
    const std::size_t plus = text.find('+');
    if (plus != std::string_view::npos) {
        text = text.substr(0, plus);
    }

    std::string_view core = text;
    std::string_view pre;
    const std::size_t dash = text.find('-');
    if (dash != std::string_view::npos) {
        core = text.substr(0, dash);
        pre = text.substr(dash + 1);
        if (pre.empty()) return false;
    }

    const auto parts = split_dots(core);
    if (parts.size() < 2 || parts.size() > 3) {
        return false;
    }
    SemVer parsed{};
    if (!parse_nonneg_int(parts[0], parsed.major) ||
        !parse_nonneg_int(parts[1], parsed.minor)) {
        return false;
    }
    if (parts.size() == 3) {
        if (!parse_nonneg_int(parts[2], parsed.patch)) {
            return false;
        }
    }
    parsed.prerelease.assign(pre.data(), pre.size());
    out = std::move(parsed);
    return true;
}

int compare_semver(const SemVer& a, const SemVer& b) noexcept {
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;

    const bool a_pre = !a.prerelease.empty();
    const bool b_pre = !b.prerelease.empty();
    if (!a_pre && !b_pre) return 0;
    if (a_pre && !b_pre) return -1;  // 0.1.0-rc.1 < 0.1.0
    if (!a_pre && b_pre) return 1;

    const auto pa = split_dots(a.prerelease);
    const auto pb = split_dots(b.prerelease);
    const std::size_t n = std::min(pa.size(), pb.size());
    for (std::size_t i = 0; i < n; ++i) {
        if (pa[i] == pb[i]) continue;
        int ia = 0;
        int ib = 0;
        const bool na = parse_nonneg_int(pa[i], ia);
        const bool nb = parse_nonneg_int(pb[i], ib);
        if (na && nb) {
            return (ia < ib) ? -1 : 1;
        }
        if (na != nb) {
            return na ? -1 : 1;  // SemVer 2.0: numeric identifiers have lower precedence.
        }
        return (pa[i] < pb[i]) ? -1 : 1;
    }
    if (pa.size() != pb.size()) {
        return (pa.size() < pb.size()) ? -1 : 1;
    }
    return 0;
}

bool is_newer_version(std::string_view current, std::string_view candidate) noexcept {
    SemVer cur{};
    SemVer cand{};
    if (!parse_semver(current, cur) || !parse_semver(candidate, cand)) {
        return false;
    }
    return compare_semver(cand, cur) > 0;
}

bool parse_github_latest_release_json(std::string_view json_text,
                                      ReleaseInfo& out,
                                      std::string* out_error) {
    config::JsonValue root;
    std::string parse_err;
    if (!config::parse_json(json_text, root, &parse_err) || !root.is_object()) {
        if (out_error) {
            *out_error = parse_err.empty() ? "GitHub release payload is not a JSON object" : parse_err;
        }
        return false;
    }

    auto find_str = [&](const std::map<std::string, config::JsonValue>& obj,
                        const char* key) -> std::string {
        const auto it = obj.find(key);
        if (it != obj.end() && it->second.is_string()) {
            return it->second.string_value;
        }
        return {};
    };

    ReleaseInfo parsed;
    parsed.tag_name = find_str(root.object_value, "tag_name");
    if (parsed.tag_name.empty()) {
        if (out_error) *out_error = "GitHub release JSON missing required tag_name";
        return false;
    }
    parsed.html_url = find_str(root.object_value, "html_url");
    parsed.body = find_str(root.object_value, "body");

    if (const auto it = root.object_value.find("prerelease");
        it != root.object_value.end() && it->second.is_bool()) {
        parsed.prerelease = it->second.bool_value;
    }

    if (const auto it = root.object_value.find("assets");
        it != root.object_value.end() && it->second.is_array()) {
        for (const auto& elem : it->second.array_value) {
            if (!elem.is_object()) continue;
            ReleaseAsset asset;
            asset.name = find_str(elem.object_value, "name");
            asset.download_url = find_str(elem.object_value, "browser_download_url");
            if (const auto sz_it = elem.object_value.find("size");
                sz_it != elem.object_value.end() && sz_it->second.is_number() &&
                sz_it->second.number_value >= 0.0) {
                asset.size_bytes = static_cast<std::uint64_t>(sz_it->second.number_value);
            }
            if (!asset.name.empty() && !asset.download_url.empty()) {
                parsed.assets.push_back(std::move(asset));
            }
        }
    }

    out = std::move(parsed);
    return true;
}

const ReleaseAsset* find_release_asset(const ReleaseInfo& info,
                                       std::string_view exact_or_suffix) noexcept {
    if (exact_or_suffix.empty()) return nullptr;
    const std::string needle = lower_ascii(exact_or_suffix);
    for (const auto& asset : info.assets) {
        if (lower_ascii(asset.name) == needle) {
            return &asset;
        }
    }
    for (const auto& asset : info.assets) {
        const std::string low = lower_ascii(asset.name);
        if (low.size() >= needle.size() &&
            low.compare(low.size() - needle.size(), needle.size(), needle) == 0) {
            return &asset;
        }
    }
    return nullptr;
}

std::string sha256_hex(const std::uint8_t* data, std::size_t size) {
    Sha256Context ctx;
    ctx.update(data, size);
    return ctx.finalize_hex();
}

std::string sha256_hex(std::string_view text) {
    return sha256_hex(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

bool sha256_file_hex(const std::string& path,
                     std::string& out_hex,
                     std::string* out_error) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        if (out_error) *out_error = "Failed to open file for SHA-256: " + path;
        return false;
    }
    Sha256Context ctx;
    std::array<std::uint8_t, 16384> buf{};
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const std::streamsize n = ifs.gcount();
        if (n > 0) {
            ctx.update(buf.data(), static_cast<std::size_t>(n));
        }
    }
    if (!ifs.eof()) {
        if (out_error) *out_error = "I/O read error while hashing file: " + path;
        return false;
    }
    out_hex = ctx.finalize_hex();
    return true;
}

bool parse_sha256sums_entry(std::string_view sums_text,
                            std::string_view filename,
                            std::string& out_hex) {
    if (filename.empty()) return false;
    const std::string target_low = lower_ascii(filename);
    std::size_t pos = 0;
    while (pos < sums_text.size()) {
        std::size_t eol = sums_text.find('\n', pos);
        if (eol == std::string_view::npos) eol = sums_text.size();
        std::string_view line = sums_text.substr(pos, eol - pos);
        pos = (eol < sums_text.size()) ? (eol + 1) : sums_text.size();

        while (!line.empty() && (line.back() == '\r' || std::isspace(static_cast<unsigned char>(line.back())))) {
            line.remove_suffix(1);
        }
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front()))) {
            line.remove_prefix(1);
        }
        if (line.size() < 66 || line.front() == '#') continue;

        const std::string_view digest = line.substr(0, 64);
        if (!is_hex64(digest)) continue;
        std::string_view rest = line.substr(64);
        while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t' || rest.front() == '*')) {
            rest.remove_prefix(1);
        }
        // Strip leading "./" or directory prefix when comparing basenames.
        const std::size_t slash = rest.find_last_of("/\\");
        const std::string_view base = (slash == std::string_view::npos) ? rest : rest.substr(slash + 1);
        if (lower_ascii(rest) == target_low || lower_ascii(base) == target_low) {
            out_hex = lower_ascii(digest);
            return true;
        }
    }
    return false;
}

bool verify_file_sha256(const std::string& path,
                        std::string_view expected_hex,
                        std::string* out_error) {
    if (!is_hex64(expected_hex)) {
        if (out_error) *out_error = "Invalid expected SHA-256 hex digest";
        return false;
    }
    std::string actual;
    if (!sha256_file_hex(path, actual, out_error)) {
        return false;
    }
    if (actual != lower_ascii(expected_hex)) {
        if (out_error) {
            *out_error = "SHA-256 mismatch: expected " + lower_ascii(expected_hex) + ", got " + actual;
        }
        return false;
    }
    return true;
}

bool stage_and_swap_3dsx(const std::string& target_3dsx_path,
                         const std::uint8_t* new_bytes,
                         std::size_t new_size,
                         std::string_view expected_sha256_hex,
                         std::string* out_error) {
    if (target_3dsx_path.empty() || !new_bytes || new_size < 4U) {
        if (out_error) *out_error = "Invalid .3dsx update payload or target path";
        return false;
    }
    // Validate 3DSX container magic header ("3DSX").
    if (new_bytes[0] != '3' || new_bytes[1] != 'D' || new_bytes[2] != 'S' || new_bytes[3] != 'X') {
        if (out_error) *out_error = "Downloaded payload is not a valid 3DSX binary (bad magic)";
        return false;
    }
    if (!expected_sha256_hex.empty()) {
        if (!is_hex64(expected_sha256_hex)) {
            if (out_error) *out_error = "Invalid expected SHA-256 digest";
            return false;
        }
        const std::string actual = sha256_hex(new_bytes, new_size);
        if (actual != lower_ascii(expected_sha256_hex)) {
            if (out_error) {
                *out_error = "SHA-256 verification failed for .3dsx update (expected " +
                             lower_ascii(expected_sha256_hex) + ", got " + actual + ")";
            }
            return false;
        }
    }

    const std::string staged_path = target_3dsx_path + ".new";
    const std::string backup_path = target_3dsx_path + ".prev";

    std::FILE* fp = std::fopen(staged_path.c_str(), "wb");
    if (!fp) {
        if (out_error) *out_error = "Failed to open staging file: " + staged_path;
        return false;
    }
    const std::size_t written = std::fwrite(new_bytes, 1, new_size, fp);
    const bool flush_ok = (std::fflush(fp) == 0);
#if (defined(__unix__) || defined(__APPLE__)) && !defined(__3DS__)
    const int fd = fileno(fp);
    if (fd >= 0) {
        (void)::fsync(fd);
    }
#endif
    const bool close_ok = (std::fclose(fp) == 0);
    if (written != new_size || !flush_ok || !close_ok) {
        std::remove(staged_path.c_str());
        if (out_error) *out_error = "Failed to write/flush staged .3dsx binary";
        return false;
    }

    const bool had_existing = file_exists_regular(target_3dsx_path);
    if (had_existing) {
        if (!rename_replacing(target_3dsx_path, backup_path)) {
            std::remove(staged_path.c_str());
            if (out_error) *out_error = "Failed to back up existing .3dsx before swap";
            return false;
        }
    }

    if (!rename_replacing(staged_path, target_3dsx_path)) {
        std::remove(staged_path.c_str());
        if (had_existing) {
            (void)rename_replacing(backup_path, target_3dsx_path);
        }
        if (out_error) *out_error = "Failed to atomically swap staged .3dsx into place";
        return false;
    }

    if (had_existing) {
        std::remove(backup_path.c_str());
    }
    return true;
}

UpdateCheckResult check_github_release_update(std::string_view current_version,
                                              const HttpGetFn& http_get,
                                              const std::string& api_url) {
    UpdateCheckResult res;
    if (!http_get) {
        res.error_message = "No HTTPS transport configured";
        return res;
    }
    std::vector<std::uint8_t> body;
    std::string http_err;
    if (!http_get(api_url, body, &http_err)) {
        res.error_message = http_err.empty() ? "HTTP GET failed for GitHub Releases API" : http_err;
        return res;
    }
    const std::string_view json_view(reinterpret_cast<const char*>(body.data()), body.size());
    std::string parse_err;
    if (!parse_github_latest_release_json(json_view, res.latest, &parse_err)) {
        res.error_message = parse_err;
        return res;
    }
    res.ok = true;
    res.update_available = !res.latest.prerelease &&
                           is_newer_version(current_version, res.latest.tag_name);
    return res;
}

UpdateInstallResult download_and_install_3dsx_update(
    const ReleaseInfo& release,
    const std::string& target_3dsx_path,
    const HttpGetFn& http_get,
    bool require_sha256sums,
    const UpdateProgressFn& on_progress) {
    UpdateInstallResult result;
    result.installed_tag = release.tag_name;

    if (!http_get) {
        result.error_message = "No HTTPS transport configured";
        return result;
    }
    if (target_3dsx_path.empty()) {
        result.error_message = "Target .3dsx path is empty";
        return result;
    }

    const ReleaseAsset* asset_3dsx = find_release_asset(release, "pocketxp.3dsx");
    if (!asset_3dsx) {
        asset_3dsx = find_release_asset(release, ".3dsx");
    }
    if (!asset_3dsx || asset_3dsx->download_url.empty()) {
        result.error_message = "Release does not contain a .3dsx download asset";
        return result;
    }
    result.asset_name = asset_3dsx->name;

    std::string expected_sha;
    const ReleaseAsset* sums_asset = find_release_asset(release, "SHA256SUMS.txt");
    if (sums_asset && !sums_asset->download_url.empty()) {
        if (on_progress) on_progress("Downloading SHA256SUMS.txt...");
        std::vector<std::uint8_t> sums_bytes;
        std::string err;
        if (!http_get(sums_asset->download_url, sums_bytes, &err)) {
            if (require_sha256sums) {
                result.error_message = err.empty() ? "Failed to download SHA256SUMS.txt" : err;
                return result;
            }
        } else {
            const std::string_view sums_view(
                reinterpret_cast<const char*>(sums_bytes.data()), sums_bytes.size());
            if (!parse_sha256sums_entry(sums_view, asset_3dsx->name, expected_sha)) {
                if (require_sha256sums) {
                    result.error_message =
                        "SHA256SUMS.txt does not contain a digest for " + asset_3dsx->name;
                    return result;
                }
            } else {
                result.expected_sha256 = expected_sha;
            }
        }
    } else if (require_sha256sums) {
        result.error_message = "Release is missing required SHA256SUMS.txt manifest";
        return result;
    }

    if (on_progress) on_progress("Downloading " + asset_3dsx->name + "...");
    std::vector<std::uint8_t> binary_bytes;
    std::string dl_err;
    if (!http_get(asset_3dsx->download_url, binary_bytes, &dl_err)) {
        result.error_message = dl_err.empty() ? "Failed to download .3dsx asset" : dl_err;
        return result;
    }
    result.actual_sha256 = sha256_hex(binary_bytes.data(), binary_bytes.size());

    if (on_progress) on_progress("Verifying SHA-256 & staging atomic swap...");
    std::string swap_err;
    if (!stage_and_swap_3dsx(target_3dsx_path,
                             binary_bytes.data(),
                             binary_bytes.size(),
                             expected_sha,
                             &swap_err)) {
        result.error_message = swap_err;
        return result;
    }

    result.verified_sha256 = !expected_sha.empty();
    result.ok = true;
    return result;
}

#if defined(__3DS__)
namespace {

constexpr std::size_t kMax3dsUpdateBytes = 24U * 1024U * 1024U;

#if defined(POCKETXP_ENABLE_3DS_CURL) && POCKETXP_ENABLE_3DS_CURL
std::size_t curl_write_vec_cb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* out = static_cast<std::vector<std::uint8_t>*>(userdata);
    const std::size_t total = size * nmemb;
    if (!out || out->size() + total > kMax3dsUpdateBytes) {
        return 0;
    }
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(ptr);
    out->insert(out->end(), bytes, bytes + total);
    return total;
}

bool fetch_https_3ds_impl(const std::string& url,
                          std::vector<std::uint8_t>& out_body,
                          std::string* out_error) {
    out_body.clear();
    if (R_SUCCEEDED(acInit())) {
        u32 wifi_status = 0;
        const Result wres = ACU_GetWifiStatus(&wifi_status);
        acExit();
        if (R_SUCCEEDED(wres) && wifi_status == 0) {
            if (out_error) *out_error = "3DS Wi-Fi is offline (enable wireless switch / connection)";
            return false;
        }
    }
    CURL* curl = curl_easy_init();
    if (!curl) {
        if (out_error) *out_error = "curl_easy_init() failed";
        return false;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "PocketXP-3DS-Updater/0.1");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &curl_write_vec_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out_body);
    const CURLcode rc = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) {
        if (out_error) *out_error = std::string("HTTPS request failed: ") + curl_easy_strerror(rc);
        return false;
    }
    if (http_code < 200 || http_code >= 300) {
        if (out_error) *out_error = "HTTP status " + std::to_string(http_code);
        return false;
    }
    return true;
}
#else
bool fetch_https_3ds_impl(const std::string& url,
                          std::vector<std::uint8_t>& out_body,
                          std::string* out_error) {
    out_body.clear();
    if (R_SUCCEEDED(acInit())) {
        u32 wifi_status = 0;
        const Result wres = ACU_GetWifiStatus(&wifi_status);
        acExit();
        if (R_SUCCEEDED(wres) && wifi_status == 0) {
            if (out_error) *out_error = "3DS Wi-Fi is offline (enable wireless / check settings)";
            return false;
        }
    }

    if (R_FAILED(httpcInit(0))) {
        if (out_error) *out_error = "httpcInit() failed (network service unavailable)";
        return false;
    }

    std::string current_url = url;
    bool ok = false;
    for (int hop = 0; hop < 6; ++hop) {
        httpcContext ctx{};
        Result ret = httpcOpenContext(&ctx, HTTPC_METHOD_GET, current_url.c_str(), 1);
        if (R_FAILED(ret)) {
            if (out_error) *out_error = "httpcOpenContext failed";
            break;
        }
        (void)httpcSetSSLOpt(&ctx, SSLCOPT_DisableVerify);
        (void)httpcSetKeepAlive(&ctx, HTTPC_KEEPALIVE_DISABLED);
        (void)httpcAddRequestHeaderField(&ctx, "User-Agent", "PocketXP-3DS-Updater/0.1");
        (void)httpcAddRequestHeaderField(&ctx, "Accept", "application/vnd.github+json");

        ret = httpcBeginRequest(&ctx);
        if (R_FAILED(ret)) {
            httpcCloseContext(&ctx);
            if (out_error) {
                *out_error =
                    "HTTPS handshake failed (3DS httpc lacks TLS 1.2+ on some hosts; use Universal-Updater or libcurl build)";
            }
            break;
        }

        u32 status_code = 0;
        ret = httpcGetResponseStatusCode(&ctx, &status_code);
        if (R_FAILED(ret)) {
            httpcCloseContext(&ctx);
            if (out_error) *out_error = "httpcGetResponseStatusCode failed";
            break;
        }

        if (status_code == 301 || status_code == 302 || status_code == 303 ||
            status_code == 307 || status_code == 308) {
            char next_loc[1024] = {};
            const Result lret =
                httpcGetResponseHeader(&ctx, "Location", next_loc, sizeof(next_loc) - 1);
            httpcCloseContext(&ctx);
            if (R_FAILED(lret) || next_loc[0] == '\0') {
                if (out_error) *out_error = "HTTP redirect missing Location header";
                break;
            }
            current_url = next_loc;
            continue;
        }

        if (status_code < 200 || status_code >= 300) {
            httpcCloseContext(&ctx);
            if (out_error) *out_error = "HTTP status " + std::to_string(status_code);
            break;
        }

        std::array<u8, 16384> chunk{};
        bool dl_ok = true;
        for (;;) {
            u32 read_size = 0;
            const Result dret =
                httpcDownloadData(&ctx, chunk.data(), static_cast<u32>(chunk.size()), &read_size);
            if (read_size > 0) {
                if (out_body.size() + read_size > kMax3dsUpdateBytes) {
                    if (out_error) *out_error = "Update payload exceeds 24 MiB safety limit";
                    dl_ok = false;
                    break;
                }
                out_body.insert(out_body.end(), chunk.data(), chunk.data() + read_size);
            }
            if (dret == static_cast<Result>(HTTPC_RESULTCODE_DOWNLOADPENDING)) {
                continue;
            }
            if (R_FAILED(dret)) {
                if (out_error) *out_error = "httpcDownloadData interrupted";
                dl_ok = false;
            }
            break;
        }
        httpcCloseContext(&ctx);
        ok = dl_ok;
        break;
    }

    httpcExit();
    return ok;
}
#endif

}  // namespace
#endif  // __3DS__

HttpGetFn make_default_http_get() {
#if defined(__3DS__)
    return &fetch_https_3ds_impl;
#else
    return [](const std::string&, std::vector<std::uint8_t>&, std::string* out_error) -> bool {
        if (out_error) {
            *out_error = "Default HTTPS transport is only active on Nintendo 3DS";
        }
        return false;
    };
#endif
}

}  // namespace pocketxp::net
