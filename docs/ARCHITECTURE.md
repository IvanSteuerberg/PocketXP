# PocketXP Technical Architecture

This document defines the architectural blueprint for **PocketXP**: a hybrid clean-room RGSS1 runtime for Nintendo 3DS homebrew (prioritizing **New 3DS**) paired with a PC optimization packer (`pxp-pack`) and a desktop host backend for rapid testing.

---

## 1. Hardware Constraints & Memory Budget (New 3DS Target)

| Hardware Resource | Old 3DS | New 3DS (Primary) | Architectural Consequence |
| :--- | :--- | :--- | :--- |
| **CPU** | 2× ARM11 @ 268 MHz (1 app core) | 4× ARM11 @ 804 MHz + 2 MB L2 (Core 0 & Core 2 app; optional slice of Core 1) | CRuby runs interpreted YARV (no ARMv6K JIT). Dedicate Core 0 to Ruby VM + GPU submit, Core 2 to audio & async I/O. |
| **Application FCRAM** | 64 MB | **124 MB** (up to 178 MB in extended `.cia` mode) | Strict budget across Ruby heap, deserialized data, linear texture cache, and audio buffers. |
| **VRAM** | 6 MB | 6 MB (+2 MB usable extra) | Screen framebuffers consume ~1.5–2 MB. **Render targets MUST live in VRAM**; never allocate per-Bitmap FBOs. |
| **PICA200 Textures** | Max **1024×1024**, power-of-two, Morton swizzled | Same | Paginate tall tilesets (`256×N`) into ≤1024×1024 sheets; prefer `ETC1A4` / `RGBA5551` / `RGBA4444` in linear FCRAM. |
| **Storage (SD / FAT32)** | ~10 MB/s seq | ~12–25 MB/s seq, poor random I/O | Eliminate thousands of loose file lookups via single-file `.pxp` indexed archives. |
| **Audio (`ndsp`)** | 24 HW voices, native DSP-ADPCM | Same | Pre-transcode audio (including MIDI) to DSP-ADPCM for near-zero ARM11 CPU cost. |

### Target New 3DS RAM Budget (124 MB FCRAM)

- **CRuby VM + Ruby Heap + GC headroom:** ~35–45 MB (tunable GC parameters)
- **Linear FCRAM Texture Pool (LRU cache + active bitmaps):** ~40–50 MB
- **Audio streaming ring buffers + cached SEs:** ~8–12 MB
- **Engine core, FreeType glyph cache, file index, stacks:** ~10–15 MB
- **Safety margin (prevent OOM spikes):** ~10–15 MB

---

## 2. High-Level System Components

```
+-------------------------------------------------------------------+
|                        PC Tooling (Optional)                      |
|  pxp-pack: Folder / RGSSAD -> .pxp indexed archive                |
|   - Tileset slicer (<=1024x1024) + PICA200 swizzle (ETC1A4/16bit) |
|   - Audio transcoder -> DSP-ADPCM (preserving LOOPSTART/LENGTH)   |
|   - Ruby 1.8 -> 3.x non-destructive AST compatibility pass        |
+---------------------------------+---------------------------------+
                                  | .pxp (or raw folder / RGSSAD)
                                  v
+-------------------------------------------------------------------+
|                      PocketXP Runtime Core (C++17)                |
|  +-----------------------+  +----------------------------------+  |
|  | Embedded CRuby 3.x    |  | RGSS1 + mkxp-z API Surface       |  |
|  | - Static lib (newlib) |<-| - Table, Color, Tone, Rect       |  |
|  | - Marshal 4.8 + Zlib  |  | - Bitmap, Sprite, Plane, Window  |  |
|  | - Ruby 1.8 preload    |  | - Tilemap, Viewport, Graphics    |  |
|  | - Win32API/MiniFFI    |  | - Audio, Input, System, mkxp.json|  |
|  +-----------------------+  +----------------------------------+  |
|                                 |                                 |
|                Platform Abstraction Layer (PAL)                   |
|          +----------------------+----------------------+          |
|          v                                             v          |
|  +---------------------------+        +------------------------+  |
|  | 3DS Backend (devkitARM)   |        | Host Backend (Desktop) |  |
|  | - citro3d PICA200 TEV GPU |        | - Headless / SDL2      |  |
|  | - linearAlloc LRU cache   |        | - Synthetic test suite |  |
|  | - ndsp Core 2 audio       |        | - CI & valgrind/ASan   |  |
|  | - HID + Touch->Mouse/swkbd|        |                        |  |
|  +---------------------------+        +------------------------+  |
+-------------------------------------------------------------------+
```

---

## 3. Graphics Pipeline (`citro3d` / PICA200)

### Hybrid `Bitmap` Model
Unlike desktop OpenGL engines that bind an FBO per `Bitmap`, PocketXP separates **pixel storage** from **GPU rendering**:

1. **Static Packed Bitmaps (`.pxp`):** Loaded directly as pre-swizzled `C3D_Tex` (`ETC1A4`, `RGBA5551`, or `RGBA4444`) in `linearAlloc`. Zero PNG decoding, zero CPU swizzling. If Ruby scripts mutate them (`set_pixel`, `blt`, `draw_text`, `hue_change`), they promote copy-on-write to a mutable linear RGBA buffer.
2. **Mutable / Dynamic Bitmaps:** Backed by a CPU-side pixel buffer in FCRAM (`RGBA8` or `RGBA4`/`5551`) where `blt`, `stretch_blt`, `fill_rect`, `draw_text` (FreeType), `hue_change`, and `get_pixel` execute fast without VRAM pressure or GPU readback stalls. Dirty regions are converted/swizzled into a pooled `C3D_Tex` in `linearAlloc` before draw submission (using GX transfer / optimized ARM11 routines).
3. **LRU Texture Residency:** GPU-ready textures live in a bounded `linearAlloc` LRU cache; least-recently-used textures evict cleanly back to disk/compressed backing when memory pressure rises.

