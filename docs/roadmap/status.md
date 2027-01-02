---
type: Status
title: Implementation Status and Agent Handoff
description: Live progress snapshot, verified build/benchmark metrics, active branches, and next steps for seamless handoff across agents.
tags: [status, handoff, milestones, metrics, ci]
status: active
generated: { by: "antigravity/pocketxp-coordinator", at: "2027-01-02T08:03:00Z" }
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
| **M3 — Audio (`ndsp`) & Input** | **Complete** | Core 2 `AudioNdspBackend` (24 HW voices, DSP-ADPCM w/ frame-aligned `seek_sample` + unified PCM16/ADPCM SE LRU cache w/ Core 0 key mirror & miss telemetry + Tremor OGG w/ 64-bit loop clamping & `OV_HOLE` retry cap + WAV, 15 ms deferred `linearFree` for both cached & owned SE DMA safety, `(path, size)` FNV-1a archive SE temp LRU + double-buffered BGM/BGS/ME temp slots, atomic telemetry), `Input3dsBackend` (HID + bottom-screen touch-to-mouse w/ HUD touch block rect + `swkbd`), host deterministic CLI (`--save-dir`, `--press start-end:btn`, `--text frame:str`, `--profile`). |
| **M4 — Compatibility Layer** | **Complete** (full gameplay loop verified) | `Win32ShimDispatcher` (`user32`, `kernel32`, `gdi32`, `winmm`, `shell32` incl. `SHGetKnownFolderPath` UTF-16LE synthetic handle + `RtlMoveMemory` + `CoTaskMemFree` + `SHGetFolderPathW`, `advapi32` incl. `GetUserNameA/W`, `ole32`, `msvcrt`), lexer-aware `Ruby18Rewriter` (1.8 header colons, ivar block params, top-level `proc { return }` -> `lambda`), `rgss1_preload.rb` (`LegacyByte`, C-level `String#[]` preserving `$~`, `Kernel.respond_to?`, `IO` -> `StringIO`/`VfsReadStream` mixin mirroring, `RPG::*` & `RPG::Cache`, `MKXP`, offline `HTTPLite`), UTF-8 Marshal re-tagging, CRLF/encoding/`Invalid next` fallbacks. |
| **M5 — PC Packer (`pxp-pack`)** | **Complete & verified at scale** | Multi-threaded C++17 CLI emitting FAT32-safe `.pxp` v1 containers (LZ4 2D-paged `TEX_PICA`, O(1) solid/transparent `ETC1`/`ETC1A4` fast paths, `RGBA5551`/`RGBA4444` Morton swizzle, native MIT DSP-ADPCM encoder at ~63 dB SNR, `--audio-mode hybrid` w/ `.mp3 -> .ogg` via `ffmpeg`, optional offline MIDI SoundFont rendering via `--soundfont <path.sf2>` / `mkxp.json` `midiSoundFont` + `fluidsynth` subprocess, `--inspect`, `--verify`, `--quiet`). |
| **M6 — Live 3DS UX, Profiling & Release** | **In Progress** (playable `.3dsx` ready) | Playable full 3DS `.3dsx` (`scripts/build-3ds-full.sh`, `2 MiB` stack + `22 MiB` linear heap), interactive 6-button bottom-screen HUD/control deck (`FIT/FULL`, `SMOOTH/SHARP`, `1X/2X` turbo frame-skip, `T:ABS/T:REL`, `HIDE`, `EXIT`, `SELECT`/`L+R+SELECT`/`L+R+Y`/`L+R+START`), `.cia` packaging scaffolding (`packaging/3ds/pocketxp.rsf` + `scripts/build-3ds-cia.sh`), per-game save isolation (`sdmc:/3ds/pocketxp/saves/<slug>/`), structured `sdmc:/pocketxp_3ds.log`. Remaining: `aptHook` sleep/lid/HOME lifecycle & FPS smoothing fix in `main_3ds.cpp`, `dspfirm.cdc` hint, `.cia` `makerom`/`bannertool` integration, real New 3DS/2DS XL hardware pass, and v0.1.0 release notes. |

# Verified Metrics Snapshot

