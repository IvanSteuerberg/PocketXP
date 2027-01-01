// SPDX-License-Identifier: MIT
#include <3ds.h>
#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <vector>

#include "pocketxp/version.hpp"

#if defined(POCKETXP_HAS_RUBY) && POCKETXP_HAS_RUBY
#include "3ds/audio_ndsp.hpp"
#include "3ds/graphics_citro3d.hpp"
#include "3ds/input_3ds.hpp"
#include "pocketxp/ruby/engine.hpp"
#include "sprite2d_embedded.h"

// Enlarge main thread stack for CRuby recursion and Marshal.load on 3DS.
u32 __stacksize__ = 4 * 1024 * 1024;
#endif

namespace {

#if defined(POCKETXP_HAS_RUBY) && POCKETXP_HAS_RUBY
constexpr const char* kBootPxpPath = "sdmc:/3ds/pocketxp/boot.pxp";
constexpr const char* kGamesDir = "sdmc:/3ds/pocketxp/games";
constexpr const char* kSavesDir = "sdmc:/3ds/pocketxp/saves";

std::string lower_ext(const std::string& name) {
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return {};
    std::string ext = name.substr(dot);
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return ext;
}

bool file_exists(const char* path) {
    struct stat st{};
    return ::stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

struct GameEntry {
    std::string label;
    std::string path;
    bool is_archive = false;
};

std::vector<GameEntry> scan_games_dir(const char* dir_path) {
    std::vector<GameEntry> entries;
    DIR* dir = ::opendir(dir_path);
    if (!dir) return entries;
    while (const dirent* ent = ::readdir(dir)) {
        const std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        const std::string full = std::string(dir_path) + "/" + name;
        struct stat st{};
        if (::stat(full.c_str(), &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            const std::string ext = lower_ext(name);
            if (ext == ".pxp" || ext == ".rgssad" || ext == ".rgss3a") {
                entries.push_back({name, full, true});
            }
        } else if (S_ISDIR(st.st_mode)) {
            entries.push_back({name + "/", full, false});
        }
    }
    ::closedir(dir);
    std::sort(entries.begin(), entries.end(),
              [](const GameEntry& a, const GameEntry& b) { return a.label < b.label; });
    return entries;
}

std::string run_game_picker(const std::vector<GameEntry>& entries) {
    consoleInit(GFX_TOP, nullptr);
    std::size_t selected = 0;
    bool dirty = true;

    while (aptMainLoop()) {
        hidScanInput();
        const u32 k_down = hidKeysDown();
        if (k_down & KEY_START) {
            return {};
        }
        if (!entries.empty()) {
            if ((k_down & KEY_DOWN) && selected + 1 < entries.size()) {
                ++selected;
                dirty = true;
            }
            if ((k_down & KEY_UP) && selected > 0) {
                --selected;
                dirty = true;
            }
            if (k_down & KEY_A) {
                return entries[selected].path;
            }
        }

        if (dirty) {
            std::printf("\x1b[2J\x1b[H");
            std::printf("========================================\n");
            std::printf("  %s %s (%s)\n",
                        pocketxp::kProjectName,
                        pocketxp::kVersionString,
                        pocketxp::kMilestone);
            std::printf("  D-Pad: Select   A: Launch   START: Exit\n");
            std::printf("========================================\n\n");
            if (entries.empty()) {
                std::printf("No games found in:\n  %s\n\n", kGamesDir);
                std::printf("Copy a .pxp archive or game folder there,\n");
                std::printf("or place a default archive at:\n  %s\n", kBootPxpPath);
            } else {
                const std::size_t max_rows = 16;
                const std::size_t start = (selected >= max_rows) ? (selected - max_rows + 1) : 0;
                const std::size_t end = std::min(entries.size(), start + max_rows);
                for (std::size_t i = start; i < end; ++i) {
                    std::printf("%s %s\n", (i == selected) ? ">" : " ", entries[i].label.c_str());
                }
            }
            dirty = false;
        }

        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
    return {};
}
#endif

}  // namespace

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    osSetSpeedupEnable(true);
    gfxInitDefault();

#if defined(POCKETXP_HAS_RUBY) && POCKETXP_HAS_RUBY
    ::mkdir("sdmc:/3ds/pocketxp", 0755);
    ::mkdir(kGamesDir, 0755);
    ::mkdir(kSavesDir, 0755);

    std::string chosen_game;
    if (file_exists(kBootPxpPath)) {
        chosen_game = kBootPxpPath;
    } else {
        const auto games = scan_games_dir(kGamesDir);
        chosen_game = run_game_picker(games);
        if (chosen_game.empty()) {
            gfxExit();
            return 0;
        }
    }

    // Tear down console framebuffer cleanly before citro3d takes over display outputs.
    gfxExit();
    gfxInitDefault();

    pocketxp::platform::n3ds::GraphicsCitro3DBackend gfx(kSprite2dShbin_data, kSprite2dShbin_size);
    pocketxp::platform3ds::AudioNdsp audio;
    pocketxp::platform3ds::Input3ds input;

    pocketxp::ruby::EngineOptions opts;
    opts.game_path = chosen_game;
    opts.save_dir = kSavesDir;
    opts.argv0 = "pocketxp";
    opts.on_frame = [](std::uint64_t) {
        if (!aptMainLoop()) {
            std::exit(0);
        }
    };

    pocketxp::ruby::CRubyVm vm;
    pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
    std::string err;
    if (!engine.init(vm, &err)) {
        gfxExit();
        gfxInitDefault();
        consoleInit(GFX_TOP, nullptr);
        std::printf("PocketXP init failed:\n%s\n\nPress START to exit.\n", err.c_str());
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & KEY_START) break;
            gfxFlushBuffers();
            gfxSwapBuffers();
            gspWaitForVBlank();
        }
        gfxExit();
        return 1;
    }

