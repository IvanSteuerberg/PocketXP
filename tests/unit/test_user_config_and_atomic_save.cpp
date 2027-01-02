// SPDX-License-Identifier: MIT
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "pocketxp/config/user_config.hpp"
#include "pocketxp/core/atomic_save.hpp"
#include "pocketxp/vfs/save_backup_manager.hpp"

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

std::string read_text(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return {};
    return std::string(std::istreambuf_iterator<char>(ifs),
                       std::istreambuf_iterator<char>());
}

void test_user_config_ini() {
    using namespace pocketxp::config;

    UserConfig defaults;
    CHECK(!defaults.stretch);
    CHECK(defaults.smooth);
    CHECK(!defaults.turbo);
    CHECK(!defaults.touch_relative);
    CHECK(defaults.hud_expanded);
    CHECK(defaults.autosave_minutes == 0);
    CHECK(!defaults.plugins_enabled);

    // Autosave interval normalization and cycle: 0 -> 5 -> 10 -> 15 -> 0.
    CHECK(normalize_autosave_minutes(0) == 0);
    CHECK(normalize_autosave_minutes(3) == 5);
    CHECK(normalize_autosave_minutes(5) == 5);
    CHECK(normalize_autosave_minutes(9) == 10);
    CHECK(normalize_autosave_minutes(15) == 15);
    CHECK(normalize_autosave_minutes(30) == 15);
    CHECK(next_autosave_minutes(0) == 5);
    CHECK(next_autosave_minutes(5) == 10);
    CHECK(next_autosave_minutes(10) == 15);
    CHECK(next_autosave_minutes(15) == 0);

    // Parse human-authored INI with comments, CRLF, aliases, and unknown keys.
    const std::string ini =
        "# Comment line\r\n"
        "[PocketXP]\r\n"
        "stretch = full ; full-width\r\n"
        "smooth = sharp\r\n"
        "turbo = 2x\r\n"
        "touch_mode = rel\r\n"
        "hud_expanded = false\r\n"
        "autosave_minutes = 10m\r\n"
        "plugins = yes\r\n"
        "unknown_future_key = 42\r\n";
    UserConfig parsed;
    CHECK(parse_user_config_ini(ini, parsed));
    CHECK(parsed.stretch);
    CHECK(!parsed.smooth);
    CHECK(parsed.turbo);
    CHECK(parsed.touch_relative);
    CHECK(!parsed.hud_expanded);
    CHECK(parsed.autosave_minutes == 10);
    CHECK(parsed.plugins_enabled);

    // Atomic file save and reload round-trip.
    const fs::path tmp_dir = fs::temp_directory_path() / "pxp_user_config_test";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    const fs::path cfg_path = tmp_dir / "nested" / "config.ini";

    CHECK(save_user_config_file(cfg_path.string(), parsed));
    CHECK(fs::exists(cfg_path));
    CHECK(!fs::exists(cfg_path.string() + ".tmp"));

    UserConfig reloaded;
    CHECK(load_user_config_file(cfg_path.string(), reloaded));
    CHECK(reloaded.stretch == parsed.stretch);
    CHECK(reloaded.smooth == parsed.smooth);
    CHECK(reloaded.turbo == parsed.turbo);
    CHECK(reloaded.touch_relative == parsed.touch_relative);
    CHECK(reloaded.hud_expanded == parsed.hud_expanded);
    CHECK(reloaded.autosave_minutes == parsed.autosave_minutes);
    CHECK(reloaded.plugins_enabled == parsed.plugins_enabled);

    // Missing file leaves defaults intact and returns false.
    UserConfig missing_cfg;
    CHECK(!load_user_config_file((tmp_dir / "does_not_exist.ini").string(), missing_cfg));
    CHECK(!missing_cfg.stretch && missing_cfg.smooth && missing_cfg.autosave_minutes == 0);

    fs::remove_all(tmp_dir, ec);
}

