// SPDX-License-Identifier: MIT
// Unit tests for PocketXP Graphical Dual-Screen Launcher (GameLibrary, Thumbnail extraction,
// LauncherUiState/LauncherRenderer touch & D-Pad navigation) and Direct-Boot Handoff.

#include <zlib.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "pocketxp/launcher/boot_handoff.hpp"
#include "pocketxp/launcher/game_library.hpp"
#include "pocketxp/launcher/launcher_ui.hpp"
#include "pxp_writer.hpp"

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                                   \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " << (msg) << "\n"; \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (0)

void write_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

void append_png_chunk(std::vector<std::uint8_t>& out,
                      const char type[4],
                      const std::uint8_t* data,
                      std::size_t len) {
    write_be32(out, static_cast<std::uint32_t>(len));
    const std::size_t type_pos = out.size();
    out.insert(out.end(), type, type + 4);
    if (len > 0 && data) {
        out.insert(out.end(), data, data + len);
    }
    const uLong crc = ::crc32(0L, out.data() + type_pos, static_cast<uInt>(4 + len));
    write_be32(out, static_cast<std::uint32_t>(crc));
}

bool write_solid_png(const fs::path& path,
                     std::uint32_t w,
                     std::uint32_t h,
                     std::uint8_t r,
                     std::uint8_t g,
                     std::uint8_t b,
                     std::uint8_t a = 255) {
    std::vector<std::uint8_t> raw;
    raw.reserve(static_cast<std::size_t>(h) * (1U + static_cast<std::size_t>(w) * 4U));
    for (std::uint32_t y = 0; y < h; ++y) {
        raw.push_back(0);  // Filter None
        for (std::uint32_t x = 0; x < w; ++x) {
            raw.push_back(r);
            raw.push_back(g);
            raw.push_back(b);
            raw.push_back(a);
        }
    }
    uLongf zlen = ::compressBound(static_cast<uLong>(raw.size()));
    std::vector<std::uint8_t> zbuf(zlen);
    if (::compress2(zbuf.data(), &zlen, raw.data(), static_cast<uLong>(raw.size()), 6) != Z_OK) {
        return false;
    }
    zbuf.resize(zlen);

    std::vector<std::uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<std::uint8_t> ihdr;
    write_be32(ihdr, w);
    write_be32(ihdr, h);
    ihdr.push_back(8);  // bit depth
    ihdr.push_back(6);  // RGBA
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    append_png_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    append_png_chunk(png, "IDAT", zbuf.data(), zbuf.size());
    append_png_chunk(png, "IEND", nullptr, 0);

    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return ofs.good();
}

void write_text_file(const fs::path& path, const std::string& content) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void test_metadata_helpers() {
    using namespace pocketxp::launcher;

    CHECK(sanitize_game_slug("sdmc:/3ds/pocketxp/games/My Cool RPG!.pxp") == "my_cool_rpg",
          "sanitize_game_slug strips path, ext, and punctuation");
    CHECK(sanitize_game_slug("/tmp/games/Demo_01/") == "demo_01",
          "sanitize_game_slug handles trailing directory slash");
    CHECK(sanitize_game_slug("...") == "default", "sanitize_game_slug fallback");

    CHECK(std::string(format_pill_label(GameFormat::Pxp)) == "PXP", "PXP pill");
    CHECK(std::string(format_pill_label(GameFormat::Rgssad)) == "RGSSAD", "RGSSAD pill");
    CHECK(std::string(format_pill_label(GameFormat::Directory)) == "DIR", "DIR pill");
    CHECK(format_size_short(0, true) == "DIR", "DIR size label");
    CHECK(format_size_short(2048, false) == "2 KB", "KB size label");

    CHECK(parse_game_ini_title("\xEF\xBB\xBF[Game]\r\nTitle=Starlight Odyssey\r\n") ==
              "Starlight Odyssey",
          "Game.ini title parsing with BOM & CRLF");
    CHECK(parse_game_ini_title("[Other]\nTitle=Wrong\n[Game]\nTitle=\"Quoted Quest\"\n") ==
              "Quoted Quest",
          "Game.ini prefers [Game] section and strips quotes");
    CHECK(parse_game_ini_title("Title=Sectionless RPG\n") == "Sectionless RPG",
          "Game.ini sectionless fallback");

    const ThumbnailImage b1 = generate_procedural_badge("Alpha Quest", "alpha_quest", 96, 72);
    const ThumbnailImage b2 = generate_procedural_badge("Alpha Quest", "alpha_quest", 96, 72);
    CHECK(b1.valid() && b1.width == 96 && b1.height == 72, "procedural badge dimensions");
    CHECK(b1.source == ThumbnailSource::Procedural, "procedural badge source");
    CHECK(b1.rgba == b2.rgba, "procedural badge is deterministic");
}

