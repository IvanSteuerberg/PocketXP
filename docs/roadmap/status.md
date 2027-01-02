---
type: Status
title: Implementation Status and Agent Handoff
description: Live progress snapshot, verified build/benchmark metrics, active branches, and next steps for seamless handoff across agents.
tags: [status, handoff, milestones, metrics, ci]
status: active
generated: { by: "antigravity/pocketxp-coordinator", at: "2027-01-02T07:08:00Z" }
sources:
  - id: milestones
    resource: ./milestones.md
    title: Project Milestones (M0–M6)
  - id: hardware-3ds
    resource: ../architecture/hardware-3ds.md
    title: Nintendo 3DS Hardware Reference
  - id: graphics-pipeline
    resource: ../architecture/graphics-pipeline.md
    title: Graphics Pipeline Specification
  - id: rgss1-compat
    resource: ../specs/rgss1-compatibility.md
    title: RGSS1 and Compatibility Contract
---

# Current Milestone Status

Branch `dev` hosts the active integrated codebase (`main` remains at the clean repository initialization commit until maintainer review/merge).[^milestones]

| Milestone | Status | Key Deliverables Merged on `dev` |
| :--- | :--- | :--- |
| **M0 — Toolchain & CRuby 3DS** | **Complete** (Issues #1, #2, #3 closed) | `docker/Dockerfile.3ds` (`pocketxp-dev:latest` incl. `ffmpeg`), dual CMake (`host` + `3ds`), GitHub Actions CI (`docs-okf` + `check-repo-hygiene.py`, `build-host`, `build-3ds` w/ `dkp-pacman` retry), static CRuby 3.1.6 ARMv6K VFPv2 hard-float (`scripts/build-ruby-3ds.sh`, `d8-d15` coroutine patch, 1 MiB `pthread_attr_setstacksize` fix for 3DS `Thread.new`, `posix_shims.c`). |
| **M1 — PAL Contracts, Core, VFS & CRuby Engine** | **Complete** (`10/10` CTest green) | Frozen PAL interfaces, `Table`/`Color`/`Tone`/`Rect`/`Font` (`Marshal 4.8`), `mkxp.json`/`Game.ini`, `LooseDirVfs` (fast `d_type`), `RgssadVfs` (v1 + v3), `PxpArchiveVfs` (`.pxp` v1, `read_slice` O(1) streaming, 16B 2D `TEX_PICA`), `VfsReadStream` (16 KiB read-ahead, `each_byte`/`each_line`/`readline`/`readlines`), archive-mode relative save overlay, embedded CRuby 3.1 RGSS1 + `mkxp-z` C-API bindings. |
| **M2 — Graphics (`citro3d` + Host)** | **Complete & visually verified** | 2D-paged hybrid `Bitmap` (PNG/BMP/GIF + FreeType2 w/ unclipped glyph descenders + bounded 64 KiB sliding-window LZ4 page streaming `lz4::WindowReader` + descriptor-only `>=256 KiB` `TEX_PICA` loading via `PackedPageLoader` + CPU-visible linear texture reuse `packed_texture_data` + clipped 8×8 tile `decode_region`/`blt`/`stretch_blt` + `texture_alive()` LRU re-upload), zero-alloc RGSS1 Scene Graph (reused scratch buffers, root/`Viewport` Z-interleaving, `Viewport#color` overlay, `Sprite#pattern` & `src_rect` preservation, `Tilemap#flash_data` 12-bit RGB444 pulsing overlay & 48-pattern autotiles, `Window` tiled borders & 4-edge cursor frame), `GraphicsCitro3DBackend` (PICA200 6-stage TEV w/ mixed-sign Tone+Color, quad batching + scissor/state deduplication + per-batch VBO cache flush, top-down ortho + bottom-origin scissor, deferred `C3D_FrameSync` texture deletes, 2 MiB headroom floor, 512×256 `RGBA5551` bottom HUD), `GraphicsHeadlessBackend`. |
| **M3 — Audio (`ndsp`) & Input** | **Complete** | Core 2 `AudioNdspBackend` (24 HW voices, DSP-ADPCM w/ frame-aligned `seek_sample` + Tremor OGG w/ 64-bit loop clamping & `OV_HOLE` retry cap + WAV, 15 ms deferred `linearFree` for both cached & owned SE DMA safety, atomic telemetry), `Input3dsBackend` (HID + bottom-screen touch-to-mouse w/ HUD touch block rect + `swkbd`), host deterministic CLI (`--save-dir`, `--press start-end:btn`, `--text frame:str`, `--profile`). |
| **M4 — Compatibility Layer** | **Complete** (full gameplay loop verified) | `Win32ShimDispatcher` (`user32`, `kernel32`, `gdi32`, `winmm`, `shell32` incl. `SHGetKnownFolderPath` UTF-16LE synthetic handle + `RtlMoveMemory` + `CoTaskMemFree` + `SHGetFolderPathW`, `advapi32` incl. `GetUserNameA/W`, `ole32`, `msvcrt`), lexer-aware `Ruby18Rewriter` (1.8 header colons, ivar block params, top-level `proc { return }` -> `lambda`), `rgss1_preload.rb` (`LegacyByte`, C-level `String#[]` preserving `$~`, `Kernel.respond_to?`, `IO` -> `StringIO`/`VfsReadStream` mixin mirroring, `RPG::*` & `RPG::Cache`, `MKXP`, offline `HTTPLite`), UTF-8 Marshal re-tagging, CRLF/encoding/`Invalid next` fallbacks. |
| **M5 — PC Packer (`pxp-pack`)** | **Complete & verified at scale** | Multi-threaded C++17 CLI emitting FAT32-safe `.pxp` v1 containers (LZ4 2D-paged `TEX_PICA`, O(1) solid/transparent `ETC1`/`ETC1A4` fast paths, `RGBA5551`/`RGBA4444` Morton swizzle, native MIT DSP-ADPCM encoder at ~63 dB SNR, `--audio-mode hybrid` w/ `.mp3 -> .ogg` via `ffmpeg`, `--inspect`, `--verify`, `--quiet`). |
| **M6 — Live 3DS UX, Profiling & Release** | **In Progress** (playable `.3dsx` ready) | Playable full 3DS `.3dsx` (`scripts/build-3ds-full.sh`, `2 MiB` stack + `22 MiB` linear heap), interactive bottom-screen HUD/control deck (`FIT/FULL`, `SMOOTH/SHARP`, `T:ABS/T:REL`, `HIDE`, `EXIT`, `SELECT`/`L+R+SELECT`/`L+R+START`), per-game save isolation (`sdmc:/3ds/pocketxp/saves/<slug>/`), structured `sdmc:/pocketxp_3ds.log`. Remaining: real New 3DS/2DS XL hardware pass (`dspfirm.cdc`), ADPCM SE LRU cache, HUD turbo toggle, `.cia` packaging, and v0.1.0 release notes. |

# Verified Metrics Snapshot

* **CRuby 3.1.6 M0 Benchmark on emulated New 3DS (`System_IsNew3ds: true`, Issue #3 closed):**[^hardware-3ds]
  * Result: **`36 passed, 0 failed`** (`8,301 ms`, `0` stderr, `0` fatal/unmapped memory faults, `ruby_cleanup rc=0`).
  * Baseline footprint: **`17.78 MiB`** (`<25 MiB` target PASS); `ruby_init` `137 ms`, `threads_mutex_queue_cv` `57 ms` (`17.00 MiB` peak -> `12.68 MiB` post-GC).
* **Live Emulated New 3DS Visual & Runtime QA:**[^graphics-pipeline]
  * Synthetic `boot.pxp`: **`ok=1 frames=60 fps=23.86 linear_free=16.57M heap_used=9.78M vram_free=2.45M`**; pixel-accurate top-down PICA200 framebuffer verified via `sdmc:/pocketxp_3ds_frame.png`.
  * Heavy multi-thousand-asset `.pxp` (`1.34 GiB`, `17,399` entries, `330` scripts, tested strictly outside git): **`ok=1 frames=450 fps=56.60`** (sustained `57.4–59.5 FPS`, `11–17 ms/frame` at frames `100..450`), **`ev=0`** (`22` active textures, `13.64/18.46 MiB`), `linear_free=5.55 MiB`, `heap=74.14/81.36 MiB`, `vram_free=3.84 MiB`, `vbo_ovf=0`, all composited layers visually verified pixel-accurate.
  * Full 3DS binary (`pocketxp.3dsx`, `POCKETXP_ENABLE_3DS_RUBY=ON`): **`7.5 MiB`** (`0` warnings, `0` undefined symbols). CI binary (`RUBY=OFF`): **`161 KiB`**.
* **Host CI, Hygiene & Profiling (`pocketxp-dev:latest` & GitHub Actions):**
  * `scripts/validate-okf-docs.py` (`13` Markdown files) + `scripts/check-repo-hygiene.py` (`151` tracked files, verifying `rgss1_preload.rb` <-> `rgss1_preload.hpp` byte parity, LF endings, zero forbidden assets).
  * `10/10` CTest suites passing in ~`1.0 s` with zero compiler warnings.
  * Host `--profile` benchmark on a heavy multi-thousand-asset `.pxp` project (tested strictly outside git): `init_ms=27.44`, `boot_ms=377.31`, `avg_frame_ms=15.69`, `peak_rss_mb=164.22`, full loop verified (title -> new game -> naming -> overworld -> pause menu -> save -> reboot -> load screen -> continue).
* **PC Packer (`pxp-pack`) Benchmarks:**
  * Large 17,399-file project (`644 MB` input): packed in `84.7 s` (`8` threads) to **`1.34 GiB`** (`fat32_limit_exceeded: false`); verified clean with `--inspect --verify`.
  * `ETC1` / `ETC1A4` fast paths: **`895,985 blocks/s`** (`54.7 MB/s`), `64.94 dB` solid palette PSNR, `38.44 dB` `ETC1` / `39.45 dB` `ETC1A4` gradient PSNR.

# Next Steps & Seamless Agent Handoff

Any continuing engineer or AI coding agent can pick up directly from branch **`dev`**:

1. **Real New 3DS / New 2DS XL Hardware Validation:**
   - Copy the rebuilt `pocketxp.3dsx` (from `scripts/build-3ds-full.sh`) to `sdmc:/3ds/pocketxp/pocketxp.3dsx` and a `.pxp` bundle to `sdmc:/3ds/pocketxp/games/` (or `boot.pxp`), with `sdmc:/3ds/dspfirm.cdc` present for `ndsp` audio.
   - Measure real-hardware frame pacing, FCRAM headroom (verifying the post-upload `packed_pages` release + `VfsReadStream` 16 KiB read-ahead under sustained gameplay), save/reload persistence on SD card, and audio latency.
2. **Additional RGSS1 / `mkxp-z` Compatibility Edge Cases:**[^rgss1-compat]
   - Audit extended `Sprite#wave_*` PICA200 horizontal-strip rendering, custom bitmap mask `Graphics.transition` edge cases, and `Audio` BGM/ME ducking/resume across long sessions, adding 100% synthetic unit/E2E tests in `tests/`.
3. **Optional MIDI Offline Rendering in `pxp-pack`:**
   - Evaluate optional permissively licensed offline MIDI-to-PCM rendering (e.g., TinySoundFont / FluidSynth when user supplies their own SoundFont) before DSP-ADPCM encoding.
4. **Milestone 6 Packaging & v0.1.0 Release:**
   - Add optional `.cia` packaging (`makerom` / `bannertool` with extended memory flags for Old 3DS compatibility where feasible), finalize user-facing documentation, and prepare PR from `dev` -> `main`.

[^milestones]: Project Milestones (M0–M6)
[^hardware-3ds]: Nintendo 3DS Hardware Reference
[^graphics-pipeline]: Graphics Pipeline Specification
[^rgss1-compat]: RGSS1 and Compatibility Contract
