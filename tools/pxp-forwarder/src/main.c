/* SPDX-License-Identifier: MIT
 * PocketXP Clean-Room Nintendo 3DS Home Menu Forwarder Stub.
 *
 * Writes the embedded target game path to sdmc:/3ds/pocketxp/next_boot.txt and
 * performs an APT application jump directly to the installed PocketXP .cia
 * (default TitleID 0x000400000050C000) with a PXPBOOT1 deliver-arg payload.
 *
 * The static `g_forwarder_config` block starts with magic "PXPFWD01" so
 * tools/pxp-forwarder/build_forwarder.py can stamp target game paths either at
 * compile time (-DPXP_FORWARDER_GAME_PATH=...) or by patching a prebuilt ELF.
 */

#include <3ds.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#ifndef PXP_FORWARDER_GAME_PATH
#define PXP_FORWARDER_GAME_PATH "sdmc:/3ds/pocketxp/boot.pxp"
#endif

#ifndef PXP_FORWARDER_TITLE
#define PXP_FORWARDER_TITLE "PocketXP Game"
#endif

#ifndef PXP_TARGET_TITLE_ID
#define PXP_TARGET_TITLE_ID 0x000400000050C000ULL
#endif

#define PXP_NEXT_BOOT_PATH "sdmc:/3ds/pocketxp/next_boot.txt"
#define PXP_DELIVER_MAGIC "PXPBOOT1"

typedef struct {
    char magic[8];
    uint32_t version;
    uint32_t reserved;
    uint64_t target_title_id;
    char game_path[512];
    char display_title[128];
} PxpForwarderConfig;

/* Keep volatile + used so the linker never strips or constant-folds the patchable block. */
__attribute__((used)) static volatile PxpForwarderConfig g_forwarder_config = {
    {'P', 'X', 'P', 'F', 'W', 'D', '0', '1'},
    1U,
    0U,
    (uint64_t)PXP_TARGET_TITLE_ID,
    PXP_FORWARDER_GAME_PATH,
    PXP_FORWARDER_TITLE,
};

static void copy_volatile_str(char* dst, size_t dst_cap, const volatile char* src) {
    if (!dst || dst_cap == 0) return;
    size_t i = 0;
    for (; i + 1 < dst_cap; ++i) {
        char ch = src[i];
        dst[i] = ch;
        if (ch == '\0') return;
    }
    dst[dst_cap - 1] = '\0';
}

static int write_next_boot_file(const char* game_path) {
    mkdir("sdmc:/3ds", 0755);
    mkdir("sdmc:/3ds/pocketxp", 0755);

    FILE* fp = fopen(PXP_NEXT_BOOT_PATH, "wb");
    if (!fp) {
        return 0;
    }
    const size_t len = strlen(game_path);
    const int ok = (fwrite(game_path, 1, len, fp) == len) &&
                   (fputc('\n', fp) != EOF) &&
                   (fflush(fp) == 0);
    if (fclose(fp) != 0 || !ok) {
        remove(PXP_NEXT_BOOT_PATH);
        return 0;
    }
    return 1;
}

static void show_error_screen(const char* title,
                              const char* game_path,
                              uint64_t target_tid,
                              Result rc) {
    consoleInit(GFX_TOP, NULL);
    printf("==============================================\n");
    printf("  POCKETXP HOME MENU FORWARDER\n");
    printf("==============================================\n\n");
    printf("  Game   : %.34s\n", title);
    printf("  Target : %.34s\n\n", game_path);
    printf("  [!] Unable to launch PocketXP runtime.\n\n");
    printf("  Please install pocketxp.cia on this console\n");
    printf("  first (via FBI or Universal-Updater).\n\n");
    printf("  Expected TitleID : %016llX\n", (unsigned long long)target_tid);
    printf("  APT Result Code  : 0x%08lX\n\n", (unsigned long)rc);
    printf("  Press START or B to return to Home Menu.\n");

    while (aptMainLoop()) {
        hidScanInput();
        const u32 kd = hidKeysDown();
        if (kd & (KEY_START | KEY_B | KEY_A)) {
            break;
        }
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
}

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    gfxInitDefault();

    char game_path[512];
    char title[128];
    const uint64_t target_tid = g_forwarder_config.target_title_id;
    copy_volatile_str(game_path, sizeof(game_path), g_forwarder_config.game_path);
    copy_volatile_str(title, sizeof(title), g_forwarder_config.display_title);

    /* Write one-shot next_boot.txt fallback before jumping. */
    (void)write_next_boot_file(game_path);

    /* Build structured APT deliver-arg envelope: "PXPBOOT1\0<game_path>\0". */
    uint8_t deliver_buf[0x300];
    uint8_t hmac[0x20];
    memset(deliver_buf, 0, sizeof(deliver_buf));
    memset(hmac, 0, sizeof(hmac));
    memcpy(deliver_buf, PXP_DELIVER_MAGIC, 8);
    deliver_buf[8] = '\0';
    const size_t path_len = strlen(game_path);
    const size_t max_copy = sizeof(deliver_buf) - 10;
    const size_t copy_len = (path_len < max_copy) ? path_len : max_copy;
    memcpy(deliver_buf + 9, game_path, copy_len);
    deliver_buf[9 + copy_len] = '\0';

    Result rc = APT_PrepareToDoApplicationJump(0, target_tid, MEDIATYPE_SD);
    if (R_SUCCEEDED(rc)) {
        rc = APT_DoApplicationJump(deliver_buf, 10 + copy_len, hmac);
        if (R_SUCCEEDED(rc)) {
            /* Yield until APT completes the chainload transition. */
            while (aptMainLoop()) {
                gspWaitForVBlank();
            }
            gfxExit();
            return 0;
        }
    }

    /* Jump failed (PocketXP .cia likely not installed): remove next_boot.txt so no stale file stays. */
    remove(PXP_NEXT_BOOT_PATH);
    show_error_screen(title, game_path, target_tid, rc);

    gfxExit();
    return 0;
}
