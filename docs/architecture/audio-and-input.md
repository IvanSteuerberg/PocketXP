---
type: Specification
title: Audio and Input Specification
description: Core 2 ndsp DSP-ADPCM/Tremor audio streaming, unified SE LRU cache, archive audio temp-file safety, 3DS HID mapping, bottom HUD 2x turbo deck, touch-to-mouse, and swkbd integration.
tags: [audio, ndsp, adpcm, input, touch, mouse, 3ds]
status: active
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-02T14:00:00Z" }
sources:
  - id: hardware-3ds
    resource: ./hardware-3ds.md
    title: Nintendo 3DS Hardware Reference
  - id: libctru-ndsp
    resource: https://github.com/devkitPro/libctru
    title: devkitPro libctru Library
    author: "team:devkitpro"
---

# Audio Engine (`ndsp` + Core 2)

To avoid stealing ARM11 cycles from the CRuby VM on Core 0, PocketXP runs audio streaming and decoding on a dedicated **Core 2** worker thread on New 3DS (`svcCreateThread` with processor ID `2`, falling back to Core 1 slice / cooperative thread on Old 3DS).[^hardware-3ds]

## Channel Allocation (24 `ndsp` Hardware Voices)

| RGSS1 Track | Voices | Playback Mode |
| :--- | :---: | :--- |
| **BGM** | 2 (L/R stereo) | Double-buffered `ndspWaveBuf` streaming in `linearAlloc`. Supports `fade`, `volume`, `pitch` (`ndspChnSetRate`), and `LOOPSTART`/`LOOPLENGTH`. |
| **BGS** | 2 (L/R stereo) | Independent ambient loop stream with identical loop/fade controls. |
| **ME** | 2 (L/R stereo) | One-shot fanfare; temporarily pauses/ducks BGM and resumes cleanly on completion (including unducking BGM safely if an ME open fails). |
| **SE** | 18 (ch `6..23`) | Short clips cached in a unified `linearAlloc` LRU pool (PCM16 or mono DSP-ADPCM) for zero-latency polyphonic playback; LRU voice steal when all 18 are busy. |

## Supported Formats