* **CRuby 3.1.6 M0 Benchmark on emulated New 3DS (`System_IsNew3ds: true`, Issue #3 closed):**[^hardware-3ds]
  * Result: **`36 passed, 0 failed`** (`8,301 ms`, `0` stderr, `0` fatal/unmapped memory faults, `ruby_cleanup rc=0`).
  * Baseline footprint: **`17.78 MiB`** (`<25 MiB` target PASS); `ruby_init` `137 ms`, `threads_mutex_queue_cv` `57 ms` (`17.00 MiB` peak -> `12.68 MiB` post-GC).
* **Live Emulated New 3DS Visual & Runtime QA:**[^graphics-pipeline]
  * Synthetic `boot.pxp`: **`ok=1 frames=60 fps=23.86 linear_free=16.57M heap_used=9.78M vram_free=2.45M`**; pixel-accurate top-down PICA200 framebuffer verified via `sdmc:/pocketxp_3ds_frame.png`.
  * Heavy multi-thousand-asset `.pxp` (`1.34 GiB`, `17,399` entries, `330` scripts, tested strictly outside git): **`ok=1 frames=450 fps=56.60`** (sustained `57.4–59.5 FPS`, `11–17 ms/frame` at frames `100..450`), **`ev=0`** (`22` active textures, `13.64/18.46 MiB`), `linear_free=5.55 MiB`, `heap=74.14/81.36 MiB`, `vram_free=3.84 MiB`, `vbo_ovf=0`, all composited layers visually verified pixel-accurate. With `2X` turbo (`turbo=1`): **`ok=1 frames=450`**, `91.5–94.5` real logic FPS across animated scenes (preserving smooth unskipped transitions), `ev=0`, `vbo_ovf=0`.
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

1. **New 2DS XL / 3DS Hardware Lifecycle & Telemetry Polish (`runtime/src/main_3ds.cpp`):**
   - Register `aptHook` (`APTHOOK_ONSUSPEND`/`APTHOOK_ONSLEEP` -> `audio.pause_all()`, `APTHOOK_ONRESTORE`/`APTHOOK_ONWAKEUP` -> `audio.resume_all()` + `engine.graphics_context().frame_reset()` + reset `last_frame_tick_ms`) so closing the lid or pressing HOME never glitches DSP audio or spikes frame delta.
   - Fix harmonic-mean FPS inflation in `main_3ds.cpp`: smooth `frame_ms` (clamped on pauses) and compute `smoothed_fps = 1000.0 / smoothed_frame_ms` so `2X` turbo shows true logic FPS instead of inflated instantaneous FPS averages.
   - Surface a clear `dspfirm.cdc` hint in the game picker and bottom HUD when `audio_hw == 0`.
2. **Additional RGSS1 / `mkxp-z` Compatibility & Performance Hardening:**[^rgss1-compat]
   - Audit multi-page `TEX_PICA` LZ4 reload overhead on eviction/scroll (`lz4_window.hpp`, `bitmap.cpp`) and add targeted synthetic stress tests.
   - Audit extended `Sprite#wave_*` PICA200 horizontal-strip rendering, `Viewport#tone`/`color` transitions, custom bitmap mask `Graphics.transition` edge cases, `Plane` scroll wrapping, and `Audio` BGM/ME ducking/resume across long sessions, adding 100% synthetic unit/E2E tests in `tests/`.
3. **Milestone 6 `.cia` Packaging Toolchain & v0.1.0 Release:**
   - Integrate open-source `makerom` + `bannertool` support and clean-room synthetic banner/icon generation so `scripts/build-3ds-cia.sh` produces a valid New 3DS `.cia` end-to-end.
   - Finalize user-facing documentation (`README.md`, `docs/roadmap/milestones.md`, `docs/specs/pxp-archive-format.md`) and prepare PR from `dev` -> `main`.
4. **Real New 3DS / New 2DS XL Hardware Validation (Local):**
   - Copy rebuilt `pocketxp.3dsx` / `pocketxp.cia` to SD card with `sdmc:/3ds/dspfirm.cdc` and verify real-hardware frame pacing, sleep/resume, save persistence, and audio latency.

[^milestones]: Project Milestones (M0–M6)
[^hardware-3ds]: Nintendo 3DS Hardware Reference
[^graphics-pipeline]: Graphics Pipeline Specification
[^rgss1-compat]: RGSS1 and Compatibility Contract