void test_library_scan_and_thumbnails(const fs::path& root) {
    using namespace pocketxp::launcher;

    const fs::path games_dir = root / "games";
    const fs::path saves_dir = root / "saves";
    const fs::path covers_dir = root / "covers";
    const fs::path cache_dir = root / "cache" / "thumbs";
    const fs::path src_pxp_proj = root / "src_pxp_proj";

    // 1. Build a real .pxp archive with Game.ini + TEX_PICA Graphics/Titles/Title01.png (blue).
    write_text_file(src_pxp_proj / "Game.ini",
                    "[Game]\nLibrary=RGSS104E.dll\nScripts=Data\\Scripts.rxdata\nTitle=Blue Horizon\n");
    CHECK(write_solid_png(src_pxp_proj / "Graphics" / "Titles" / "Title01.png", 64, 48, 30, 120, 240),
          "wrote synthetic Title01.png");

    pxp_pack::PackOptions pack_opts;
    pack_opts.input_path = src_pxp_proj.string();
    pack_opts.output_path = (games_dir / "blue_horizon.pxp").string();
    pack_opts.tex_format = pxp_pack::TexFormatOption::Rgba5551;
    pack_opts.compress_tex = pxp_pack::CompressionType::Lz4;
    pack_opts.threads = 2;
    pxp_pack::PackStats pack_stats{};
    std::string pack_err;
    CHECK(pxp_pack::pack_to_pxp(pack_opts, pack_stats, &pack_err),
          "packed synthetic blue_horizon.pxp: " + pack_err);

    // 2. Loose directory game with Game.ini + icon.png (green).
    const fs::path dir_game = games_dir / "emerald_vale";
    write_text_file(dir_game / "Game.ini", "[Game]\nTitle=Emerald Vale\n");
    CHECK(write_solid_png(dir_game / "icon.png", 48, 48, 24, 210, 96), "wrote loose icon.png");

    // 3. Loose directory game with user cover override in covers/<slug>.png (red).
    const fs::path cover_game = games_dir / "crimson_citadel";
    write_text_file(cover_game / "Game.ini", "[Game]\nTitle=Crimson Citadel\n");
    CHECK(write_solid_png(covers_dir / "crimson_citadel.png", 96, 72, 230, 40, 50),
          "wrote cover override PNG");

    // 4. Loose directory game with no images -> procedural badge fallback.
    const fs::path proc_game = games_dir / "zenith_ruins";
    write_text_file(proc_game / "Game.ini", "[Game]\nTitle=Zenith Ruins\n");

    // Seed saves + backups for blue_horizon.
    write_text_file(saves_dir / "blue_horizon" / "Save1.rxdata", "LIVE_SAVE");
    write_text_file(saves_dir / "blue_horizon" / "Save1.rxdata.bak1", "BAK1_SAVE");
    write_text_file(saves_dir / "blue_horizon" / "Save1.rxdata.bak2", "BAK2_SAVE");

    LibraryScanOptions scan_opts;
    scan_opts.games_dir = games_dir.string();
    scan_opts.saves_dir = saves_dir.string();
    scan_opts.covers_dir = covers_dir.string();
    scan_opts.thumb_cache_dir = cache_dir.string();

    const auto entries = scan_game_library(scan_opts);
    CHECK(entries.size() == 4, "scanned all 4 synthetic games");
    if (entries.size() != 4) return;

    // Entries are sorted alphabetically by display_title:
    // 0: Blue Horizon (PXP, TEX_PICA title, 1 save, 2 backups)
    // 1: Crimson Citadel (DIR, CoverOverride red)
    // 2: Emerald Vale (DIR, IconAsset green)
    // 3: Zenith Ruins (DIR, Procedural)
    CHECK(entries[0].display_title == "Blue Horizon", "entry 0 title from PXP Game.ini");
    CHECK(entries[0].format == GameFormat::Pxp, "entry 0 format PXP");
    CHECK(entries[0].save_count == 1 && entries[0].backup_count == 2,
          "entry 0 save/backup counts");
    CHECK(entries[0].thumbnail.valid(), "entry 0 thumbnail valid");
    CHECK(entries[0].thumbnail.source == ThumbnailSource::TitleAsset,
          "entry 0 thumbnail decoded from TEX_PICA TitleAsset");
    {
        const std::size_t mid = (36U * 96U + 48U) * 4U;
        CHECK(entries[0].thumbnail.rgba[mid + 2] > 200 && entries[0].thumbnail.rgba[mid + 0] < 60,
              "entry 0 TEX_PICA thumbnail preserves blue color");
    }

    CHECK(entries[1].display_title == "Crimson Citadel", "entry 1 title");
    CHECK(entries[1].thumbnail.source == ThumbnailSource::CoverOverride,
          "entry 1 uses covers/<slug>.png override");
    {
        const std::size_t mid = (36U * 96U + 48U) * 4U;
        CHECK(entries[1].thumbnail.rgba[mid + 0] > 200 && entries[1].thumbnail.rgba[mid + 1] < 80,
              "entry 1 cover override preserves red color");
    }

    CHECK(entries[2].display_title == "Emerald Vale", "entry 2 title");
    CHECK(entries[2].thumbnail.source == ThumbnailSource::IconAsset,
          "entry 2 uses loose icon.png");
    {
        const std::size_t mid = (36U * 96U + 48U) * 4U;
        CHECK(entries[2].thumbnail.rgba[mid + 1] > 180 && entries[2].thumbnail.rgba[mid + 0] < 60,
              "entry 2 icon preserves green color");
    }

    CHECK(entries[3].display_title == "Zenith Ruins", "entry 3 title");
    CHECK(entries[3].thumbnail.source == ThumbnailSource::Procedural,
          "entry 3 falls back to procedural badge");

    // Second scan should hit the disk thumbnail cache for Blue Horizon!
    const auto entries_cached = scan_game_library(scan_opts);
    CHECK(entries_cached.size() == 4, "cached rescan count");
    CHECK(entries_cached[0].thumbnail.source == ThumbnailSource::Cache,
          "second scan hits .pxpt thumbnail cache");
    CHECK(entries_cached[0].thumbnail.rgba == entries[0].thumbnail.rgba,
          "cached thumbnail matches original pixels byte-for-byte");

    // Test LauncherUiState + touch/D-Pad selection + dual-screen rendering.
    std::vector<LauncherEntry> many = entries;
    for (int i = 0; i < 3; ++i) {
        LauncherEntry extra = entries[3];
        extra.display_title = "Extra Game " + std::to_string(i + 1);
        extra.slug = "extra_" + std::to_string(i + 1);
        many.push_back(std::move(extra));
    }

    LauncherUiState ui;
    ui.clock_time = "14:35";
    ui.battery.available = true;
    ui.battery.level = 4;
    ui.battery.charging = true;
    ui.linear_free_bytes = 20ULL * 1024ULL * 1024ULL;

    CHECK(ui.move_selection(+6, many.size()), "move selection down to last item");
    CHECK(ui.selected == 6 && ui.scroll_offset == 2, "auto-scrolls window to keep selected visible");
    CHECK(ui.move_selection(-6, many.size()), "move selection back to top");
    CHECK(ui.selected == 0 && ui.scroll_offset == 0, "scroll resets to 0");

    // Touch row 2 (unselected) -> selects row 2, does not launch yet.
    bool changed = false;
    const int row2_y = launcher_layout::kListY + 2 * launcher_layout::kRowH + 10;
    CHECK(handle_launcher_touch(100, row2_y, ui, many.size(), &changed) == LauncherAction::None,
          "tapping unselected row does not immediately launch");
    CHECK(changed && ui.selected == 2, "tapping row 2 selects index 2");

    // Touch row 2 again -> launches selected!
    CHECK(handle_launcher_touch(100, row2_y, ui, many.size(), &changed) ==
              LauncherAction::LaunchSelected,
          "tapping already-selected row launches game");

    // Touch bottom action bar buttons.
    CHECK(handle_launcher_touch(launcher_layout::kBtnLaunch.x + 10,
                                launcher_layout::kBtnLaunch.y + 10, ui, many.size()) ==
              LauncherAction::LaunchSelected,
          "touch LAUNCH button");
    CHECK(handle_launcher_touch(launcher_layout::kBtnBackups.x + 10,
                                launcher_layout::kBtnBackups.y + 10, ui, many.size()) ==
              LauncherAction::OpenBackups,
          "touch BACKUPS button");
    CHECK(handle_launcher_touch(launcher_layout::kBtnControls.x + 10,
                                launcher_layout::kBtnControls.y + 10, ui, many.size()) ==
              LauncherAction::CycleControls,
          "touch CTRL button");
    CHECK(handle_launcher_touch(launcher_layout::kBtnUpdates.x + 10,
                                launcher_layout::kBtnUpdates.y + 10, ui, many.size()) ==
              LauncherAction::OpenUpdates,
          "touch UPDATES button");
    CHECK(handle_launcher_touch(launcher_layout::kBtnExit.x + 10,
                                launcher_layout::kBtnExit.y + 10, ui, many.size()) ==
              LauncherAction::Exit,
          "touch EXIT button");

    // Empty library safety: LAUNCH/BACKUPS return None; EXIT/CTRL/UPDATES still work.
    LauncherUiState empty_ui;
    CHECK(handle_launcher_touch(launcher_layout::kBtnLaunch.x + 10,
                                launcher_layout::kBtnLaunch.y + 10, empty_ui, 0) ==
              LauncherAction::None,
          "empty library LAUNCH is safe no-op");
    CHECK(handle_launcher_touch(launcher_layout::kBtnExit.x + 10,
                                launcher_layout::kBtnExit.y + 10, empty_ui, 0) ==
              LauncherAction::Exit,
          "empty library EXIT works");

    // Render all 3 graphical views (library, backups, updater) and verify RGBA output.
    LauncherRenderer renderer;
    renderer.render_library(many, ui);
    bool top_has_non_bg = false;
    for (std::size_t i = 0; i < 400U * 240U * 4U; i += 4) {
        if (renderer.top_rgba()[i] > 180) {
            top_has_non_bg = true;
            break;
        }
    }
    CHECK(top_has_non_bg, "rendered top screen contains visible UI graphics");

    renderer.render_library({}, empty_ui);
    std::vector<pocketxp::vfs::SaveBackupEntry> fake_baks;
    renderer.render_backups(many[0], fake_baks, 0, false, "Ready", ui);
    renderer.render_updater("0.1.0", "v0.2.0", "sdmc:/3ds/pocketxp/pocketxp.3dsx",
                            {"Checking release...", "Ready to install."}, true, false, ui);
}

