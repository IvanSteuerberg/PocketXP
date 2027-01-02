---
type: Specification
title: Dual-Screen Plugin SDK Specification
description: Stable developer contract for PocketXP::BottomScreen, PocketXP::Autosave, drop-in SD Ruby plugins, 60 FPS dirty-region best practices, and SELECT system HUD override guarantees.
tags: [spec, plugins, dual-screen, bottom-screen, autosave, ruby, 3ds, sdk]
status: active
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-02T13:45:00Z" }
sources:
  - id: rgss1-compat
    resource: ./rgss1-compatibility.md
    title: RGSS1 and Compatibility Contract
  - id: audio-input
    resource: ../architecture/audio-and-input.md
    title: Audio and Input Specification
  - id: hardware-3ds
    resource: ../architecture/hardware-3ds.md
    title: Nintendo 3DS Hardware Reference
---

# Overview

PocketXP exposes a clean-room, backward-compatible Ruby developer API so game creators and community plugin authors can build native **Nintendo 3DS dual-screen** companion interfaces, touch shortcut pads, and custom safe-state autosave hooks without breaking single-screen desktop compatibility.[^rgss1-compat]

All APIs live under the `PocketXP` module and degrade safely to no-ops when running on single-screen platforms (where `PocketXP::BottomScreen.available?` returns `false`).

# Drop-In SD Card Plugin Loader

## Directory Layout & Activation

Drop-in Ruby plugins are **opt-in** to guarantee reproducible stock gameplay by default. Enable them in `sdmc:/3ds/pocketxp/config.ini`:

```ini
plugins_enabled = 1
```

When enabled, PocketXP discovers and executes `.rb` files in strict lexicographical order **after** RGSS1 scripts are evaluated and **before** `Main` starts:

1. **Global plugins:** `sdmc:/3ds/pocketxp/plugins/*.rb`
2. **Per-game plugins:** `sdmc:/3ds/pocketxp/plugins/<slug>/*.rb` (where `<slug>` is the sanitized lowercase archive/folder identifier matching `sdmc:/3ds/pocketxp/saves/<slug>/`)

## Error Isolation & Diagnostics

Every plugin file is evaluated inside an isolated exception boundary (`rescue Exception`). A syntax error, missing constant, or runtime exception inside a third-party plugin **never** crashes the game or blocks subsequent plugins.

* `PocketXP.loaded_plugins` → `Array<String>` of plugin paths loaded cleanly.
* `PocketXP.plugin_errors` → `Array<String>` of formatted diagnostics for any failed plugin.

# `PocketXP::BottomScreen` API Contract

