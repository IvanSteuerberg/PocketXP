# PocketXP Roadmap

Development is organized into sequential milestones with strict exit criteria. **M0** is intentionally small and sequential to de-risk the hardest systems challenge first; from **M1 onward**, subsystems decouple cleanly for parallel development.

---

## Milestone 0 — Toolchain & CRuby 3DS Bring-Up (Proof of Concept)
**Goal:** Prove that statically linked CRuby 3.x compiles cleanly with `devkitARM`/`newlib` and runs reliably on New 3DS hardware/emulator within our RAM budget.

- [ ] Reproducible Docker build environment based on `devkitpro/devkitarm` + GitHub Actions CI.
- [ ] CMake dual-target build system (`host` desktop target + `3ds` `.3dsx` target).
- [ ] Cross-compile static `libruby-static.a` (CRuby 3.1/3.2) for `arm-none-eabi` (`armv6k`, `vfpv2`, hard-float) with `libctru`/newlib POSIX shims and minimal stdlib (`zlib`, `stringio`, `strscan`, `enc`).
- [ ] Minimal `.3dsx` executable that initializes CRuby, executes a synthetic Ruby benchmark (Fibonacci, Hash/Array churn, `Marshal.load`/`dump`, `Zlib::Inflate`), and reports FPS/timings + free FCRAM/linear RAM on screen.
- **Exit Criterion:** Green CI builds for both `host` and `3ds`, plus verified boot and benchmark metrics on 3DS / Azahar emulator with <25 MB baseline RAM footprint.

## Milestone 1 — Core Contracts, RGSS1 Data Types & Virtual Filesystem
**Goal:** Freeze core C++ interfaces and pass headless RGSS1 data/script tests on both Host and 3DS.

- [ ] Frozen internal interfaces (`IGraphicsBackend`, `IAudioBackend`, `IInputBackend`, `IVfs`, `IRubyVm`).
- [ ] RGSS1 core value types with exact `Marshal 4.8` `_dump`/`_load` parity: `Table`, `Color`, `Tone`, `Rect`, `Font`.
- [ ] Virtual filesystem (`IVfs`): case-insensitive path resolution, loose folders, `RGSSAD` v1/v2 reader, and `.pxp` v1 container reader.
- [ ] `mkxp.json` config parser, `System` module basics, `load_data`/`save_data`, `Scripts.rxdata` loader.
- [ ] Synthetic headless unit test suite running in GitHub Actions CI.

## Milestone 2 — Graphics Engine (`citro3d` PICA200 + Hybrid `Bitmap`)
**Goal:** Render synthetic RGSS1 scenes at stable framerates on New 3DS within the 6 MB VRAM cap.

- [ ] Hybrid `Bitmap` (CPU linear pixel operations: `blt`, `stretch_blt`, `fill_rect`, `clear`, `get_pixel`/`set_pixel`, `hue_change`, FreeType `draw_text`) + `linearAlloc` LRU swizzled texture cache.
- [ ] `citro3d` compositor: `Viewport`, `Sprite` (`ox`/`oy`, `zoom`, `angle`, `mirror`, `opacity`, `blend_type`, `flash`, `tone`, `bush_depth`, `wave_amp`), `Plane`.
- [ ] PICA200 TEV shaders for `Tone` (RGB + gray) and `Color` tinting.
- [ ] `Tilemap` with automatic >1024 px tileset pagination, autotile animations, and row Z-sorting.
- [ ] `Window` (9-slice windowskin, cursor, pause sprite, arrows) and `Graphics.freeze` / `Graphics.transition` (using 1–2 VRAM render targets).
- [ ] Synthetic visual benchmark scene (animated multi-layer tilemap + 100 sprites + scrolling text window + transition) running smoothly on New 3DS.

## Milestone 3 — Audio (`ndsp` Core 2) & Input / Touch-to-Mouse
**Goal:** Zero-stutter audio playback and full ergonomic controls on 3DS.

- [ ] Core 2 audio thread (`svcCreateThread` on processor 2) with `ndsp` hardware DSP-ADPCM streaming and sample-accurate loop points (`LOOPSTART`/`LOOPLENGTH`).
- [ ] Fallback Tremor OGG (`libvorbisidec`) and WAV streaming for unpacked projects.
- [ ] Full `Audio` RGSS1 API (`bgm_play`/`fade`/`stop`, `bgs`, `me`, `se`, volume, pitch).
- [ ] `Input` module: RGSS1 buttons + `mkxp-z` extensions (`pressex?`, `triggerex?`, `repeatex?`, `release?`, `time?`, `text_input` via `swkbd`).
- [ ] Bottom-screen Touch-to-Mouse subsystem (absolute + relative touchpad modes) and customizable button mapping overlay.

## Milestone 4 — Compatibility Layer (`mkxp-z` Extensions & Legacy Ruby 1.8 / `Win32API`)
**Goal:** Run complex synthetic stress-test frameworks emulating both modern `mkxp-z` and legacy RGSS1 patterns.

- [ ] Built-in `Win32API` / `MiniFFI` shim table (`user32`, `kernel32`, `gdi32`, `winmm`, `shell32`) wired into PocketXP input, touch-mouse, INI, and timing services.
- [ ] Ruby 1.8 compatibility `preload` layer (`File.exists?`, `Fixnum`, `String#each`, `Marshal` encoding bridges, etc.).
- [ ] Complete `mkxp-z` extension parity (`System`, `Graphics.resize_screen`, `Bitmap#raw_data`, `preloadScript`, `RTP` path remapping).
- [ ] Synthetic compatibility test matrix covering both Ruby 3.x and legacy Ruby 1.8 idioms.

## Milestone 5 — PC Optimizer & Packer (`pxp-pack`)
**Goal:** Turn large, unoptimized RGSS1 projects into fast-loading, low-RAM `.pxp` bundles for New 3DS.

- [ ] CLI tool (`pxp-pack`) reading project directories or `RGSSAD` archives and emitting `.pxp` v1 files.
- [ ] Automated tileset slicer (≤1024×1024) + PICA200 texture converter (`ETC1A4` / `RGBA5551` / `RGBA4444` swizzled).
- [ ] Audio pipeline converting OGG/WAV/MP3/MIDI into looped DSP-ADPCM.
- [ ] Non-destructive Ruby 1.8 → Ruby 3.x AST syntax transpiler + diagnostic compatibility report.

## Milestone 6 — Profiling, Optimization & First Public Release
**Goal:** Harden stability, memory management, and UX for real-world homebrew use.

- [ ] On-device profiler overlay (FPS, frame time breakdown: Ruby vs GPU vs I/O, FCRAM/linear/VRAM meters, GC pauses).
- [ ] Game picker UI on 3DS (scanning `/3ds/pocketxp/games/` for `.pxp` packages and folders), per-game config & save isolation.
- [ ] Top-screen aspect/scaling modes (pixel-sharp, linear filter, integer crop) and `.cia` extended-memory packaging option.
- [ ] Complete user/developer documentation and v0.1.0 release.
