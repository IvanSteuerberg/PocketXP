---
type: Compatibility Spec
title: RGSS1 and Compatibility Contract
description: Required RGSS1 API surface, mkxp-z extensions, Ruby 1.8 to 3.x bridging strategy, and Win32API/MiniFFI shims.
tags: [rgss1, ruby, compatibility, mkxp-z, win32api, marshal]
status: active
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-02T12:35:00Z" }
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

* **`System` & `MKXP` modules:** `System::VERSION`, `System::CONFIG`, `System.data_directory`, `System.platform`, `System.window_title`, `System.window_title=`, `System.mouse_in_window`, `System.is_really_windows?` (`false`), `System.uptime`; `$MKXP = true`, `MKXPError`, `MKXP.puts`, `MKXP.data_directory`, `MKXP.raw_key_states`, `MKXP.desensitize`, `MKXP.launch`, and offline `HTTPLite` / `HTTPLite::JSON.parse` stub.
* **`Input` extensions:** `pressex?`, `triggerex?`, `repeatex?`, `release?`, `releaseex?`, `time?`, `timeex?`, `mouse_x`, `mouse_y`, `scroll_v`, `text_input`, `text_input=`, `gets`, `raw_key_states`, plus `Input::ACTION`..`AUX2` and `MOUSELEFT`/`MOUSEMIDDLE`/`MOUSERIGHT` constants (bridged to 3DS controls and bottom touchscreen).[^audio-input]
* **`Graphics`, `Audio`, `Sprite` & `Bitmap` extensions:** `Graphics.resize_screen`, `average_frame_rate`, `delta`, `width`, `height`, `screenshot`, `play_movie` (graceful no-op on 3DS); 5-argument `Audio.bgm_play` (with start offset); `Sprite#pattern` / `pattern_tile` / `pattern_opacity` / `pattern_blend_type` / `pattern_zoom_x/y` / `pattern_scroll_x/y` and `src_rect` preservation when reassigned the same `Bitmap`; `Bitmap#raw_data`, `raw_data=`, `mega?`, `animated?`, `blur`, `radial_blur`; `RPG::Cache` helper module.
* **VFS Streaming, Archive Save Overlay & Atomic Save Protection:** `PocketXP::VfsReadStream` (16 KiB read-ahead supporting `read`, `readpartial`, `getbyte`/`getc`/`readbyte`/`readchar`, `each_byte`, `gets`/`readline`/`readlines`/`each_line`/`each`, `seek`/`pos`/`rewind`/`flush`/`to_io`), extensionless packed `.pxp` media alias resolution, `IO.include` mixin mirroring onto both `StringIO` and `VfsReadStream`, and a sandboxed archive-mode relative save overlay (`PocketXP::Vfs.archive_mode?`, `save_overlay_path`, `dir_exist?`) that transparently routes relative writes/mkdirs/deletes/unlinks/renames into `save_directory` while rejecting absolute paths, `..` traversals, and embedded NUL bytes. All truncating writes inside `save_directory` (`save_data`, `File.open` block/non-block, `File.write`/`binwrite`, `IO.write`/`binwrite`) use crash-safe staging to a sibling `.tmp` file (`fflush`/`fsync`), rotate prior saves into `.bak1` → `.bak2` → `.bak3` rolling backups, and atomically rename `.tmp` into place (`PocketXP::Vfs.restore_latest_backup(path)` restores the newest backup cleanly).
* **Configuration:** `mkxp.json` parsing (`rgssVersion`, `gameFolder`, `RTP`, `preloadScript`, `fixedAspectRatio`, `smoothScaling`, `frameSkip`, `binding`).

# PocketXP Native Runtime Extensions