void test_atomic_save_rotation_recovery_and_restore() {
    using namespace pocketxp::core;

    const fs::path tmp_dir = fs::temp_directory_path() / "pxp_atomic_save_test";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    const fs::path save_dir = tmp_dir / "saves" / "sample_game";
    fs::create_directories(save_dir, ec);

    // 1. Path protection scope checks.
    const std::string sd = save_dir.string();
    CHECK(is_protected_save_path((save_dir / "Save1.rxdata").string(), sd));
    CHECK(is_protected_save_path((save_dir / "sub" / "Game.rxdata").string(), sd));
    CHECK(!is_protected_save_path((save_dir / "Save1.rxdata.tmp").string(), sd));
    CHECK(!is_protected_save_path((save_dir / "Save1.rxdata.bak1").string(), sd));
    CHECK(!is_protected_save_path((save_dir / "Save1.rxdata.bak2").string(), sd));
    CHECK(!is_protected_save_path((save_dir / "Save1.rxdata.bak3").string(), sd));
    CHECK(!is_protected_save_path((save_dir / ".pxp_se_1234.ogg").string(), sd));
    CHECK(!is_protected_save_path((save_dir / ".pxp_audio_tmp_bgm_0.ogg").string(), sd));
    CHECK(!is_protected_save_path((save_dir.parent_path() / "other_game" / "Save1.rxdata").string(), sd));
    CHECK(!is_protected_save_path((save_dir / ".." / "escape.rxdata").string(), sd));

    // 2. First write creates target cleanly without spurious backups or leftover .tmp.
    const fs::path target = save_dir / "Save1.rxdata";
    const std::string t = target.string();
    std::string err;

    const std::string v1 = "SAVE_VERSION_1_DATA";
    CHECK(write_atomic_with_backups(t, v1.data(), v1.size(), 3, &err));
    CHECK(read_text(target) == v1);
    CHECK(!fs::exists(save_temp_path(t)));
    CHECK(!fs::exists(save_backup_path(t, 1)));

    // 3. Writes 2..5 rotate .bak1 -> .bak2 -> .bak3 and drop oldest beyond 3.
    const std::string v2 = "SAVE_VERSION_2_DATA";
    CHECK(write_atomic_with_backups(t, v2.data(), v2.size(), 3, &err));
    CHECK(read_text(target) == v2);
    CHECK(read_text(save_backup_path(t, 1)) == v1);
    CHECK(!fs::exists(save_backup_path(t, 2)));

    const std::string v3 = "SAVE_VERSION_3_DATA";
    CHECK(write_atomic_with_backups(t, v3.data(), v3.size(), 3, &err));
    CHECK(read_text(target) == v3);
    CHECK(read_text(save_backup_path(t, 1)) == v2);
    CHECK(read_text(save_backup_path(t, 2)) == v1);
    CHECK(!fs::exists(save_backup_path(t, 3)));

    const std::string v4 = "SAVE_VERSION_4_DATA";
    CHECK(write_atomic_with_backups(t, v4.data(), v4.size(), 3, &err));
    CHECK(read_text(target) == v4);
    CHECK(read_text(save_backup_path(t, 1)) == v3);
    CHECK(read_text(save_backup_path(t, 2)) == v2);
    CHECK(read_text(save_backup_path(t, 3)) == v1);

    const std::string v5 = "SAVE_VERSION_5_DATA";
    CHECK(write_atomic_with_backups(t, v5.data(), v5.size(), 3, &err));
    CHECK(read_text(target) == v5);
    CHECK(read_text(save_backup_path(t, 1)) == v4);
    CHECK(read_text(save_backup_path(t, 2)) == v3);
    CHECK(read_text(save_backup_path(t, 3)) == v2);
    CHECK(!fs::exists(save_backup_path(t, 4)));

    // 4. Simulated crash / partial temp write never corrupts live save or backups.
    {
        const std::string partial = "PARTIAL_CRASH_WRITE";
        std::ofstream ofs(save_temp_path(t), std::ios::binary | std::ios::trunc);
        ofs.write(partial.data(), static_cast<std::streamsize>(partial.size()));
        ofs.close();
        // Without commit, live save and all three rolling backups remain intact.
        CHECK(read_text(target) == v5);
        CHECK(read_text(save_backup_path(t, 1)) == v4);
        CHECK(read_text(save_backup_path(t, 2)) == v3);
        CHECK(read_text(save_backup_path(t, 3)) == v2);
        // A missing staged file fails commit cleanly without rotating or clobbering.
        CHECK(!commit_staged_save_file((save_dir / "missing.tmp").string(), t, 3, &err));
        CHECK(read_text(target) == v5);
        CHECK(read_text(save_backup_path(t, 1)) == v4);
        fs::remove(save_temp_path(t), ec);
    }

    // 5. Clean restoration from .bak1 (and fallback to .bak2 if .bak1 is absent).
    fs::remove(target, ec);
    CHECK(!fs::exists(target));
    CHECK(find_latest_save_backup(t, 3) == save_backup_path(t, 1));
    CHECK(restore_latest_save_backup(t, 3, &err));
    CHECK(read_text(target) == v4);
    // Backups remain preserved after restore.
    CHECK(read_text(save_backup_path(t, 1)) == v4);
    CHECK(read_text(save_backup_path(t, 2)) == v3);

    fs::remove(target, ec);
    fs::remove(save_backup_path(t, 1), ec);
    CHECK(find_latest_save_backup(t, 3) == save_backup_path(t, 2));
    CHECK(restore_latest_save_backup(t, 3, &err));
    CHECK(read_text(target) == v3);

    fs::remove_all(tmp_dir, ec);
}