### PICA200 Compositor (`Graphics.update`)
- All scene graph primitives (`Tilemap`, `Sprite`, `Plane`, `Window`, `Viewport`) compose on the **PICA200 GPU** inside a single virtual render target (or directly to the top screen framebuffer when no post-effect is active).
- **TEV Stage Mapping:** Fixed-function PICA200 TEV stages implement RGSS1 `opacity`, `Color` blend (flash/tint), `Tone` (RGB offset + grayscale saturation), and `blend_type` (normal, additive, subtractive).
- **PICASO Vertex Shader:** Handles 2D transforms (`ox`/`oy`, `zoom_x`/`zoom_y`, `angle`, `mirror`), `Viewport` clipping, and horizontal strip displacement for `Sprite#wave_amp` / `bush_depth`.
- **VRAM Reservation (6 MB total):**
  - Top + Bottom screen double-buffered framebuffers (~1.5–2 MB).
  - 1–2 offscreen VRAM render targets (e.g., `512×512` / `640×480` power-of-two container) strictly for `Graphics.freeze`, `Graphics.transition` (transition mask pass), `Graphics.snap_to_bitmap`, and aspect-preserving downscale to `400×240`.
- **Tall Tileset Pagination:** Any tileset exceeding `1024 px` height is transparently split into sequential `256×1024` (or `512×1024` packed) texture pages; `Tilemap` batches draw calls per texture page and Z-priority row.

---

## 4. Audio Pipeline (`ndsp` + Core 2)

- Dedicated **Core 2** worker thread on New 3DS manages all audio decoding and streaming.
- **BGM / BGS:** Streamed via double-buffered `ndspWaveBuf` blocks in `linearAlloc` (`DSP_FlushDataCache` before submit).
  - Primary format (`.pxp`): Hardware-decoded **DSP-ADPCM** (stereo split across 2 synced mono channels if needed) with sample-accurate `LOOPSTART`/`LOOPLENGTH` support and pitch modulation via `ndspChnSetRate`.
  - Fallback format (direct mode): OGG Vorbis via `libvorbisidec` (Tremor) + WAV PCM.
- **SE / ME:** Short clips cached in linear RAM as DSP-ADPCM or PCM16 for zero-latency triggering across remaining `ndsp` channels.

---

## 5. Compatibility Layer (Modern `mkxp-z` & Legacy RGSS1)

### Ruby Runtime Strategy
- **Primary VM:** Statically linked **CRuby 3.1/3.2** built against `devkitARM` + `libctru` + `newlib`.
- **Legacy RGSS1 (Ruby 1.8) Bridging:**
  1. **PC AST Pre-pass (`pxp-pack`):** Non-destructively rewrites Ruby 1.8 syntax errors (`when x:`, `if x:`, `|@ivar|` block params, etc.) when generating `.pxp` packages, storing patched bytecode/scripts inside the archive without touching source projects.
  2. **Built-in `preload` shim layer:** Restores removed Ruby 1.8/2.x helpers (`File.exists?`, `Dir.exists?`, `Fixnum`/`Bignum`, `TRUE`/`FALSE`/`NIL`, `String#each`, `Array#nitems`, `Object#id`/`type`, encoding tolerance for `Marshal 4.8` strings).
  3. **Fallback plan (if required later):** Modular VM interface so a secondary legacy CRuby build target can be evaluated only if real-world testing exposes unresolvable 1.8 semantic edge cases.

### `Win32API` / `MiniFFI` & Touch-to-Mouse
- Built-in `Win32API` (aliased as `MiniFFI`) intercepts well-known DLL/function signatures natively:
  - `user32`: `GetKeyState`, `GetAsyncKeyState`, `GetCursorPos`, `ScreenToClient`, `GetClientRect`/`GetWindowRect`, `FindWindow`, `ShowCursor`, `SetWindowText`.
  - `kernel32`: `GetPrivateProfileString`/`WritePrivateProfileString`, `RtlMoveMemory`, `MultiByteToWideChar`.
  - `gdi32`: `AddFontResource`.
  - `winmm`: `timeGetTime`.
  - `shell32`: `SHGetFolderPath`.
- Unrecognized DLL calls log cleanly and return safe defaults instead of crashing.
- **Bottom Touchscreen (`320×240`):** Unified pointer service supporting absolute scaling or relative touchpad mode, feeding both `Input.mouse_x`/`Input.mouse_y` + `Input.pressex?(0x01)` and legacy `GetCursorPos`/`GetAsyncKeyState(0x01)`.

---

## 6. `.pxp` Archive Format (Draft Specification)

A single flat file designed for O(1) lookup and zero-copy linear reads on 3DS SD cards:

- **Header:** Magic (`"PXP1"`), version, flags, entry count, string table offset, index table offset.
- **Index Table:** Sorted FNV-1a / xxHash64 path hashes -> `{ offset, size, uncompressed_size, asset_type, flags }`.
- **Asset Types:**
  - `RAW` / `LZ4`: Generic data files (`.rxdata`, JSON, scripts).
  - `TEX_PICA`: Pre-swizzled PICA200 texture header (original W/H, padded POT W/H, pixel format `ETC1A4`/`RGBA5551`/`RGBA4444`, page count for paginated tilesets) + raw GPU payload.
  - `AUD_ADPCM`: DSP-ADPCM header (sample rate, channels, ADPCM predictor coefs, `loop_start`, `loop_length`) + raw ADPCM frames.
  - `SCRIPT_PATCH`: Pre-transpiled Ruby scripts bundle replacing legacy 1.8 syntax where needed.