* **Periodic Autosave (`PocketXP::Autosave`):** Clean-room Ruby API providing `register(&block)`, `clear_callback`, `interval_minutes`/`=`, `interval_seconds`/`=`, `last_saved_at`, `badge_active?`, `safe_to_save?`, and `trigger_now(force = false)`. When no custom callback is registered, PocketXP provides a generic RGSS1 overworld-idle guard (`safe_to_save?` requires an idle `Scene_Map` with stationary `$game_player`, no active map interpreter, no message/battle/menu/transfer/save-disabled state, and no active `Graphics.freeze`/transition) and writes `Autosave.rxdata` through the atomic `.bak1..3` save pipeline (preferring `Scene_Save#write_save_data` when available, otherwise snapshotting standard RGSS1 `$game_*` globals). Successful autosaves briefly display a non-intrusive `AUTOSAVED` status badge on the 3DS bottom HUD.
* **Opt-In User Drop-In SD Plugins:** When `plugins_enabled = 1` in `sdmc:/3ds/pocketxp/config.ini` (or `EngineOptions::enable_plugins = true`), PocketXP loads sorted `.rb` files from `sdmc:/3ds/pocketxp/plugins/*.rb` followed by per-game `sdmc:/3ds/pocketxp/plugins/<slug>/*.rb` immediately before `Main` (after game classes are defined). Every plugin is evaluated in a rescued scope so syntax or runtime errors never crash the game and are exposed via `PocketXP.loaded_plugins` and `PocketXP.plugin_errors`.
* **Native 3DS Dual-Screen API (`PocketXP::BottomScreen`):** Clean, generic, backward-compatible Ruby API exposing `available?`, `width` (`320`), `height` (`240`), `bitmap`/`bitmap=`, `create_bitmap`, `active?`, `system_hud_active?`, `touch_x`, `touch_y`, `touch_pressed?`, `touch_triggered?`, and `touch_released?`. Assigning a `Bitmap` (typically `320×240`) uploads RGBA changes (skipping unchanged frames via `Bitmap::revision()`) to `GraphicsCitro3DBackend`'s bottom-screen texture and routes raw `320×240` bottom-screen touches directly to the game/plugin. On single-screen platforms, `available?` and `active?` return `false` and all calls are safe no-ops. Pressing `SELECT` on 3DS ALWAYS toggles between the custom `BottomScreen` canvas and PocketXP's built-in system HUD (suppressing `BottomScreen` touch delivery while the system HUD is shown) so users never lose access to scaling, turbo, autosave, Watch HUD, or `EXIT`.[^audio-input]

# Ruby 1.8 → Ruby 3.x Bridging Strategy

| Compatibility Gap | Mitigation Layer |
| :--- | :--- |
| **Syntax removed in 1.9+** (`when x:`, `if cond:`, `while cond:`, `\|@ivar\|` block params, `Invalid next` inside `def`) | Lexer-aware `Ruby18Rewriter` (both offline in `pxp-pack` and automatically on load-time `SyntaxError`) plus `Invalid next` -> `return` retry and CRLF normalization. |
| **Top-level `proc { return }` (`LocalJumpError` in 3.x)** | Pre-pass in `Ruby18Rewriter` rewrites top-level `proc { ... return ... }` (outside any `def`, tracking balanced `while/until/for ... do` headers) to `lambda` while preserving in-method procs and nested `def`s. |
| **Byte-oriented `String#[]` & `IO#getc`** (`"abc"[0]` returning `Integer` in 1.8) | `PocketXP::LegacyByte` (`String` subclass supporting both String and Integer arithmetic/comparisons/case equality) installed via C-level `String#[]`/`slice` that preserves Regexp `$~`/`$1` backreferences and avoids recursion when scripts monkey-patch `String#getbyte`; `IO`/`StringIO#getc` & `readchar` return `Integer` bytes. |
| **Top-level `Kernel.respond_to?` visibility** | Singleton fallback on `Kernel.respond_to?` inspects `Object.private_instance_methods(false)` so legacy feature probes see top-level `def` helpers without breaking native methods. |
| **Removed methods, constants & ENV defaults** (`File.exists?`, `Dir.exists?`, `Fixnum`, `Bignum`, `TRUE`, `FALSE`, `NIL`, `String#each`, `String#to_a`, `Array#nitems`, `Object#id`/`type`, `Config`, `Thread.critical`, `ENV['TEMP']`/`TMP`) | Built-in Ruby `preload` compatibility script (`runtime/scripts/rgss1_preload.rb`, byte-synced with `rgss1_preload.hpp` by CI) loaded before `Scripts.rxdata`. |
| **Encoding errors** (`Marshal 4.8` `ASCII-8BIT` vs UTF-8 scripts & regexes) | Depth-capped recursive UTF-8 re-tagging of valid `ASCII-8BIT` strings returned by `load_data` (`Marshal.load`), automatic `# encoding: ascii-8bit` retry on legacy byte regexes, and safe string coercion in `Bitmap#draw_text`. |

