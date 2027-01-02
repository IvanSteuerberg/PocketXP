---
type: Status
title: Implementation Status and Agent Handoff
description: Live progress snapshot, verified build/benchmark metrics, active branches, and next steps for seamless handoff across agents.
tags: [status, handoff, milestones, metrics, ci]
status: active
generated: { by: "antigravity/pocketxp-coordinator", at: "2027-01-02T13:20:00Z" }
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
| **M0 — Toolchain & CRuby 3DS** | **Complete** (Issues #1, #2, #3 closed) | `docker/Dockerfile.3ds` (`pocketxp-dev:latest` incl. `ffmpeg`, `fluidsynth`, MIT `makerom`, MIT `bannertool`), dual CMake (`host` + `3ds`), GitHub Actions CI (`docs-okf` + `check-repo-hygiene.py` + `build-3ds-cia.sh --check-only`, `build-host`, `build-3ds` w/ `dkp-pacman` retry) & tag-triggered release workflow (`.github/workflows/release.yml` w/ `SHA256SUMS.txt`), static CRuby 3.1.6 ARMv6K VFPv2 hard-float (`scripts/build-ruby-3ds.sh`, `d8-d15` coroutine patch, 1 MiB `pthread_attr_setstacksize` fix for 3DS `Thread.new`, `posix_shims.c`). |
| **M1 — PAL Contracts, Core, VFS & CRuby Engine** | **Complete** (`15/15` CTest green) | Frozen PAL interfaces (incl. optional dual-screen `supports_bottom_screen`/`present_bottom_screen_rgba` & raw touch/button-pulse hooks), `Table`/`Color`/`Tone`/`Rect`/`Font` (`Marshal 4.8`), `FrameTimingSmoother`, `UserConfig` (`config.ini`), `atomic_save.hpp` (`.tmp` + `.bak1..3` rolling backups), `hud_companion.hpp`, `release_updater` (SemVer 2.0, GitHub Releases JSON parser, FIPS 180-4 SHA-256 + `SHA256SUMS.txt` verifier, atomic `.3dsx.new`/`.prev` swapper), `mkxp.json`/`Game.ini`, `LooseDirVfs` (fast `d_type`), `RgssadVfs` (v1 + v3), `PxpArchiveVfs` (`.pxp` v1, `read_slice` O(1) streaming, single-pass multi-page LZ4 `read_tex_pica_pages`/`visit_tex_pica_pages`, 16B 2D `TEX_PICA`), `VfsReadStream` (16 KiB read-ahead, `each_byte`/`each_line`/`readline`/`readlines`), archive-mode relative save overlay, embedded CRuby 3.1 RGSS1 + `mkxp-z` + `PocketXP::Autosave` + `PocketXP::BottomScreen` C-API bindings, opt-in drop-in SD plugin loader, `EngineOptions::on_boot_progress` telemetry, headroom-gated RAII `GcPauseGuard`, and atomic YARV bytecode cache (`<save_root>/cache/<slug>_iseq.bin`). |
| **M2 — Graphics (`citro3d` + Host)** | **Complete & visually verified** | 2D-paged hybrid `Bitmap` (PNG/BMP/GIF + FreeType2 w/ unclipped glyph descenders + bounded 64 KiB sliding-window LZ4 page streaming `lz4::WindowReader` w/ RLE/disjoint `memcpy` fast paths + single-pass multi-page `PackedPageBatchVisitor` + descriptor-only `>=256 KiB` `TEX_PICA` loading via `PackedPageLoader` + CPU-visible linear texture reuse `packed_texture_data` + clipped 8×8 tile `decode_region`/`blt`/`stretch_blt` + `texture_alive()` LRU re-upload + monotonic `revision()` dirty tracking), zero-alloc RGSS1 Scene Graph (reused scratch buffers, root/`Viewport` Z-interleaving, `Viewport#color`/`flash` overlay, `Plane` viewport-origin & fractional-zoom wrap, `Sprite#pattern` + `wave_*` `bush_depth` split & `src_rect` preservation, `Tilemap#flash_data` 12-bit RGB444 pulsing overlay w/ `Viewport` tone/color & LCM(1..4)=12 48-pattern autotiles, `Window` tiled borders & 4-edge cursor frame), `GraphicsCitro3DBackend` (PICA200 6-stage TEV w/ mixed-sign Tone+Color and unit-sum Rec.601 DOT3 custom-mask `Graphics.transition` planner `transition_tev.hpp` for `vague = 1..255`, quad batching + scissor/state deduplication + per-batch VBO cache flush, top-down ortho + bottom-origin scissor, deferred `C3D_FrameSync` texture deletes, 2 MiB headroom floor, 512×256 `RGBA5551` bottom-screen canvas), `GraphicsHeadlessBackend`. |
| **M3 — Audio (`ndsp`) & Input** | **Complete** | Core 2 `AudioNdspBackend` (24 HW voices, DSP-ADPCM w/ frame-aligned `seek_sample` + unified PCM16/ADPCM SE LRU cache w/ Core 0 key mirror & miss telemetry + Tremor OGG w/ 64-bit loop clamping & `OV_HOLE` retry cap + WAV, safe BGM unduck on failed ME open, 15 ms deferred `linearFree` for both cached & owned SE DMA safety, `(path, size)` FNV-1a archive SE temp LRU + double-buffered BGM/BGS/ME temp slots, atomic telemetry), `Input3dsBackend` (HID + bottom-screen touch-to-mouse w/ HUD touch block rect + raw `320×240` touch edges + one-frame `inject_button_pulse` + `swkbd`), host deterministic CLI (`--save-dir`, `--press start-end:btn`, `--text frame:str`, `--profile`). |
| **M4 — Compatibility Layer** | **Complete** (full gameplay loop verified) | `Win32ShimDispatcher` (`user32`, `kernel32`, `gdi32`, `winmm`, `shell32` incl. `SHGetKnownFolderPath` UTF-16LE synthetic handle + `RtlMoveMemory` + `CoTaskMemFree` + `SHGetFolderPathW`, `advapi32` incl. `GetUserNameA/W`, `ole32`, `msvcrt`), lexer-aware `Ruby18Rewriter` (1.8 header colons, ivar block params, top-level `proc { return }` -> `lambda`), `rgss1_preload.rb` (`LegacyByte`, C-level `String#[]` preserving `$~`, `Kernel.respond_to?`, `IO` -> `StringIO`/`VfsReadStream` mixin mirroring, `RPG::*` & `RPG::Cache`, `MKXP`, offline `HTTPLite`), UTF-8 Marshal re-tagging, CRLF/encoding/`Invalid next` fallbacks. |
| **M5 — PC Packer (`pxp-pack`)** | **Complete & verified at scale** | Multi-threaded C++17 CLI emitting FAT32-safe `.pxp` v1 containers (LZ4 2D-paged `TEX_PICA`, O(1) solid/transparent `ETC1`/`ETC1A4` fast paths, `RGBA5551`/`RGBA4444` Morton swizzle, native MIT DSP-ADPCM encoder at ~63 dB SNR, `--audio-mode hybrid` w/ `.mp3 -> .ogg` via `ffmpeg`, optional offline MIDI SoundFont rendering via `--soundfont <path.sf2>` / `mkxp.json` `midiSoundFont` + `fluidsynth` subprocess, single-command post-pack `--verify`, `--inspect --verify --list`, payload-overlap & `TEX_PICA` flag validation, `-i`/`--input`, `-V`/`--version`, `--quiet`), plus zero-terminal Python `tkinter` desktop GUI (`tools/pxp-pack-gui/pxp_pack_gui.py` + headless `packer_controller.py` w/ 3 presets & one-click 3DS SD copy) and Windows drag-and-drop wrapper (`scripts/pack-for-3ds.bat`). |
| **M6 — Live 3DS UX, Profiling & Release** | **Release Candidate Ready** (playable `.3dsx`, `.cia` & UniStore ready) | Playable full 3DS `.3dsx` (`scripts/build-3ds-full.sh`, `2 MiB` stack + `22 MiB` linear heap), live 3DS bottom-screen boot loading bar (`BottomHudRenderer::render_loading` + `on_boot_progress`), headroom-gated boot GC pause + atomic YARV bytecode cache (`<save_root>/cache/<slug>_iseq.bin`), `aptHook` suspend/sleep/restore/wakeup lifecycle (`AptHookGuard`), EMA frame-time FPS smoother (`FrameTimingSmoother`) eliminating `2X` harmonic-mean inflation, explicit `sdmc:/3ds/dspfirm.cdc` missing-firmware hints in game picker and bottom HUD (`AUD OFF (NO DSPFIRM)`), persistent `sdmc:/3ds/pocketxp/config.ini` preferences, crash-safe atomic `.tmp` + `.bak1..3` save protection, `PocketXP::Autosave` generic RGSS1 overworld-idle autosave + `AUTOSAVED` HUD badge, opt-in SD drop-in Ruby plugins (`plugins/*.rb`, `plugins/<slug>/*.rb`), native `PocketXP::BottomScreen` dual-screen Ruby API with `SELECT` system-HUD override, interactive `[SYS]` + Companion **`[WATCH]`** HUD tabs (live 3DS clock, session timer, `PTMU` battery + charging indicator, `AUTO` interval selector, `SAVE NOW`, `MENU (X)`, `QUICK F5`, `FIT/FULL`, `SMOOTH/SHARP`, `1X/2X`, `T:ABS/T:REL`, `HIDE`/`APP`, `EXIT`), end-to-end New 3DS `.cia` packaging (`packaging/3ds/pocketxp.rsf`, procedural clean-room `packaging/3ds/generate_assets.py`, `scripts/build-3ds-cia.sh`, MIT `makerom` + `bannertool` in `docker/Dockerfile.3ds`), 3DS self-updating ecosystem (`packaging/3ds/pocketxp.unistore` for Universal-Updater, `.github/workflows/release.yml`, `pocketxp::net::release_updater`), per-game save isolation (`sdmc:/3ds/pocketxp/saves/<slug>/`), structured `sdmc:/pocketxp_3ds.log`, and [PocketXP v0.1.0 Release Readiness Notes](v0.1.0-release-notes.md). Remaining: local real New 3DS / New 2DS XL hardware pass and maintainer `dev` → `main` v0.1.0 PR. |

# Verified Metrics Snapshot

* **CRuby 3.1.6 M0 Benchmark on emulated New 3DS (`System_IsNew3ds: true`, Issue #3 closed):**[^hardware-3ds]
  * Result: **`36 passed, 0 failed`** (`8,301 ms`, `0` stderr, `0` fatal/unmapped memory faults, `ruby_cleanup rc=0`).
  * Baseline footprint: **`17.78 MiB`** (`<25 MiB` target PASS); `ruby_init` `137 ms`, `threads_mutex_queue_cv` `57 ms` (`17.00 MiB` peak -> `12.68 MiB` post-GC).
* **Live Emulated New 3DS Visual & Runtime QA:**[^graphics-pipeline]
  * Synthetic `boot.pxp`: **`ok=1 frames=60 fps=23.86 linear_free=16.57M heap_used=9.78M vram_free=2.45M`**; pixel-accurate top-down PICA200 framebuffer verified via `sdmc:/pocketxp_3ds_frame.png`.
  * Heavy multi-thousand-asset `.pxp` (`1.34 GiB`, `17,399` entries, `330` scripts, tested strictly outside git): **`ok=1 frames=450 fps=56.60`** (sustained `57.4–59.5 FPS`, `11–17 ms/frame` at frames `100..450`), **`ev=0`** (`22` active textures, `13.64/18.46 MiB`), `linear_free=5.55 MiB`, `heap=74.14/81.36 MiB`, `vram_free=3.84 MiB`, `vbo_ovf=0`, all composited layers visually verified pixel-accurate. With `2X` turbo (`turbo=1`): **`ok=1 frames=450`**, `91.5–94.5` real logic FPS across animated scenes (preserving smooth unskipped transitions), `ev=0`, `vbo_ovf=0`.
  * Full 3DS binary (`pocketxp.3dsx`, `POCKETXP_ENABLE_3DS_RUBY=ON`): **`7.5 MiB`** (`0` warnings, `0` undefined symbols). CI binary (`RUBY=OFF`): **`161 KiB`**.
* **Host CI, Hygiene & Profiling (`pocketxp-dev:latest` & GitHub Actions):**
  * `scripts/validate-okf-docs.py` (`14` Markdown files) + `scripts/check-repo-hygiene.py` (verifying `rgss1_preload.rb` <-> `rgss1_preload.hpp` byte parity, LF endings, zero forbidden assets) + `scripts/build-3ds-cia.sh --check-only` (RSF + procedural 3DS asset verification).
  * **`15/15` CTest suites passing** in ~`4.2 s` with zero compiler warnings (`pocketxp_vfs`, `pocketxp_graphics`, `pocketxp_audio_input`, `pocketxp_pxp_pack`, `pocketxp_version_smoke`, `pocketxp_host_cli_smoke`, `pocketxp_rgss_values`, `pocketxp_mkxp_config`, `pocketxp_frame_timing`, `pocketxp_user_config_atomic_save`, `pocketxp_hud_companion`, `pocketxp_release_updater`, `pocketxp_compat`, `pocketxp_ruby_rgss_e2e`, `pocketxp_pxp_pack_gui`).
  * Host `--profile` benchmark on a heavy multi-thousand-asset `.pxp` project (tested strictly outside git): `init_ms=27.44`, `boot_ms=377.31`, `avg_frame_ms=15.69`, `peak_rss_mb=164.22`, full loop verified (title -> new game -> naming -> overworld -> pause menu -> save -> reboot -> load screen -> continue).
* **PC Packer (`pxp-pack`) Benchmarks:**
  * Large 17,399-file project (`644 MB` input): packed in `84.7 s` (`8` threads) to **`1.34 GiB`** (`fat32_limit_exceeded: false`); verified clean with `--inspect --verify`.
  * `ETC1` / `ETC1A4` fast paths: **`895,985 blocks/s`** (`54.7 MB/s`), `64.94 dB` solid palette PSNR, `38.44 dB` `ETC1` / `39.45 dB` `ETC1A4` gradient PSNR.

# Next Steps & Seamless Agent Handoff

All software engineering deliverables for **M0–M6** are implemented and CI-green on branch **`dev`**. Remaining pre-release items require physical console access or maintainer sign-off (see [PocketXP v0.1.0 Release Readiness Notes](v0.1.0-release-notes.md)):

1. **Real New 3DS / New 2DS XL Hardware Validation (Local):**[^rgss1-compat]
   - Build `pocketxp.3dsx` (`scripts/build-3ds-full.sh`) and `pocketxp.cia` (`scripts/build-3ds-cia.sh`) inside `pocketxp-dev:latest`.
   - Copy to SD card alongside `sdmc:/3ds/dspfirm.cdc` and verify real-hardware frame pacing, lid-close / HOME menu sleep/resume audio & delta stability, `1X/2X` HUD telemetry accuracy, touch-to-mouse + `swkbd`, and save persistence across reboot.
2. **Maintainer v0.1.0 Promotion (`dev` → `main`):**
   - Review the consolidated `dev` → `main` pull request, merge once local hardware QA passes, and tag `v0.1.0`.

[^milestones]: Project Milestones (M0–M6)
[^hardware-3ds]: Nintendo 3DS Hardware Reference
[^graphics-pipeline]: Graphics Pipeline Specification
[^rgss1-compat]: RGSS1 and Compatibility Contract
