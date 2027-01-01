---
type: Compatibility Spec
title: RGSS1 and Compatibility Contract
description: Required RGSS1 API surface, mkxp-z extensions, Ruby 1.8 to 3.x bridging strategy, and Win32API/MiniFFI shims.
tags: [rgss1, ruby, compatibility, mkxp-z, win32api, marshal]
status: draft
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-01T17:35:00Z" }
sources:
  - id: ruby-marshal
    resource: https://docs.ruby-lang.org/en/3.1/marshal_rdoc.html
    title: Ruby Marshal Format 4.8 Specification
    author: "team:ruby-lang"
  - id: audio-input
    resource: ../architecture/audio-and-input.md
    title: Audio and Input Specification
---

# Target Compatibility Scope

PocketXP targets two generations of RGSS1 projects through a single **CRuby 3.1/3.2** core:

1. **Modern `mkxp-z`-compatible RGSS1 projects (Ruby 3.x native).**
2. **Legacy RGSS1 projects (authored for Ruby 1.8.1/1.8.7 and Windows `Win32API`).**

# Core RGSS1 API Surface

All standard RGSS1 classes and modules must match reference behavior and `Marshal 4.8` binary layouts (`_dump` / `_load`):[^ruby-marshal]

* **Value Types:** `Table` (1D/2D/3D `int16` array), `Color` (4× `double` RGBA), `Tone` (4× `double` RGB+gray), `Rect` (4× `int32`), `Font` (name, size, bold, italic, color, shadow/outline extensions).
* **Graphics Objects:** `Bitmap` (`new`, `dispose`, `width`/`height`/`rect`, `blt`, `stretch_blt`, `fill_rect`, `gradient_fill_rect`, `clear`, `get_pixel`/`set_pixel`, `hue_change`, `draw_text`, `text_size`), `Sprite` (`bitmap`, `src_rect`, `viewport`, `x`/`y`/`z`, `ox`/`oy`, `zoom_x`/`zoom_y`, `angle`, `mirror`, `bush_depth`, `opacity`, `blend_type`, `color`, `tone`, `flash`, `wave_amp`/`wave_length`/`wave_speed`/`wave_phase`), `Plane`, `Tilemap`, `Window`, `Viewport`.
* **Modules & Globals:** `Graphics` (`update`, `freeze`, `transition`, `frame_reset`, `frame_rate`, `frame_count`, `resize_screen`, `snap_to_bitmap`), `Audio` (`bgm_*`, `bgs_*`, `me_*`, `se_*`), `Input`, `RPG` classes, `load_data`, `save_data`, `RGSSReset`, `RGSSError`, `RGSSAD` v1/v2 decryption.

# Modern `mkxp-z` Extension Surface

* **`System` module:** `System::VERSION`, `System::CONFIG`, `System.data_directory`, `System.platform`, `System.window_title`, `System.window_title=`, `System.mouse_in_window`, `System.is_really_windows?` (`false`), `System.uptime`.
* **`Input` extensions:** `pressex?`, `triggerex?`, `repeatex?`, `release?`, `releaseex?`, `time?`, `timeex?`, `mouse_x`, `mouse_y`, `scroll_v`, `text_input`, `text_input=`, `gets`, `raw_key_states` (bridged to 3DS controls and bottom touchscreen).[^audio-input]
* **`Graphics` extensions:** `resize_screen`, `average_frame_rate`, `delta`, `width`, `height`, `screenshot`, `play_movie` (graceful no-op/stub on 3DS).
* **`Bitmap` extensions:** `raw_data`, `raw_data=`, `mega?` (for paginated tilesets), `blur`, `radial_blur`.
* **Configuration:** `mkxp.json` parsing (`rgssVersion`, `gameFolder`, `RTP`, `preloadScript`, `fixedAspectRatio`, `smoothScaling`, `frameSkip`, `binding`).

# Ruby 1.8 → Ruby 3.x Bridging Strategy

| Compatibility Gap | Mitigation Layer |
| :--- | :--- |
| **Syntax removed in 1.9+** (`when x:`, `if cond:`, `while cond:`, `\|@ivar\|` block params) | Non-destructive AST pre-pass in `pxp-pack` (stored in `SCRIPT_PATCH` inside `.pxp`) plus optional load-time rewrite hook in direct mode. |
| **Removed methods & constants** (`File.exists?`, `Dir.exists?`, `Fixnum`, `Bignum`, `TRUE`, `FALSE`, `NIL`, `String#each`, `String#to_a`, `Array#nitems`, `Object#id`/`type`, `Config`) | Built-in Ruby `preload` compatibility script loaded before `Scripts.rxdata`. |
| **Encoding errors** (`Marshal 4.8` `ASCII-8BIT` vs UTF-8 scripts) | Permissive default external/internal encoding setup and safe string coercion helpers in `load_data` and `Bitmap#draw_text`. |
| **Semantic edge cases** (e.g., `"abc"[0]` returning `Integer` in 1.8 vs `String` in 3.x) | Documented diagnostics in `pxp-pack` AST scanner; fallback option to evaluate a secondary legacy CRuby build target only if real-world testing proves it necessary. |

# `Win32API` / `MiniFFI` Native Shim Table

PocketXP provides built-in `Win32API` (aliased as `MiniFFI`) that intercepts common Windows DLL imports natively without dynamic libraries:

| DLL | Shimmed Functions | PocketXP Behavior |
| :--- | :--- | :--- |
| `user32` | `GetKeyState`, `GetAsyncKeyState` | Queries unified `Input` / touch-mouse state by Windows VK code.[^audio-input] |
| `user32` | `GetCursorPos`, `ScreenToClient` | Returns bottom-screen touch-mouse coordinates scaled to game resolution.[^audio-input] |
| `user32` | `GetClientRect`, `GetWindowRect`, `FindWindow`, `FindWindowEx`, `GetActiveWindow`, `GetForegroundWindow`, `ShowCursor`, `SetWindowText` | Returns virtual viewport bounds, synthetic window handle, or updates runtime metadata safely. |
| `kernel32` | `GetPrivateProfileString`, `WritePrivateProfileString` | Reads/writes `.ini` files inside the game's VFS / save directory. |
| `kernel32` | `RtlMoveMemory`, `MultiByteToWideChar` | Safe bounded memory copy / UTF-8↔UTF-16 conversion. |
| `gdi32` | `AddFontResource`, `RemoveFontResource` | Registers/unregisters TTF fonts with FreeType font manager. |
| `winmm` | `timeGetTime` | Monotonic millisecond uptime (`osGetTime()`). |
| `shell32` | `SHGetFolderPath` | Maps to per-game save directory on SD card. |
| *Other* | Any unrecognized DLL/symbol | Logs warning once and returns `0` / empty string without crashing. |

[^ruby-marshal]: Ruby Marshal Format 4.8 Specification
[^audio-input]: Audio and Input Specification