    const auto run = engine.boot_and_run_scripts();
    engine.shutdown();

    if (!run.ok) {
        gfxExit();
        gfxInitDefault();
        consoleInit(GFX_TOP, nullptr);
        std::printf("Ruby Error (%s):\n%s\n\n",
                    run.error_class.c_str(), run.error_message.c_str());
        for (std::size_t i = 0; i < run.backtrace.size() && i < 8; ++i) {
            std::printf("  %s\n", run.backtrace[i].c_str());
        }
        std::printf("\nPress START to exit.\n");
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & KEY_START) break;
            gfxFlushBuffers();
            gfxSwapBuffers();
            gspWaitForVBlank();
        }
        gfxExit();
        return 1;
    }

    gfxExit();
    return 0;
#else
    consoleInit(GFX_TOP, nullptr);

    bool is_new_3ds = false;
    const Result model_res = APT_CheckNew3DS(&is_new_3ds);
    const char* model_name = R_SUCCEEDED(model_res)
                                 ? (is_new_3ds ? "New 3DS" : "Old 3DS")
                                 : "Unknown";

    const unsigned long long linear_free_bytes =
        static_cast<unsigned long long>(linearSpaceFree());
    const double linear_free_mib =
        static_cast<double>(linear_free_bytes) / (1024.0 * 1024.0);

    std::printf("========================================\n");
    std::printf("  %s %s (%s)\n",
                pocketxp::kProjectName,
                pocketxp::kVersionString,
                pocketxp::kMilestone);
    std::printf("  %s\n", pocketxp::kProjectDescription);
    std::printf("========================================\n\n");
    std::printf("Target      : %s\n", pocketxp::kBuildTarget);
    std::printf("Build Type  : %s\n", pocketxp::kBuildType);
    std::printf("Model       : %s\n", model_name);
    std::printf("Ruby VM     : Disabled (POCKETXP_HAS_RUBY=0)\n");
    std::printf("Linear Free : %llu bytes (%.2f MiB)\n",
                linear_free_bytes,
                linear_free_mib);
    std::printf("\nPress START to exit.\n");

    while (aptMainLoop()) {
        hidScanInput();
        const u32 k_down = hidKeysDown();
        if ((k_down & KEY_START) != 0) {
            break;
        }

        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }

    gfxExit();
    return 0;
#endif
}
