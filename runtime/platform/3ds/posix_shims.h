/*
 * PocketXP - Clean-room MIT RGSS1 Runtime for Nintendo 3DS
 * POSIX compatibility shims for linking CRuby 3.1.6 with devkitARM/newlib/libctru.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef POCKETXP_PLATFORM_3DS_POSIX_SHIMS_H
#define POCKETXP_PLATFORM_3DS_POSIX_SHIMS_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Optionally initializes 3DS platform services used by the POSIX shims
 * (currently the PS service for hardware CSPRNG backing _getentropy_r).
 * Safe to call multiple times; if not called or if the service is unavailable,
 * _getentropy_r falls back to a monotonic tick-seeded PRNG.
 */
void pxp_posix_shims_init(void);

/*
 * Cleanly shuts down any 3DS platform services opened by pxp_posix_shims_init.
 */
void pxp_posix_shims_exit(void);

#ifdef __cplusplus
}
#endif

#endif /* POCKETXP_PLATFORM_3DS_POSIX_SHIMS_H */