The Nintendo 3DS bottom LCD has a fixed logical resolution of **`320 × 240`** pixels (`RGBA8888` CPU `Bitmap`, uploaded as `RGBA5551` into `GraphicsCitro3DBackend`'s dedicated bottom-screen texture).[^audio-input]

| Method | Return Type | Semantics |
| :--- | :--- | :--- |
| `PocketXP::BottomScreen.available?` | `Boolean` | `true` when the active PAL graphics backend supports a secondary bottom screen (3DS hardware and dual-screen host test harnesses); `false` on single-screen targets. |
| `PocketXP::BottomScreen.width` | `Integer` | Constant `320`. |
| `PocketXP::BottomScreen.height` | `Integer` | Constant `240`. |
| `PocketXP::BottomScreen.create_bitmap` | `Bitmap` | Allocates a fresh mutable `320 × 240` `Bitmap` ready to be assigned to `bitmap=`. |
| `PocketXP::BottomScreen.bitmap` | `Bitmap \| nil` | Currently attached custom bottom-screen canvas, or `nil` when using PocketXP's built-in HUD. |
| `PocketXP::BottomScreen.bitmap = bmp` | `Bitmap \| nil` | Attaches a `Bitmap` (recommended `320 × 240`) as the live bottom-screen canvas, or detaches with `nil` to return immediately to PocketXP's built-in HUD. |
| `PocketXP::BottomScreen.active?` | `Boolean` | `true` only when a non-disposed `bitmap` is attached **and** the player has not toggled the `SELECT` system HUD override. Plugins should skip drawing and ignore touches when `active?` is `false`. |
| `PocketXP::BottomScreen.system_hud_active?` | `Boolean` | `true` whenever PocketXP's built-in `[SYS]`/`[WATCH]`/`[CTRL]` HUD is currently visible on the bottom LCD. |
| `PocketXP::BottomScreen.touch_x` | `Integer` | Raw bottom-LCD touch X coordinate in `0..319`. |
| `PocketXP::BottomScreen.touch_y` | `Integer` | Raw bottom-LCD touch Y coordinate in `0..239`. |
| `PocketXP::BottomScreen.touch_pressed?` | `Boolean` | `true` while the stylus/finger is held on the bottom LCD (returns `false` when `active?` is `false`). |
| `PocketXP::BottomScreen.touch_triggered?` | `Boolean` | `true` on the single frame a new touch begins while `active?` is `true`. |
| `PocketXP::BottomScreen.touch_released?` | `Boolean` | `true` on the single frame a touch lifts while `active?` is `true`. |
| `PocketXP::BottomScreen.pulse_button(btn)` | `Boolean` | Injects a clean one-frame RGSS1 button press (`Input::X`, `Input::F5`, `Input::A`, `Input::L`, `Input::R`, etc.) into the PAL input backend. Ideal for touch shortcut pads. |

## `SELECT` System HUD Override Guarantee

Pressing the physical **`SELECT`** button on Nintendo 3DS is reserved by the runtime shell and **always** toggles between the active plugin's `PocketXP::BottomScreen` canvas and PocketXP's built-in system HUD (`[SYS]`, `[WATCH]`, `[CTRL]`).

* While the system HUD override is active, `PocketXP::BottomScreen.active?` returns `false`, `system_hud_active?` returns `true`, and raw touches are routed exclusively to the system HUD so the user never loses access to `FIT/FULL`, `SMOOTH/SHARP`, `1X/2X` turbo, `CTRL` remapping, `AUTOSAVE`, or `EXIT`.
* Pressing `SELECT` again (or tapping `APP`) seamlessly restores the plugin's canvas without disposing its `Bitmap`.

# `PocketXP::Autosave` API Contract

Backends write all files inside `sdmc:/3ds/pocketxp/saves/<slug>/` through PocketXP's crash-safe atomic writer (`.tmp` → flush → rotate `.bak1` → `.bak2` → `.bak3` → atomic rename).

| Method | Return Type | Semantics |
| :--- | :--- | :--- |
| `PocketXP::Autosave.register { ... }` | `Boolean` | Registers a custom Ruby block invoked when an autosave triggers. Return truthy if data was written; return `false` to skip notifying the HUD badge. |
| `PocketXP::Autosave.clear_callback` | `Boolean` | Restores PocketXP's default generic RGSS1 overworld saver (`Autosave.rxdata`). |
| `PocketXP::Autosave.safe_to_save?` | `Boolean` | Generic RGSS1 overworld-idle detector: `true` only when `$scene` is `Scene_Map`, the player is stationary, no interpreter/event/message/battle/menu/transfer is active, and `Graphics` is not frozen or transitioning. |
| `PocketXP::Autosave.interval_minutes` / `=` | `Integer` | Periodic autosave interval (`0` = off, `5`, `10`, `15` minutes). |
| `PocketXP::Autosave.interval_seconds` / `=` | `Float` | Fine-grained interval helper (primarily for testing). |
| `PocketXP::Autosave.trigger_now(require_safe = true)` | `Boolean` | Executes the autosave callback immediately (honoring `safe_to_save?` unless `require_safe` is `false`), flashes the `AUTOSAVED` HUD badge on success, and updates `last_saved_at`. |
| `PocketXP::Autosave.last_saved_at` | `Time \| nil` | Timestamp of the most recent successful autosave in this session. |
| `PocketXP::Autosave.badge_active?` | `Boolean` | `true` during the brief post-save HUD badge window. |

# 60 FPS Performance Best Practices (New 3DS)

The Nintendo 3DS ARM11 CPU runs CRuby bytecode interpreted at 804 MHz without a JIT.[^hardware-3ds] Well-behaved dual-screen plugins keep overhead well under **`0.5 ms/frame`**:

1. **Allocate once, reuse forever:** Create your `320 × 240` `Bitmap` once via `PocketXP::BottomScreen.create_bitmap` and mutate it in place. Never allocate a new `Bitmap` inside `Graphics.update` or `Scene#update`.
2. **Dirty-state signature caching (zero-work idle frames):** PocketXP tracks each `Bitmap`'s monotonic `revision()` counter and **skips GPU texture re-upload completely** when no pixel mutations occurred since the last frame. Cache a lightweight state tuple (e.g., `[actor_hp_sp_array, gold, map_id, pressed_tile]`) and only redraw changed regions when the signature changes.
3. **Skip work when hidden:** Guard your per-frame hook with `return unless PocketXP::BottomScreen.active?` so no CPU time is spent drawing while the user has the system HUD open.
4. **Hook `Graphics.update` safely via `Module#prepend` or alias chaining:** Wrap plugin logic in `begin ... rescue StandardError` so transient nil globals during title screens or scene transitions never interrupt gameplay.
5. **Avoid `Bitmap#blur` or `draw_text` every frame:** Use `fill_rect` for progress bars and borders, and re-render text only when numeric values or labels actually change.

# Reference Clean-Room Example Plugins

Three complete, MIT-licensed reference plugins ship in `examples/plugins/` and are verified on every commit by the host Ruby E2E suite:

1. `examples/plugins/01_rpg_party_hud_template.rb` — Generic RPG bottom-screen status dashboard displaying `$game_party.actors` (name, level, HP/SP bars), map ID, gold counter, and touch quick-action buttons with dirty-signature caching.
2. `examples/plugins/02_touch_shortcuts_pad.rb` — Customizable 6-tile (`3 × 2`) bottom-screen touch shortcut grid mapping stylus taps to `MENU (X)`, `SAVE`, `F5`, `RUN (A)`, `L`, and `R` with tap-highlight feedback.
3. `examples/plugins/03_autosave_custom_guard.rb` — Reference custom `PocketXP::Autosave.register` guard verifying `safe_to_save?` plus party-alive / switch safety before writing an atomic snapshot inside `System.data_directory`.

[^rgss1-compat]: RGSS1 and Compatibility Contract
[^audio-input]: Audio and Input Specification
[^hardware-3ds]: Nintendo 3DS Hardware Reference
