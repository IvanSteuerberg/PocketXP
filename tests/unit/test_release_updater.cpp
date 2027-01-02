// SPDX-License-Identifier: MIT
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "pocketxp/config/mkxp_config.hpp"
#include "pocketxp/net/release_updater.hpp"

namespace {

namespace fs = std::filesystem;

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void test_semver_parsing_and_comparison() {
    using namespace pocketxp::net;
    SemVer v1{}, v2{}, v3{};
    check(parse_semver("v0.1.0", v1) && v1.major == 0 && v1.minor == 1 && v1.patch == 0,
          "parse v0.1.0");
    check(parse_semver("0.2.0-rc.1", v2) && v2.major == 0 && v2.minor == 2 && v2.prerelease == "rc.1",
          "parse 0.2.0-rc.1");
    check(parse_semver("0.2.0", v3), "parse 0.2.0");

    check(compare_semver(v1, v2) < 0, "0.1.0 < 0.2.0-rc.1");
    check(compare_semver(v2, v3) < 0, "0.2.0-rc.1 < 0.2.0");
    check(compare_semver(v3, v3) == 0, "0.2.0 == 0.2.0");

    check(is_newer_version("0.1.0", "v0.1.1"), "0.1.1 > 0.1.0");
    check(is_newer_version("v0.1.0-rc.1", "v0.1.0"), "stable > prerelease");
    check(!is_newer_version("0.2.0", "v0.1.9"), "0.1.9 not newer than 0.2.0");
    check(!is_newer_version("0.2.0", "v0.2.0"), "equal version not newer");
    check(!is_newer_version("0.1.0", "not-a-version"), "invalid version rejected");
}

void test_sha256_vectors_and_sums_manifest() {
    using namespace pocketxp::net;
    // Standard FIPS 180-4 test vectors.
    check(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
          "SHA-256 empty string");
    check(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "SHA-256 'abc'");
    check(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
          "SHA-256 2-block NIST vector");

    const std::string sums =
        "# PocketXP SHA256SUMS\n"
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  pocketxp.3dsx\n"
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855 *dist/pocketxp.cia\n";
    std::string digest;
    check(parse_sha256sums_entry(sums, "pocketxp.3dsx", digest) &&
              digest == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "parse SHA256SUMS exact filename");
    check(parse_sha256sums_entry(sums, "pocketxp.cia", digest) &&
              digest == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
          "parse SHA256SUMS basename with * prefix");
    check(!parse_sha256sums_entry(sums, "missing.3dsx", digest),
          "missing entry returns false");
}

void test_github_release_json_and_mock_check() {
    using namespace pocketxp::net;
    const std::string sample_json = R"JSON({
      "tag_name": "v0.2.0",
      "html_url": "https://github.com/IvanSteuerberg/PocketXP/releases/tag/v0.2.0",
      "prerelease": false,
      "body": "Release notes",
      "assets": [
        {
          "name": "pocketxp.3dsx",
          "size": 7864320,
          "browser_download_url": "https://github.com/IvanSteuerberg/PocketXP/releases/download/v0.2.0/pocketxp.3dsx"
        },
        {
          "name": "pocketxp.cia",
          "size": 8126464,
          "browser_download_url": "https://github.com/IvanSteuerberg/PocketXP/releases/download/v0.2.0/pocketxp.cia"
        },
        {
          "name": "SHA256SUMS.txt",
          "size": 256,
          "browser_download_url": "https://github.com/IvanSteuerberg/PocketXP/releases/download/v0.2.0/SHA256SUMS.txt"
        }
      ]
    })JSON";

    ReleaseInfo info{};
    std::string err;
    check(parse_github_latest_release_json(sample_json, info, &err),
          "parse GitHub latest release JSON");
    check(info.tag_name == "v0.2.0", "tag_name parsed");
    check(info.assets.size() == 3, "3 release assets parsed");
    const ReleaseAsset* a3dsx = find_release_asset(info, "pocketxp.3dsx");
    const ReleaseAsset* asums = find_release_asset(info, "SHA256SUMS.txt");
    check(a3dsx != nullptr && a3dsx->size_bytes == 7864320ULL, "found pocketxp.3dsx asset");
    check(asums != nullptr, "found SHA256SUMS.txt asset");

    const HttpGetFn mock_http = [&](const std::string&,
                                    std::vector<std::uint8_t>& out_body,
                                    std::string*) -> bool {
        out_body.assign(sample_json.begin(), sample_json.end());
        return true;
    };

    const auto up = check_github_release_update("0.1.0", mock_http);
    check(up.ok && up.update_available, "0.1.0 detects v0.2.0 update");
    const auto cur = check_github_release_update("0.2.0", mock_http);
    check(cur.ok && !cur.update_available, "0.2.0 reports up to date");
}

