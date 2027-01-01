---
type: Specification
title: Audio and Input Specification
description: Core 2 ndsp DSP-ADPCM/Tremor audio streaming, 3DS HID mapping, bottom-screen touch-to-mouse, and swkbd integration.
tags: [audio, ndsp, adpcm, input, touch, mouse, 3ds]
status: draft
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-01T17:35:00Z" }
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
| **ME** | 2 (L/R stereo) | One-shot fanfare; temporarily pauses/ducks BGM and resumes cleanly on completion. |
| **SE** | 16–18 | Short clips cached in `linearAlloc` (LRU pool) for zero-latency polyphonic playback. |

## Supported Formats

1. **DSP-ADPCM (`AUD_ADPCM` in `.pxp`, primary):** Hardware-decoded directly by the 3DS DSP (`NDSP_FORMAT_MONO_ADPCM` paired for stereo, supplying 16 predictor coefficients via `ndspChnSetAdpcmCoefs`) at near-zero ARM11 CPU cost.[^libctru-ndsp] See [PXP Archive Format (v1)](../specs/pxp-archive-format.md).
2. **OGG Vorbis (direct mode fallback):** Decoded on Core 2 via integer-only `libvorbisidec` (Tremor) from `3ds-portlibs`, honoring Vorbis comment tags `LOOPSTART` and `LOOPLENGTH`.
3. **WAV PCM:** Streamed or cached directly as `NDSP_FORMAT_MONO_PCM16` / `NDSP_FORMAT_STEREO_PCM16`.
4. **MIDI:** Not synthesized in real time on 3DS (SoundFont RAM/CPU cost is prohibitive); `pxp-pack` pre-renders MIDI tracks offline to looped DSP-ADPCM.

All `ndspWaveBuf` payloads MUST be allocated via `linearAlloc` and flushed with `DSP_FlushDataCache` prior to `ndspChnWaveBufAdd`.[^libctru-ndsp]

# Input, Touch-to-Mouse, and Soft Keyboard

## Standard RGSS1 & Extended `mkxp-z` Input
* Maps 3DS physical controls (D-Pad, Circle Pad, A/B/X/Y, L/R, ZL/ZR, C-Stick, Start/Select) to RGSS1 logical buttons (`UP`/`DOWN`/`LEFT`/`RIGHT`, `A`/`B`/`C`, `X`/`Y`/`Z`, `L`/`R`, `F5`–`F9`) via user-editable profiles.
* Implements extended `mkxp-z` checks (`Input.pressex?`, `triggerex?`, `repeatex?`, `release?`, `releaseex?`, `time?`, `timeex?`) mapping both SDL scancode symbols and Windows Virtual-Key codes. See [RGSS1 and Compatibility Contract](../specs/rgss1-compatibility.md).

## Bottom Touchscreen (`320×240`) as Virtual Mouse
The bottom screen acts as a unified pointer device feeding **both** modern `mkxp-z` (`Input.mouse_x`, `Input.mouse_y`, `pressex?(0x01)`) and legacy `Win32API` shims (`GetCursorPos`, `ScreenToClient`, `GetAsyncKeyState(0x01)`):

* **Absolute mode:** Maps touch coordinates `(tx, ty)` in `320×240` directly to virtual game coordinates `(0..game_w, 0..game_h)` (e.g., `512×384` or `640×480`).
* **Relative touchpad mode:** Dragging moves a software cursor overlay; tapping triggers left-click, with optional hardware button bindings for right-click (`0x02`).
* **Utility bar / Overlay:** Toggleable edge bar on the bottom screen provides quick access to hotkey macros (F5/F8/speed-up), scaling toggle, on-device profiler, and soft keyboard.

## Text Input (`swkbd`)
When Ruby scripts enable `Input.text_input = true` (or invoke text entry dialogs), PocketXP bridges to `libctru`'s native system keyboard (`swkbdInputText`) and feeds UTF-8 characters into `Input.gets`.

[^hardware-3ds]: Nintendo 3DS Hardware Reference
[^libctru-ndsp]: devkitPro libctru Library
