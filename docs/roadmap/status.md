---
type: Status
title: Implementation Status and Agent Handoff
description: Live progress snapshot, verified build/benchmark metrics, active branches, and next steps for seamless handoff across agents.
tags: [status, handoff, milestones, metrics, ci]
status: draft
generated: { by: "antigravity/pocketxp-coordinator", at: "2027-01-01T19:06:00Z" }
sources:
  - id: milestones
    resource: ./milestones.md
    title: Project Milestones (M0–M6)
  - id: hardware-3ds
    resource: ../architecture/hardware-3ds.md
    title: Nintendo 3DS Hardware Reference
---

# New 3DS boot handoff (2027-01-02)

The previous emulator run reached frame 90, then terminated during a packed texture load. The last asset needed a 1 MiB page while the allocation probe succeeded at only 768 KiB, despite 12.9 MiB free in the heap. This is consistent with fragmentation. The metrics below describe earlier builds.

The candidate uses 2 MiB of stack and a 16 MiB linear heap. For packed textures of at least 256 KiB, the bitmap retains descriptors and reloads from the mounted archive. A single-page texture uploads from the initial scratch buffer. CPU reads, copy-on-write and evicted GPU handles can reload the payload. On 3DS, CPU reads first try the live texture's linear memory. For compressed grids the metadata scan validates the full block using a 64 KiB history window and an 8 KiB input buffer. Loading one page then replays the compressed prefix through that page. This bounds scratch space but repeated cache misses on later pages may still be costly.

Blits from a packed bitmap now snapshot the clipped source bounds before writing. A partial page only converts the overlapping 8x8 tiles to RGBA. A large downscale can still span most of the source, and mutating a packed bitmap still needs the full RGBA image. Check clipped copies, page seams and self-overlap in the host graphics suite.

Before integration, rebuild the host and run CTest, then build both 3DS configurations. Use the full Ruby-enabled binary for the 450-frame autorun. Check for `POCKETXP_3DS_LIVE_DONE ok=1 frames=450`, inspect the captured frame for missing textures, and compare heap, linear memory and eviction counts at frames 90, 120 and 420. The candidate has not yet passed this gate.

# Current Milestone Status

Branch `dev` hosts the active integrated codebase (`main` remains at the clean repository initialization commit until maintainer review/merge).[^milestones]

| Milestone | Status | Key Deliverables Merged on `dev` |
| :--- | :--- | :--- |
| **M0 — Toolchain & CRuby 3DS** | Issues #1 & #2 closed; #3 bench verified on Azahar (threading investigation in `wip/m0-bench`) | `docker/Dockerfile.3ds` (`pocketxp-dev:latest`), dual CMake (`host` + `3ds`), GitHub Actions CI, `scripts/build-ruby-3ds.sh` (static CRuby 3.1.6 ARMv6K VFPv2 hard-float + `d8-d15` coroutine patch + `posix_shims.c`). |
| **M1 — PAL Contracts, Core, VFS & CRuby Engine** | Merged & green (`10/10` CTest) | Frozen PAL interfaces, `Table`/`Color`/`Tone`/`Rect`/`Font` (`Marshal 4.8`), `mkxp.json`/`Game.ini`, `LooseDirVfs` (fast `d_type`), `RgssadVfs` (v1 + v3), `PxpArchiveVfs` (`.pxp` v1, 16B 2D `TEX_PICA`, 3DS memory bounds), embedded CRuby 3.1 RGSS1 + `mkxp-z` C-API bindings, E2E synthetic game test. |
| **M2 — Graphics (`citro3d` + Host)** | Merged & green | 2D-paged hybrid `Bitmap` (PNG/BMP/GIF + FreeType2 + embedded fallback font + copy-on-write `TEX_PICA`), RGSS1 Scene Graph (`Viewport`, `Sprite`, `Plane`, `Tilemap` w/ 48-pattern autotiles, `Window`, `GraphicsContext`), `GraphicsCitro3DBackend` (PICA200 6-stage TEV + `sprite2d.v.pica`), `GraphicsHeadlessBackend`. |
| **M3 — Audio (`ndsp`) & Input** | Merged & green | Core 2 `AudioNdspBackend` (24 HW voices, DSP-ADPCM + Tremor OGG + WAV + `LOOPSTART`/`LOOPLENGTH`), `Input3dsBackend` (HID + bottom-screen touch-to-mouse + `swkbd`), deterministic host headless backends. |
| **M4 — Compatibility Layer** | Merged & iterating | `Win32ShimDispatcher` (`user32`, `kernel32`, `gdi32`, `winmm`, `shell32`, `ole32`, `msvcrt`), lexer-aware `Ruby18Rewriter`, `rgss1_preload.rb` (full RGSS1 `RPG::*` hierarchy), `module MKXP`, CRLF/`invalid multibyte escape`/`Invalid next` fallbacks. |
| **M5 — PC Packer (`pxp-pack`)** | Merged & verified at scale | Multi-threaded C++17 CLI emitting FAT32-safe `.pxp` v1 containers (LZ4-compressed 2D-paged `TEX_PICA`, native MIT `ETC1`/`ETC1A4` & `RGBA5551`/`RGBA4444` Morton swizzle, native MIT DSP-ADPCM encoder at ~63 dB SNR, `--audio-mode hybrid`). |
| **M6 — Profiling, UX & Release** | Pending | 3DS game picker UI scaffolded in `main_3ds.cpp`; on-device profiler overlay, scaling toggles, and `.cia` packaging remain. |