void test_atomic_3dsx_stage_and_swap() {
    using namespace pocketxp::net;
    std::error_code ec;
    const fs::path tmp_dir = fs::temp_directory_path(ec) / "pocketxp_release_updater_test";
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    const fs::path live_3dsx = tmp_dir / "pocketxp.3dsx";
    const std::string v1_bytes = "3DSX_OLD_PAYLOAD_V1";
    {
        std::ofstream ofs(live_3dsx, std::ios::binary);
        ofs.write(v1_bytes.data(), static_cast<std::streamsize>(v1_bytes.size()));
    }

    const std::string v2_bytes = "3DSX_NEW_PAYLOAD_V2_VERIFIED";
    const std::string v2_sha = sha256_hex(v2_bytes);

    // 1. Reject bad magic before touching existing binary.
    const std::string bad_magic = "NOPE_NOT_3DSX";
    std::string err;
    check(!stage_and_swap_3dsx(live_3dsx.string(),
                               reinterpret_cast<const std::uint8_t*>(bad_magic.data()),
                               bad_magic.size(), "", &err),
          "bad magic rejected");

    // 2. Reject SHA-256 mismatch before touching existing binary.
    check(!stage_and_swap_3dsx(live_3dsx.string(),
                               reinterpret_cast<const std::uint8_t*>(v2_bytes.data()),
                               v2_bytes.size(),
                               "0000000000000000000000000000000000000000000000000000000000000000",
                               &err),
          "SHA-256 mismatch rejected");
    {
        std::ifstream ifs(live_3dsx, std::ios::binary);
        std::string cur((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        check(cur == v1_bytes, "failed swap preserved original v1 .3dsx");
    }

    // 3. Valid magic + matching SHA-256 swaps atomically and leaves no .new/.prev files.
    check(stage_and_swap_3dsx(live_3dsx.string(),
                              reinterpret_cast<const std::uint8_t*>(v2_bytes.data()),
                              v2_bytes.size(), v2_sha, &err),
          "valid .3dsx staged and swapped atomically");
    check(verify_file_sha256(live_3dsx.string(), v2_sha, &err), "swapped file matches SHA-256");
    check(!fs::exists(live_3dsx.string() + ".new"), "no leftover .new staging file");
    check(!fs::exists(live_3dsx.string() + ".prev"), "no leftover .prev backup file");

    fs::remove_all(tmp_dir, ec);
}

void test_unistore_manifest_valid() {
#ifdef POCKETXP_SOURCE_DIR
    const fs::path unistore = fs::path(POCKETXP_SOURCE_DIR) / "packaging" / "3ds" / "pocketxp.unistore";
    std::ifstream ifs(unistore, std::ios::binary);
    check(ifs.good(), "packaging/3ds/pocketxp.unistore exists");
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    pocketxp::config::JsonValue root;
    std::string err;
    check(pocketxp::config::parse_json(content, root, &err) && root.is_object(),
          "pocketxp.unistore is valid JSON");
    const auto info_it = root.object_value.find("storeInfo");
    const auto content_it = root.object_value.find("storeContent");
    check(info_it != root.object_value.end() && info_it->second.is_object(),
          "pocketxp.unistore has storeInfo");
    check(content_it != root.object_value.end() && content_it->second.is_array() &&
              !content_it->second.array_value.empty(),
          "pocketxp.unistore has storeContent entry");
    if (content_it != root.object_value.end() && content_it->second.is_array() &&
        !content_it->second.array_value.empty() && content_it->second.array_value[0].is_object()) {
        const auto& app = content_it->second.array_value[0].object_value;
        check(app.count("PocketXP (.3dsx)") == 1, "UniStore includes PocketXP (.3dsx) script");
        check(app.count("PocketXP (.cia)") == 1, "UniStore includes PocketXP (.cia) script");
    }
#endif
}

}  // namespace

int main() {
    test_semver_parsing_and_comparison();
    test_sha256_vectors_and_sums_manifest();
    test_github_release_json_and_mock_check();
    test_atomic_3dsx_stage_and_swap();
    test_unistore_manifest_valid();

    if (g_failures > 0) {
        std::fprintf(stderr, "Release updater tests FAILED with %d failure(s)\n", g_failures);
        return 1;
    }
    std::puts("Release updater tests PASSED");
    return 0;
}
