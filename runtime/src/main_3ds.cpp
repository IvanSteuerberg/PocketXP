// SPDX-License-Identifier: MIT
#include <3ds.h>

#include <cstdio>

#include "pocketxp/version.hpp"

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    gfxInitDefault();
    consoleInit(GFX_TOP, nullptr);

    osSetSpeedupEnable(true);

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
}
