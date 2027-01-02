---
type: Roadmap
title: Project Milestones (M0–M6)
description: Phased implementation roadmap, exit criteria, and parallel workstreams from CRuby 3DS bring-up to v0.1.0 release.
tags: [roadmap, milestones, planning, ci, testing]
status: active
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-02T14:00:00Z" }
sources:
  - id: arch-overview
    resource: ../architecture/overview.md
    title: Architecture Overview
---

# Execution Strategy

**Milestone 0** is executed sequentially as a focused systems bring-up to de-risk the hardest technical unknown (cross-compiling CRuby 3.x with `devkitARM`/`newlib`). Once **Milestone 1** freezes the internal C++ backend contracts, **Milestones 2–5** fan out cleanly into independent parallel workstreams.[^arch-overview]

---

## M0 — Toolchain & CRuby 3DS Bring-Up *(Complete)*
**Objective:** Prove that statically linked CRuby 3.x compiles cleanly with `devkitARM`/`newlib` and runs reliably on New 3DS hardware/emulator within our memory budget.

* Reproducible `devkitpro/devkitarm` Docker build image + GitHub Actions CI.
* Dual-target CMake build (`host` desktop + `3ds` `.3dsx`).
* Static `libruby-static.a` (CRuby 3.1.6) for `arm-none-eabi` (`armv6k`, hard-float) with `libctru`/newlib POSIX shims, 1 MiB 3DS `pthread` stack sizing, and core static extensions (`zlib`, `stringio`, `strscan`, `enc`).
* Minimal `.3dsx` benchmark executing synthetic Ruby workloads (compute, threads/mutex/queue, GC churn, `Marshal`, `Zlib`) and reporting timings + free FCRAM/linear RAM on screen.
* **Exit Criterion (Met):** Green CI builds for `host` and `3ds`; verified `36/36` bench tests with `17.78 MiB` baseline RAM footprint (`<25 MiB`). See [Implementation Status and Agent Handoff](status.md).

## M1 — Core Contracts, RGSS1 Value Types & VFS *(Complete)*
**Objective:** Freeze Platform Abstraction Layer (PAL) interfaces and pass headless RGSS1 data tests in CI.

* Frozen C++ interfaces (`IGraphicsBackend`, `IAudioBackend`, `IInputBackend`, `IVfs`, `IRubyVm`).
* `Table`, `Color`, `Tone`, `Rect`, `Font` with exact `Marshal 4.8` `_dump`/`_load` parity.
* `IVfs` supporting case-insensitive lookup, loose directories, `RGSSAD` v1/v3, `.pxp` v1 reader (`read_slice` + single-pass multi-page LZ4 `read_tex_pica_pages`/`visit_tex_pica_pages`), `VfsReadStream` (16 KiB read-ahead), and archive-mode relative save overlay.
* `mkxp.json` / `Game.ini` parsers, `load_data`/`save_data`, `Scripts.rxdata` loader, and headless synthetic test suite.

## M2 — Graphics Engine (`citro3d` PICA200 + Hybrid `Bitmap`) *(Complete)*
**Objective:** Render complex synthetic RGSS1 scenes smoothly on New 3DS within the 6 MB VRAM limit.

* Hybrid linear-RAM `Bitmap` (CPU pixel ops, premultiplied `blur`/`radial_blur`, `gradient_fill_rect`, FreeType2 single-pass `Font#outline`/`out_color`/`shadow`, post-upload `packed_pages` FCRAM release with on-demand single-pass LZ4 reload) + `linearAlloc` LRU swizzled texture cache with `C3D_FrameSync` deferred deletion.
* `citro3d` compositor (`Viewport`, `Sprite` incl. `pattern` & `wave_*` `bush_depth` split, `Plane`, `Window` w/ tiled borders & 4-edge cursor) with PICA200 TEV shaders for `Tone`, `Color`/flash, `blend_type`, and 6-stage custom-mask `Graphics.transition` (`vague = 0..255`), plus root/`Viewport` Z-interleaving.
* `Tilemap` with automatic >1024 px 2D tileset pagination, LCM(1..4)=12 autotile animation, `flash_data` pulsing RGB444 overlay (with `Viewport` tone/color), and row Z-sorting.
* `Graphics.freeze` / `Graphics.transition` using 1–2 VRAM render targets.
* **Exit Criterion (Met):** Synthetic visual scene verified on both host headless suite and live emulated New 3DS PICA200 render (`citro3d`).

## M3 — Audio (`ndsp` Core 2) & Input / Touch-to-Mouse *(Complete)*
**Objective:** Zero-stutter audio and ergonomic dual-screen controls.

* Core 2 audio worker thread (`ndsp` hardware DSP-ADPCM streaming + unified SE LRU cache + Tremor OGG / WAV fallback + `LOOPSTART`/`LOOPLENGTH` + 15 ms deferred SE DMA `linearFree` + safe failed-ME BGM unducking).
* Full RGSS1 `Audio` and `Input` APIs + `mkxp-z` extended input methods + configurable `ControlProfile` (`controls.ini` + per-game overrides, New 3DS `ZL`/`ZR`/`C-Stick`, 3 switchable presets, `[CTRL]` Quick Remapper) + `swkbd` text input bridge + deterministic host CLI input injection (`--press`, `--text`).
* Bottom-screen touch-to-mouse (absolute & relative modes) and 3-tab overlay HUD deck (`[SYS]`, `[WATCH]`, `[CTRL]`, `1X/2X` turbo) with touch-block masking.