# `Win32API` / `MiniFFI` Native Shim Table

PocketXP provides built-in `Win32API` (aliased as `MiniFFI`) that intercepts common Windows DLL imports natively without dynamic libraries:

| DLL | Shimmed Functions | PocketXP Behavior |
| :--- | :--- | :--- |
| `user32` | `GetKeyState`, `GetAsyncKeyState`, `GetKeyboardState`, `MapVirtualKey`, `ToUnicode` | Queries unified `Input` / touch-mouse state by Windows VK code.[^audio-input] |
| `user32` | `GetCursorPos`, `ScreenToClient` | Returns bottom-screen touch-mouse coordinates scaled to game resolution, or `(-1, -1)` when `!pointer.in_window`.[^audio-input] |
| `user32` | `GetClientRect`, `GetWindowRect`, `GetSystemMetrics`, `FindWindow`, `FindWindowEx`, `GetActiveWindow`, `GetForegroundWindow`, `GetWindowThreadProcessId`, `ShowCursor`, `ShowWindow`, `SetWindowPos`, `SetWindowLong`, `SetWindowText`, `GetDC`, `ReleaseDC`, `PostMessage`, `SendMessage`, `SetCapture`, `ReleaseCapture`, `RegisterHotKey`, `UnregisterHotKey` | Returns virtual viewport bounds, synthetic handles, or updates runtime metadata safely. |
| `kernel32` | `GetPrivateProfileString`, `WritePrivateProfileString`, `WriteProfileString` | Sandboxed `.ini` read/write inside `save_directory` / `game_directory`. |
| `kernel32` | `RtlMoveMemory`, `MultiByteToWideChar`, `WideCharToMultiByte` | Bounded memory copy (supporting synthetic pointer handles from `SHGetKnownFolderPath`) and UTF-8↔UTF-16LE conversion. |
| `kernel32` | `GetCurrentThreadId`, `GetCurrentProcess`, `GetCurrentProcessId`, `SetPriorityClass`, `GetUserDefaultLangID`/`LCID`/`UILanguage`, `GetModuleHandle`, `LoadLibrary`, `GetSystemPowerStatus`, `AllocConsole`, `FormatMessage` | Returns deterministic safe values (e.g., `0x0409` lang ID, AC online power status). |
| `gdi32` | `AddFontResource`, `RemoveFontResource`, `CreateCompatibleDC`, `CreateCompatibleBitmap`, `SelectObject`, `BitBlt`, `GetDIBits`, `DeleteObject`, `DeleteDC` | Registers/unregisters TTF fonts with FreeType2; safe synthetic GDI handles. |
| `winmm` | `timeGetTime`, `mciSendString`, `waveOutClose` | Monotonic millisecond uptime (`osGetTime()`); safe audio stubs. |
| `shell32` | `SHGetFolderPathA/W`, `SHGetKnownFolderPath` | Maps to per-game `save_directory`; `SHGetKnownFolderPath` allocates a bounded synthetic 32-bit UTF-16LE handle readable via `RtlMoveMemory` and releasable via `ole32!CoTaskMemFree`. |
| `advapi32` | `RegOpenKey`, `RegOpenKeyEx`, `RegQueryValueEx`, `RegCloseKey`, `GetUserNameA/W` | Synthetic empty registry (triggers clean fallbacks) and `"Player"` ANSI/UTF-16LE username. |
| `ole32` / `msvcrt` | `CoTaskMemFree`, `_read`, `_write` | Releases synthetic `SHGetKnownFolderPath` handles; safe stubs. |
| *Other* | Any unrecognized DLL/symbol | Logs warning once and returns `0` / empty string without crashing. |

[^ruby-marshal]: Ruby Marshal Format 4.8 Specification
[^audio-input]: Audio and Input Specification