void test_boot_handoff(const fs::path& root) {
    using namespace pocketxp::launcher;

    std::string norm;
    std::string err;
    CHECK(validate_handoff_game_path("  \"SDMC:\\3ds\\pocketxp\\games\\demo.pxp\"\r\n",
                                     norm, true, &err),
          "validates and normalizes sdmc path: " + err);
    CHECK(norm == "sdmc:/3ds/pocketxp/games/demo.pxp", "normalized sdmc path exact");

    CHECK(!validate_handoff_game_path("sdmc:/3ds/pocketxp/../secret.bin", norm, true, &err),
          "rejects '..' traversal");
    CHECK(!validate_handoff_game_path("/tmp/local_game.pxp", norm, true, &err),
          "rejects non-sdmc path when require_sdmc_prefix=true");
    CHECK(!validate_handoff_game_path("sdmc:/3ds/bad\x07path.pxp", norm, true, &err),
          "rejects control characters");
    CHECK(!validate_handoff_game_path("sdmc:/", norm, true, &err), "rejects root path");

    // APT deliver-arg parsing (structured PXPBOOT1 envelope & raw path).
    const char env_buf[] = "PXPBOOT1\0sdmc:/3ds/pocketxp/games/starlight.pxp\0EXTRA";
    const auto d1 = parse_deliver_arg_payload(env_buf, sizeof(env_buf), true);
    CHECK(d1.found && d1.game_path == "sdmc:/3ds/pocketxp/games/starlight.pxp",
          "parses PXPBOOT1 APT deliver-arg envelope");

    const std::string raw_arg = "sdmc:/3ds/pocketxp/games/direct.pxp";
    const auto d2 = parse_deliver_arg_payload(raw_arg.data(), raw_arg.size(), true);
    CHECK(d2.found && d2.game_path == raw_arg, "parses raw path APT deliver-arg");

    // One-shot next_boot.txt consumption: deletes file immediately on valid & invalid cases.
    const fs::path target_game = root / "handoff_target.pxp";
    write_text_file(target_game, "FAKEPXP");
    const fs::path next_boot = root / "next_boot.txt";
    write_text_file(next_boot, target_game.string() + "\n");

    const auto nb1 = consume_next_boot_file(next_boot.string(), true, false);
    CHECK(nb1.found && nb1.game_path == target_game.string(), "consumed valid next_boot.txt");
    CHECK(!fs::exists(next_boot), "next_boot.txt deleted immediately after read (one-shot)");

    // Second call returns not found (normal launcher on subsequent boot).
    const auto nb2 = consume_next_boot_file(next_boot.string(), true, false);
    CHECK(!nb2.found && nb2.error.empty(), "second boot sees no next_boot.txt");

    // Invalid/traversal next_boot.txt is STILL deleted immediately so no boot loop occurs.
    write_text_file(next_boot, "sdmc:/3ds/pocketxp/../../evil.pxp\n");
    const auto nb3 = consume_next_boot_file(next_boot.string(), false, true);
    CHECK(!nb3.found && !nb3.error.empty(), "invalid next_boot.txt rejected");
    CHECK(!fs::exists(next_boot), "invalid next_boot.txt still deleted immediately");
}

}  // namespace

int main() {
    std::error_code ec;
    const fs::path temp_root = fs::temp_directory_path(ec) / "pocketxp_launcher_unit_test";
    fs::remove_all(temp_root, ec);
    fs::create_directories(temp_root, ec);

    test_metadata_helpers();
    test_library_scan_and_thumbnails(temp_root);
    test_boot_handoff(temp_root);

    fs::remove_all(temp_root, ec);

    if (g_failures != 0) {
        std::cerr << "FAILED: " << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "PASS: pocketxp_launcher (GameLibrary, TEX_PICA/PNG/procedural thumbs, dual-screen UI, boot handoff)\n";
    return 0;
}