# Verified Metrics Snapshot

* **CRuby 3.1.6 on emulated New 3DS (Azahar `2127.1.1`, `System_IsNew3ds: true`):**[^hardware-3ds]
  * Baseline footprint: **`17.78 MiB`** (`5.70 MiB` image + `4.00 MiB` stack + `8.08 MiB` Ruby arena) — passes `<25 MiB` target.
  * `ruby_init`: `152 ms` · `Init_enc`: `273 ms` · `yarv_dispatch_50k`: `105 ms` · `gc_churn_50k`: `164 ms` · `zlib_inflate_128k`: `6 ms`.
  * Playable full 3DS binary (`pocketxp.3dsx` with CRuby 3.1.6 + `citro3d` + `ndsp`): **`7.4 MiB`** (`0` undefined symbols).
* **Host CI & Unit/Integration Suite (`pocketxp-dev:latest` & GitHub Actions):**
  * `10/10` CTest suites passing (`pocketxp_vfs`, `pocketxp_graphics`, `pocketxp_audio_input`, `pocketxp_pxp_pack`, `pocketxp_version_smoke`, `pocketxp_host_cli_smoke`, `pocketxp_rgss_values`, `pocketxp_mkxp_config`, `pocketxp_compat`, `pocketxp_ruby_rgss_e2e`).
* **Large-Project `pxp-pack` Benchmark (17,399 files, 644 MB input):**
  * Packed in `84.7 s` (`8` threads) to **`1.34 GiB`** (`fat32_limit_exceeded: false`); `8.97 GB` of Morton-swizzled 16-bit texture pages compressed `9.6×` with LZ4 (`891 MB`), plus `2,433` DSP-ADPCM SE/ME assets.

# Immediate Next Tasks (for Continuing Agents)

1. **Resolve 3DS `Thread.new` heap anomaly (`wip/m0-bench`):** On emulated New 3DS, `Thread.new { 42 }.value` succeeds (`42`), but `mallinfo()` reports heap corruption immediately after Ruby thread teardown (`libctru` `pthread_create` stack alloc/free or `newlib` `__malloc_lock` interaction). Diagnose in `runtime/platform/3ds/posix_shims.c` / `third_party/patches/ruby-3.1.6/0003-*`, rebuild `libruby-static.a`, verify `=== POCKETXP_M0_BENCH_DONE failures=0 ===`, merge to `dev`, and close Issue #3.
2. **Drive RGSS1 / `mkxp-z` compatibility to full title-screen rendering:** Iterate host `--game <dir_or_pxp> --max-frames N --dump-frame out.png` against large RGSS1 projects (kept strictly outside the repository), adding missing generic RGSS1/`mkxp-z` APIs and synthetic regression tests in `tests/integration/test_ruby_rgss_e2e.cpp`.
3. **End-to-end 3DS visual verification in Azahar:** Copy a `.pxp` bundle to `sdmc:/3ds/pocketxp/boot.pxp`, launch full `pocketxp.3dsx` (built with `-DPOCKETXP_ENABLE_3DS_RUBY=ON`) in Azahar New 3DS mode, verify `citro3d` rendering, `ndsp` audio, and touch-to-mouse controls.
4. **Milestone 6 polish:** On-device FPS/memory/GC profiler overlay, top-screen scaling modes, per-game save isolation, and optional `.cia` packaging.

[^milestones]: Project Milestones (M0–M6)
[^hardware-3ds]: Nintendo 3DS Hardware Reference