1. **DSP-ADPCM (`AUD_ADPCM` in `.pxp`, primary):** Hardware-decoded directly by the 3DS DSP (`NDSP_FORMAT_MONO_ADPCM` paired for stereo, supplying 16 predictor coefficients via `ndspChnSetAdpcmCoefs`) at near-zero ARM11 CPU cost.[^libctru-ndsp] See [PXP Archive Format (v1)](../specs/pxp-archive-format.md).
2. **OGG Vorbis (direct mode & hybrid fallback):** Decoded on Core 2 via integer-only `libvorbisidec` (Tremor) from `3ds-portlibs` (or `libvorbisfile` on host), honoring Vorbis comment tags `LOOPSTART` and `LOOPLENGTH` with 64-bit loop-boundary clamping and a bounded `OV_HOLE` retry cap (max 8 consecutive holes) to prevent stalls on corrupt streams.
3. **WAV PCM:** Streamed or cached directly as `NDSP_FORMAT_MONO_PCM16` / `NDSP_FORMAT_STEREO_PCM16`.
4. **MIDI (offline SoundFont pre-render):** Not synthesized in real time on 3DS (SoundFont RAM/CPU cost is prohibitive). `pxp-pack` optionally renders `.mid`/`.midi` assets offline to `AUD_ADPCM` via `fluidsynth` when `--soundfont <path.sf2>` is supplied (or auto-detected from `mkxp.json`'s `midiSoundFont` field), skipping `.sf2` files from the output `.pxp`.

All `ndspWaveBuf` payloads MUST be allocated via `linearAlloc` and flushed with `DSP_FlushDataCache` (rounded to full frame/cache bounds for ADPCM streams) prior to `ndspChnWaveBufAdd`.[^libctru-ndsp] Both cached SE buffers (`borrowed_linear_buf`) and per-voice ADPCM SE buffers (`owned_linear_buf`) defer `linearFree` by 15 ms after `ndspChnWaveBufClear` whenever a DSP voice may still be performing DMA, eliminating DSP DMA use-after-free races; `AUD_ADPCM` streams honor `start_pos_samples` via frame-aligned `AdpcmBlockStreamer::seek_sample`, and live audio metrics are exposed via atomic telemetry getters.

## 3DS Hardware Lifecycle (`aptHook` & `dspfirm.cdc`)

* **Sleep / Lid-Close / HOME Menu Safety:** `runtime/src/main_3ds.cpp` registers a scoped `aptHook` (`AptHookGuard`) that pauses all active DSP streams on `APTHOOK_ONSUSPEND` / `APTHOOK_ONSLEEP` (`audio.pause_all()`) and resumes cleanly on `APTHOOK_ONRESTORE` / `APTHOOK_ONWAKEUP` (`audio.resume_all()`, `engine.graphics_context().frame_reset()`, and `FrameTimingSmoother::reset_clock(osGetTime())`), preventing DSP audio glitches and delta-time spikes across suspend/resume cycles.
* **Missing DSP Firmware Hint (`sdmc:/3ds/dspfirm.cdc`):** When `ndspInit()` fails or `sdmc:/3ds/dspfirm.cdc` is absent (`audio_hw == 0`), PocketXP continues running silently and displays an explicit hint in both the game picker and the bottom HUD (`AUD OFF (NO DSPFIRM) /3DS/DSPFIRM.CDC`, or `NO DSP` in the collapsed status bar).

## Unified `AUD_ADPCM` SE LRU Cache

`IAudioBackend::play_cached_se` plus `AudioPlayParams::cache_key` add a keyed fast path for one-shot SE playback:

* **Unified LRU Pool:** `AudioNdsp` caches PCM16 (WAV/OGG) and mono DSP-ADPCM sound effects in a single LRU list (`se_lru`) sharing one `linearAlloc` SE cache budget (`4 MiB` on New 3DS, `2 MiB` on Old 3DS; max `1 MiB` per single SE entry), while always preserving a `2 MiB` linear audio headroom floor (`kLinearAudioFloorBytes`) before admitting a new entry. Keyed `AUD_ADPCM` SE payloads are encoded into a linear buffer, placed in the shared LRU under their resolved VFS path, and replayed with zero VFS reads and zero per-shot allocations on subsequent plays.
* **Core 0 Key Mirror:** The Core 2 worker owns `se_lru`/`se_map`; a `LightLock`-guarded `cached_se_keys` mirror lets Core 0 check cache residency inside `play_cached_se` without enqueueing work on a miss. A hit enqueues `PlayCachedSe`, and if the entry was evicted between the Core 0 check and worker dequeue, the worker attempts reload and increments `cached_se_miss_count()` only if reload fails, providing miss telemetry alongside `se_cache_bytes_used()` and `se_cache_budget_bytes()`.
* **Deferred DMA Safety:** Evicting or clearing a cached buffer stops any borrowing DSP voice and defers `linearFree` by 15 ms whenever a voice was actively reading it; the same deferred-free queue drains during cache updates and forced shutdown.

## Archive Audio Temp-File Safety

When archive-backed raw `.wav`/`.ogg` assets cannot be streamed by real path, `EngineRuntime` materializes them into the per-game save directory:

* **SE `(path, size)` FNV-1a Temp-File LRU:** Archive SE temp files use a deterministic `.pxp_se_<fnv1a64(normalized_path + "#" + size)><ext>` name, preventing cache collisions between distinct archive assets or stale rebuilt archives of the same path. Existing temp files matching the expected size are reused. The set is bounded by a count + byte LRU (`24` files / `8 MiB`), with evicted paths deferred by one cycle (`se_temp_deferred_unlinks_`) so a queued Core 2 open can finish before the unlink.
* **BGM/BGS/ME Double-Buffered Temp Files:** Streaming tracks alternate between two temp slots per track (`.pxp_audio_tmp_<track>_<slot><ext>`) to shrink the truncation window while Core 2 opens the replacement stream.
* **Audio-First Shutdown Ordering:** `EngineRuntime::shutdown()` stops the audio backend before clearing temp audio files, guaranteeing the Core 2 worker never reads an unlinked file or races with cleanup.

# Input, Touch-to-Mouse, and Soft Keyboard

## Standard RGSS1, Extended `mkxp-z` Input & `ControlProfile` (`controls.ini`)
* **Configurable 3DS & New 3DS Control Profiles (`ControlProfile`):** Physical 3DS and New 3DS inputs (`A`/`B`/`X`/`Y`, `L`/`R`, `ZL`/`ZR`, `D-Pad`, `Circle Pad`, `C-Stick Up`/`Down`/`Left`/`Right`, `START`/`SELECT`) are routed through `pocketxp::input::ControlProfile` (`runtime/include/pocketxp/input/control_profile.hpp`), mapping to RGSS1 logical inputs (`UP`/`DOWN`/`LEFT`/`RIGHT`, `A`/`B`/`C`, `X`/`Y`/`Z`, `L`/`R`, `F5`–`F9`) as well as PocketXP system actions (`SYS_TOGGLE_TURBO`, `SYS_TOGGLE_STRETCH`, `SYS_TOGGLE_HUD`, `SYS_QUICK_SAVE`, `SYS_EXIT`).
* **Global & Per-Game Persistence:** Loaded from `sdmc:/3ds/pocketxp/controls.ini` and optionally overridden per title via `sdmc:/3ds/pocketxp/saves/<slug>/controls.ini`. Includes three switchable presets (`Standard`, `Action/Run-on-B`, and `Left-Handed`) with default New 3DS bindings (`ZL` → `SYS_TOGGLE_TURBO`, `ZR` → `F5`, `C-Stick` → `F6`–`F9` quick keys), editable live from the bottom-screen **`[CTRL]`** Quick Remapper tab or cycled in the game picker (`L`/`R`).
* **Extended `mkxp-z` Checks:** Implements `Input.pressex?`, `triggerex?`, `repeatex?`, `release?`, `releaseex?`, `time?`, and `timeex?` mapping both SDL scancode symbols and Windows Virtual-Key codes. See [RGSS1 and Compatibility Contract](../specs/rgss1-compatibility.md).

## Bottom Touchscreen (`320×240`), Companion / Watch HUD & Persistent Preferences
The bottom screen acts as a unified pointer device feeding **both** modern `mkxp-z` (`Input.mouse_x`, `Input.mouse_y`, `pressex?(0x01)`) and legacy `Win32API` shims (`GetCursorPos`, `ScreenToClient`, `GetAsyncKeyState(0x01)`), while also powering PocketXP's built-in 3-tab system HUD (`[SYS]`, `[WATCH]`, `[CTRL]`) and optional custom `PocketXP::BottomScreen` canvases (see [Dual-Screen Plugin SDK Specification](../specs/dual-screen-plugins.md)):

* **Absolute mode:** Maps touch coordinates `(tx, ty)` in `320×240` directly to virtual game coordinates `(0..game_w, 0..game_h)` (e.g., `512×384` or `640×480`).
* **Relative touchpad mode:** Dragging moves a software cursor overlay; tapping triggers left-click, with optional hardware button bindings for right-click (`0x02`).
* **System HUD Tab (`[SYS]`) & 6-Button Control Deck:** Displays live EMA-smoothed FPS/ms, FCRAM/linear/VRAM memory, texture LRU, `ndsp` audio/`dspfirm.cdc` status, brief `AUTOSAVED` emerald badges, and six bottom buttons (`FIT/FULL`, `SMOOTH/SHARP`, `1X/2X` turbo frame-skip, `T:ABS/T:REL`, `HIDE`/`APP`, `EXIT`). Hardware hotkeys mirror them: `L+R+SELECT` toggles scaling, `L+R+Y` toggles 2x turbo, and `L+R+START` requests clean exit.
* **Companion / Watch HUD Tab (`[WATCH]`):** Accessible via the header tab toggle (`[SYS]` / `[WATCH]` / `[CTRL]`), rendering a live 3DS system clock (`HH:MM:SS` + `YYYY-MM-DD`), session timer (`HH:MM:SS`), real 3DS battery level and charging state via `PTMU` (`ptmuInit` / `PTMU_GetBatteryLevel` / `PTMU_GetBatteryChargeState`, gracefully falling back to `BAT N/A` if unavailable), an `AUTO` interval selector cycling `OFF` / `5M` / `10M` / `15M`, a `SAVE NOW` trigger, and quick touch shortcut buttons (`MENU (X)` and `QUICK F5` via one-frame `IInputBackend::inject_button_pulse`, plus `FULL`/`FIT`, `2X`/`1X`, `SMOOTH`/`SHARP`, `SYS`, `HIDE`/`APP`, `EXIT`).
* **Control Remapper HUD Tab (`[CTRL]`):** Lets players switch control presets (`Standard` / `Action/Run-on-B` / `Left-Handed`), tap any physical 3DS / New 3DS button slot (`A`/`B`/`X`/`Y`, `L`/`R`, `ZL`/`ZR`, `C-Stick`) to cycle its RGSS1 or system action, reset to preset defaults, and save globally (`controls.ini`) or per-game (`saves/<slug>/controls.ini`) without leaving the game.
* **`SELECT` Override & Touch Masking:** `Input3ds::set_touch_blocked_rect` masks active HUD regions (and the full `320×240` surface on `[WATCH]`/`[CTRL]` or while a custom `PocketXP::BottomScreen` owns the screen) so bottom-screen UI taps do not leak into the game's virtual mouse pointer. When a game or drop-in plugin attaches a custom `PocketXP::BottomScreen` canvas, pressing `SELECT` ALWAYS toggles between that custom canvas and PocketXP's built-in system HUD (suppressing `BottomScreen` touch delivery while the system HUD is visible).
* **Persistent Preferences (`sdmc:/3ds/pocketxp/config.ini`):** Runtime HUD toggles (`stretch`, `smooth`, `turbo`, `touch_mode`, `hud_expanded`, `autosave_minutes`, and opt-in `plugins_enabled`) are persisted atomically via `.tmp` staging to `sdmc:/3ds/pocketxp/config.ini` and restored on boot; explicit keys in `sdmc:/pocketxp_3ds_autorun` continue to override `config.ini` for automated QA runs.

## Deterministic Host Testing CLI
The desktop host runner (`pocketxp`) supports scriptable headless QA without a windowing server:
* `--press <frame[:btn]>` and `--press <start-end:btn>` for single-frame triggers or inclusive multi-frame button holds.
* `--text <frame:string>` to queue UTF-8 strings into `Input.gets` at exact frame indices.
* `--save-dir <dir>` to isolate writable saves during automated runs and `--profile` to log boot, frame-time, and peak RSS metrics.

## Text Input (`swkbd`)
When Ruby scripts enable `Input.text_input = true` (or invoke text entry dialogs), PocketXP bridges to `libctru`'s native system keyboard (`swkbdInputText`) and feeds UTF-8 characters into `Input.gets`.

[^hardware-3ds]: Nintendo 3DS Hardware Reference
[^libctru-ndsp]: devkitPro libctru Library
