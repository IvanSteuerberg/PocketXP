---
type: Roadmap
title: Project Milestones (M0–M6)
description: Phased implementation roadmap, exit criteria, and parallel workstreams from CRuby 3DS bring-up to v0.1.0 release.
tags: [roadmap, milestones, planning, ci, testing]
status: draft
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-01T17:35:00Z" }
sources:
  - id: arch-overview
    resource: ../architecture/overview.md
    title: Architecture Overview
---

# Execution Strategy

**Milestone 0** is executed sequentially as a focused systems bring-up to de-risk the hardest technical unknown (cross-compiling CRuby 3.x with `devkitARM`/`newlib`). Once **Milestone 1** freezes the internal C++ backend contracts, **Milestones 2–5** fan out cleanly into independent parallel workstreams.[^arch-overview]

---

## M0 — Toolchain & CRuby 3DS Bring-Up
**Objective:** Prove that statically linked CRuby 3.x compiles cleanly with `devkitARM`/`newlib` and runs reliably on New 3DS hardware/emulator within our memory budget.

* Reproducible `devkitpro/devkitarm` Docker build image + GitHub Actions CI.
* Dual-target CMake build (`host` desktop + `3ds` `.3dsx`).
* Static `libruby-static.a` (CRuby 3.1/3.2) for `arm-none-eabi` (`armv6k`, hard-float) with `libctru`/newlib POSIX shims and core static extensions (`zlib`, `stringio`, `strscan`, `enc`).
* Minimal `.3dsx` benchmark executing synthetic Ruby workloads (compute, GC churn, `Marshal`, `Zlib`) and reporting timings + free FCRAM/linear RAM on screen.
* **Exit Criterion:** Green CI builds for `host` and `3ds`; verified boot with <25 MB baseline RAM footprint.

## M1 — Core Contracts, RGSS1 Value Types & VFS
**Objective:** Freeze Platform Abstraction Layer (PAL) interfaces and pass headless RGSS1 data tests in CI.

* Frozen C++ interfaces (`IGraphicsBackend`, `IAudioBackend`, `IInputBackend`, `IVfs`, `IRubyVm`).
* `Table`, `Color`, `Tone`, `Rect`, `Font` with exact `Marshal 4.8` `_dump`/`_load` parity.
* `IVfs` supporting case-insensitive lookup, loose directories, `RGSSAD` v1/v2, and `.pxp` v1 reader.
* `mkxp.json` parser, `load_data`/`save_data`, `Scripts.rxdata` loader, and headless synthetic test suite.

## M2 — Graphics Engine (`citro3d` PICA200 + Hybrid `Bitmap`)
**Objective:** Render complex synthetic RGSS1 scenes smoothly on New 3DS within the 6 MB VRAM limit.

* Hybrid linear-RAM `Bitmap` (CPU pixel ops + FreeType `draw_text`) + `linearAlloc` LRU swizzled texture cache.
* `citro3d` compositor (`Viewport`, `Sprite`, `Plane`, `Window`) with PICA200 TEV shaders for `Tone`, `Color`/flash, and `blend_type`.
* `Tilemap` with automatic >1024 px tileset pagination, autotile animation, and row Z-sorting.
* `Graphics.freeze` / `Graphics.transition` using 1–2 VRAM render targets.
* **Exit Criterion:** Synthetic visual stress scene (multi-layer tilemap + 100 sprites + animated text window + transitions) hitting stable framerate on New 3DS.

## M3 — Audio (`ndsp` Core 2) & Input / Touch-to-Mouse
**Objective:** Zero-stutter audio and ergonomic dual-screen controls.

* Core 2 audio worker thread (`ndsp` hardware DSP-ADPCM streaming + Tremor OGG / WAV fallback + `LOOPSTART`/`LOOPLENGTH`).
* Full RGSS1 `Audio` and `Input` APIs + `mkxp-z` extended input methods + `swkbd` text input bridge.
* Bottom-screen touch-to-mouse (absolute & relative modes) and quick overlay bar.

## M4 — Compatibility Layer (`mkxp-z` & Legacy Ruby 1.8 / `Win32API`)
**Objective:** Pass synthetic stress frameworks exercising both modern `mkxp-z` and legacy Ruby 1.8 idioms.

* Built-in `Win32API` / `MiniFFI` shim table (`user32`, `kernel32`, `gdi32`, `winmm`, `shell32`).
* Ruby 1.8 `preload` shim layer and encoding tolerance.
* Complete `System`, `Graphics`, and `Bitmap` `mkxp-z` extension parity.

## M5 — PC Optimizer & Packer (`pxp-pack`)
**Objective:** Convert large RGSS1 projects into fast-loading, low-RAM `.pxp` bundles.

* Cross-platform CLI reading project folders or `RGSSAD` archives and emitting `.pxp` v1 containers.
* Tileset slicer (≤1024×1024) + PICA200 texture swizzler/compressor (`ETC1A4`, `RGBA5551`, `RGBA4444`).
* Audio transcoder (OGG/WAV/MP3/MIDI → looped DSP-ADPCM).
* Non-destructive Ruby 1.8 → 3.x AST syntax transpiler and compatibility diagnostics report.

## M6 — Profiling, UX & v0.1.0 Public Release
**Objective:** Production hardening and polished 3DS homebrew UX.

* On-device profiler overlay (FPS, Ruby vs GPU vs I/O ms, FCRAM/linear/VRAM meters, GC pauses).
* 3DS game picker UI (`/3ds/pocketxp/games/`), per-game settings, and isolated saves.
* Scaling modes and optional `.cia` extended-memory packaging.

# Parallelizable Workstreams (Post-M1)

Once M1 freezes the PAL headers, independent teams/agents can advance concurrently without merge contention:

1. **`gfx-citro3d`:** Hybrid `Bitmap`, PICA200 TEV compositor, `Tilemap`, `Window`, `Graphics`.
2. **`audio-ndsp`:** Core 2 `ndsp` DSP-ADPCM/Tremor audio backend.
3. **`compat-input`:** `Input`, touch-to-mouse, `swkbd`, `System`, `Win32API`/`MiniFFI`, Ruby 1.8 shims.
4. **`pxp-pack`:** PC archive builder, texture swizzler, ADPCM converter, Ruby 1.8 AST transpiler.
5. **`qa-tests`:** 100% synthetic RGSS1 test suite and benchmarks for host CI and 3DS.

[^arch-overview]: Architecture Overview