## M4 — Compatibility Layer (`mkxp-z` & Legacy Ruby 1.8 / `Win32API`) *(Complete)*
**Objective:** Pass synthetic stress frameworks exercising both modern `mkxp-z` and legacy Ruby 1.8 idioms.

* Built-in `Win32API` / `MiniFFI` shim table (`user32`, `kernel32`, `gdi32`, `winmm`, `shell32`, `advapi32`, `ole32`, `msvcrt`).
* Ruby 1.8 `preload` shim layer (`LegacyByte`, C-level `String#[]`, `Kernel.respond_to?`, `IO` mixin mirroring), lexer-aware `Ruby18Rewriter` (including top-level `proc { return }` -> `lambda`), and UTF-8 Marshal encoding tolerance.
* Complete `System`, `MKXP`, `Graphics`, `Bitmap`, and offline `HTTPLite` extension parity.

## M5 — PC Optimizer & Packer (`pxp-pack`) *(Complete)*
**Objective:** Convert large RGSS1 projects into fast-loading, low-RAM `.pxp` bundles.

* Cross-platform CLI reading project folders or `RGSSAD` archives and emitting FAT32-safe `.pxp` v1 containers, plus single-command post-pack `--verify`, `--inspect --verify --list`, `-V`/`--version`, `--quiet`, zero-terminal Python `tkinter` desktop GUI (`tools/pxp-pack-gui/`), and Windows drag-and-drop script (`scripts/pack-for-3ds.bat`).
* 2D tileset/strip slicer (≤1024×1024) + PICA200 texture swizzler/compressor (`ETC1`/`ETC1A4` w/ O(1) solid/transparent fast paths, `RGBA5551`, `RGBA4444`).
* Audio transcoder (OGG/WAV → looped DSP-ADPCM; hybrid `.mp3 -> .ogg` via `ffmpeg`; optional offline MIDI SoundFont rendering via `--soundfont` / `mkxp.json` `midiSoundFont` + `fluidsynth`).
* Non-destructive Ruby 1.8 → 3.x AST syntax transpiler and compatibility diagnostics report.

## M6 — Profiling, UX & v0.1.0 Public Release *(Release Candidate Ready on `dev`)*
**Objective:** Production hardening and polished 3DS homebrew UX.

* On-device **graphical dual-screen 3DS launcher** (`400×240` top showcase + card carousel with per-game `Game.ini` titles, cover override/`icon.png`/`TEX_PICA` thumbnails + `.pxpt` cache + procedural badges; `320×240` touchable bottom list + action bar + graphical Backup Manager & Wi-Fi Updater overlays) and 3-tab in-game HUD (`[SYS]`, Companion `[WATCH]` w/ `PTMU` battery/clock/autosave, Remapper `[CTRL]`, EMA-smoothed FPS via `FrameTimingSmoother`, `dspfirm.cdc` hint, live heap/linear/VRAM telemetry) plus structured `sdmc:/pocketxp_3ds.log` *(implemented)*.
* **Native 3DS Home Menu Forwarder `.cia` generator** (`tools/pxp-forwarder/src/main.c`, `tools/pxp-forwarder/build_forwarder.py`, `scripts/build-forwarder-cia.sh`, integrated in `pxp_pack_gui.py`) with direct-boot `APT_ReceiveDeliverArg` (`PXPBOOT1`) and one-shot `sdmc:/3ds/pocketxp/next_boot.txt` handoff *(implemented)*.
* 3DS `aptHook` suspend/lid-close/HOME pause & resume lifecycle, persistent `config.ini` & `controls.ini`, and isolated per-game atomic saves (`sdmc:/3ds/pocketxp/saves/<slug>/`) *(implemented)*.
* Official Dual-Screen Plugin SDK (`PocketXP::BottomScreen` + `PocketXP::Autosave`, [Dual-Screen Plugin SDK Specification](../specs/dual-screen-plugins.md), 3 clean-room MIT example plugins in `examples/plugins/`) *(implemented)*.
* Full ASan + LSan + UBSan memory & undefined-behavior audit (`scripts/run-sanitizers.sh` + CI `sanitizers-host`), deterministic corrupt-archive/config fuzzing (`pocketxp_corruption_fuzz`), end-to-end New 3DS `.cia` packaging (`docker/Dockerfile.3ds`, `packaging/3ds/generate_assets.py`, `scripts/build-3ds-cia.sh`), Universal-Updater UniStore (`packaging/3ds/pocketxp.unistore`), and [PocketXP v0.1.0 Release Readiness Notes](v0.1.0-release-notes.md) *(implemented)*.
* Real New 3DS / New 2DS XL hardware QA pass (`dspfirm.cdc`) and maintainer `dev` → `main` v0.1.0 release promotion *(remaining)*.

# Parallelizable Workstreams (Post-M1)

Once M1 freezes the PAL headers, independent teams/agents can advance concurrently without merge contention:

1. **`gfx-citro3d`:** Hybrid `Bitmap`, PICA200 TEV compositor, `Tilemap`, `Window`, `Graphics`.
2. **`audio-ndsp`:** Core 2 `ndsp` DSP-ADPCM/Tremor audio backend.
3. **`compat-input`:** `Input`, touch-to-mouse, `swkbd`, `System`, `Win32API`/`MiniFFI`, Ruby 1.8 shims.
4. **`pxp-pack`:** PC archive builder, texture swizzler, ADPCM converter, Ruby 1.8 AST transpiler.
5. **`qa-tests`:** 100% synthetic RGSS1 test suite and benchmarks for host CI and 3DS.

[^arch-overview]: Architecture Overview