void test_save_backup_manager_list_and_reversible_restore() {
    using namespace pocketxp::core;
    using namespace pocketxp::vfs;

    const fs::path tmp_dir = fs::temp_directory_path() / "pxp_save_backup_mgr_test";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    const fs::path save_dir = tmp_dir / "saves" / "rpg_demo";
    fs::create_directories(save_dir, ec);

    const std::string target = (save_dir / "Save1.rxdata").string();
    std::string err;
    CHECK(write_atomic_with_backups(target, "STATE_1", 7, 3, &err));
    CHECK(write_atomic_with_backups(target, "STATE_2", 7, 3, &err));
    CHECK(write_atomic_with_backups(target, "STATE_3", 7, 3, &err));
    CHECK(write_atomic_with_backups(target, "STATE_4_LIVE", 12, 3, &err));

    // Also drop non-save noise files that must be ignored by list_backups.
    {
        std::ofstream(save_dir / "controls.ini") << "preset = standard\n";
        std::ofstream(save_dir / "Save1.rxdata.tmp") << "partial";
        std::ofstream(save_dir / ".pxp_se_99.ogg") << "tmp";
    }

    const auto list1 = SaveBackupManager::list_backups(save_dir.string());
    CHECK(list1.size() == 4);  // Save1.rxdata + .bak1 + .bak2 + .bak3
    if (list1.size() == 4) {
        CHECK(list1[0].filename == "Save1.rxdata" && !list1[0].is_backup && list1[0].backup_slot == 0);
        CHECK(list1[0].size_bytes == 12);
        CHECK(list1[1].filename == "Save1.rxdata.bak1" && list1[1].is_backup && list1[1].backup_slot == 1);
        CHECK(list1[2].filename == "Save1.rxdata.bak2" && list1[2].is_backup && list1[2].backup_slot == 2);
        CHECK(list1[3].filename == "Save1.rxdata.bak3" && list1[3].is_backup && list1[3].backup_slot == 3);
        CHECK(list1[0].mtime_epoch > 0);
    }

    CHECK(!SaveBackupManager::format_timestamp(1704153600LL).empty());
    CHECK(SaveBackupManager::format_size(512) == "512B");
    CHECK(SaveBackupManager::format_size(2048) == "2.0K");

    // Reject path traversal, missing files, and live primary file restore.
    CHECK(!SaveBackupManager::restore_backup(save_dir.string(), "../escape.bak1", &err));
    CHECK(!SaveBackupManager::restore_backup(save_dir.string(), "Save1.rxdata", &err));
    CHECK(!SaveBackupManager::restore_backup(save_dir.string(), "Save9.rxdata.bak1", &err));
    CHECK(read_text(target) == "STATE_4_LIVE");

    // Restore .bak2 (STATE_2): primary becomes STATE_2, prior live is stashed in .pre_restore.bak!
    CHECK(SaveBackupManager::restore_backup(save_dir.string(), "Save1.rxdata.bak2", &err));
    CHECK(read_text(target) == "STATE_2");
    CHECK(read_text(save_dir / "Save1.rxdata.pre_restore.bak") == "STATE_4_LIVE");
    // Original backup remains untouched on disk.
    CHECK(read_text(save_dir / "Save1.rxdata.bak2") == "STATE_2");
    CHECK(!fs::exists(save_dir / "Save1.rxdata.restore.tmp"));

    // Undo the restore by restoring .pre_restore.bak -> primary returns to STATE_4_LIVE!
    const auto list2 = SaveBackupManager::list_backups(save_dir.string());
    CHECK(list2.size() == 5);
    CHECK(list2.back().is_pre_restore && list2.back().filename == "Save1.rxdata.pre_restore.bak");

    CHECK(SaveBackupManager::restore_backup(save_dir.string(), "Save1.rxdata.pre_restore.bak", &err));
    CHECK(read_text(target) == "STATE_4_LIVE");
    CHECK(read_text(save_dir / "Save1.rxdata.pre_restore.bak") == "STATE_2");

    fs::remove_all(tmp_dir, ec);
}

}  // namespace

int main() {
    test_user_config_ini();
    test_atomic_save_rotation_recovery_and_restore();
    test_save_backup_manager_list_and_reversible_restore();
    if (g_failures != 0) {
        std::fprintf(stderr, "USER CONFIG & ATOMIC SAVE TESTS FAILED: %d\n", g_failures);
        return 1;
    }
    std::printf("PASS: test_user_config_and_atomic_save\n");
    return 0;
}
