---
type: Specification
title: Graphics Pipeline Specification
description: Hybrid linear-RAM Bitmap model, bounded LZ4 page streaming, LRU texture cache, PICA200 TEV compositor, 2x turbo frame-skip, and >1024 px Tilemap pagination.
tags: [graphics, citro3d, pica200, bitmap, tilemap, tev]
status: active
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-02T04:30:00Z" }
sources:
  - id: hardware-3ds
    resource: ./hardware-3ds.md
    title: Nintendo 3DS Hardware Reference
  - id: citro3d-tex
    resource: https://github.com/devkitPro/citro3d
    title: devkitPro citro3d Library
    author: "team:devkitpro"
---

# Hybrid `Bitmap` Model

Because PICA200 offscreen render targets (`C3D_RenderTarget`) MUST reside inside the **6 MB VRAM** budget[^hardware-3ds][^citro3d-tex], PocketXP strictly avoids the OpenGL "FBO per `Bitmap`" architecture:

1. **Static Packed Bitmaps (`.pxp` `TEX_PICA`):**
   - Loaded directly into `linearAlloc` as pre-swizzled `C3D_Tex` (`ETC1A4` at 8 bpp, `ETC1` at 4 bpp, or `RGBA5551`/`RGBA4444` at 16 bpp).
   - Zero PNG decode and zero CPU Morton swizzling at load time; on 3DS, large transient decompression buffers (`>= 256 KiB`) use `linearAlloc` to keep the newlib heap unfragmented.
   - **Bounded 64 KiB Sliding-Window LZ4 Streaming:** Compressed `TEX_PICA` entries are decoded on demand through `lz4::WindowReader` (`runtime/src/vfs/lz4_window.hpp`), which keeps one fixed `64 KiB` (`1 << 16`) history window in scratch memory. Because a raw LZ4 match references at most `65535` bytes backwards, arbitrary page ranges can be read in non-decreasing order (including skipping earlier pages of a multi-page texture) while preserving match history across requested boundaries, with `finish()` validating the entire compressed block including the final page.
   - **Descriptor-Only `>= 256 KiB` Loading (`PackedPageLoader`):** Large `TEX_PICA` entries are registered from their compact descriptor/header metadata alone; page payloads are not materialized into FCRAM up front. `Bitmap::set_packed_page_loader` supplies each page on demand from `PxpArchiveVfs::read_slice` (uncompressed) or the sliding-window LZ4 reader (compressed).
   - **Post-Upload `packed_pages` Release:** Once a static `TEX_PICA` bitmap uploads its GPU textures, CPU-side `packed_pages` payloads are freed immediately and backed by a `set_packed_page_loader` callback. If a GPU texture is later evicted by LRU (detected via `IGraphicsBackend::texture_alive()`) or a script invokes CPU pixel reads/mutations (`get_pixel`, `set_pixel`, `blt`, `stretch_blt`, `fill_rect`, `draw_text`, `hue_change`), pages stream back on demand and promote **copy-on-write** to a mutable buffer.
   - **CPU-Visible Linear Texture Reuse (`IGraphicsBackend::packed_texture_data`):** Sampled `C3D_Tex` allocations live in CPU-visible `linearAlloc` FCRAM rather than VRAM render targets, so read-only CPU copies from a live pre-swizzled texture can query `packed_texture_data(handle, size)` and read the already-swizzled linear bytes directly without reloading or re-decoding pages. The hook returns `nullptr` when the texture was evicted, is not pre-swizzled, or the size does not match, cleanly falling back to the packed-page loader.
   - **Clipped 8×8 Tile `decode_region` / `blt` / `stretch_blt`:** Read-only pixel operations snapshot only the source rectangle they need (`Bitmap::decode_region`), intersecting it with each texture page and decoding in clipped 8×8 PICA200 Morton tile blocks. Large packed tilesets can therefore be blitted or stretched without snapshotting the full bitmap, self-blits are snapshotted safely, and out-of-range or clipped regions preserve exact top-left pixel semantics.
2. **Mutable / Dynamic Bitmaps:**
   - Maintain a CPU-accessible pixel buffer in FCRAM for immediate `blt`, `stretch_blt`, `fill_rect`, `clear`, `get_pixel`/`set_pixel`, `hue_change` (with `NaN` guard), and FreeType2 `draw_text` (aligning baseline with ascender + descender metrics to prevent bottom glyph clipping) without VRAM exhaustion or GPU readback stalls.
   - Track dirty bounds (`Rect`) and upload/swizzle into a pooled `C3D_Tex` in `linearAlloc` lazily on the next `Graphics.update`.
   - `Bitmap::detach_backend()` cleans up GPU handles deterministically during `EngineRuntime::shutdown()` before VM teardown to eliminate shutdown use-after-free hazards.
3. **LRU Texture Residency & Safe Deferred Deletion:**
   - GPU-bound textures occupy a bounded `linearAlloc` pool backed by `__ctru_linear_heap_size = 22 MiB` on New 3DS, which leaves a `~18.46 MiB` effective GPU texture budget once runtime audio/VFS allocations and the `2 MiB` linear headroom floor (`kLinearHeadroomFloorBytes`) are reserved.[^hardware-3ds]
   - The texture budget is computed at init as `min(target, linearSpaceFree() - 2 MiB)` (`44 MiB` nominal target on New 3DS, `14 MiB` on Old 3DS) and never spends below the `2 MiB` headroom floor needed for transient decompression, audio, and allocator fragmentation.
   - Destroyed or evicted `C3D_Tex` buffers are queued for deletion after `C3D_FrameSync()` so the PICA200 never samples freed linear memory mid-frame. **Mid-frame eviction hardening:** eviction prefers textures not touched in the current render epoch, flushes any active quad batch and invalidates cached GPU state that referenced the victim, and on a mid-frame `C3D_TexInit` failure schedules one older-epoch victim for deferred deletion so the next frame recovers linear headroom instead of churning live textures.

# PICA200 Compositor (`Graphics.update`)

All RGSS1 drawable objects (`Tilemap`, `Sprite`, `Plane`, `Window`, `Viewport`) compose on the PICA200 GPU via `citro3d`:

* **VRAM Allocation (strictly bounded):**
  * Top (`400×240`) and Bottom (`320×240`) screen framebuffers.
  * 1–2 offscreen VRAM render targets (e.g., `512×512` or `640×480` inside a `1024×512` POT surface) used exclusively for `Graphics.freeze`, `Graphics.transition` (transition mask pass), `Graphics.snap_to_bitmap`, and aspect-preserving downscale to the `400×240` top screen.
* **TEV Combiner Stages (6 stages available):**
  * Stage 0: Sample base texture × vertex opacity (`Sprite#opacity`, `Window#contents_opacity`).
  * Stage 1–2: RGSS1 `Tone` grayscale mix (`dot(rgb, luma)` interpolated by `tone.gray`) + signed RGB offset (`tone.red/green/blue`).
  * Stage 3: RGSS1 `Color` / `flash` alpha-weighted tint (`lerp(rgb, color.rgb, color.a)`).
  * Blending: Hardware `C3D_AlphaBlend` mapped to `blend_type` (`0` normal, `1` additive, `2` subtractive).
* **PICA200 Quad Batching, State Caching & Orientation:**
  * Consecutive `draw_quad` calls sharing `(texture_id, blend_type, tone, color)` and unchanged scissor rect batch into a single `C3D_DrawArrays` call (flushing VBO slices via `GSPGPU_FlushDataCache` before draw submission and deduplicating redundant `C3D_TexBind`/TEV/`C3D_SetScissor` state changes). `GraphicsContext` reuses internal scratch vectors across frames for zero per-frame scene-graph heap churn.
  * `configure_tev_for_cmd` reserves a TEV stage for `Color`/flash when active so mixed-sign `Tone` RGB offsets (`+` and `-`) and `Color` tint apply simultaneously within the 6-stage PICA200 budget.
  * Uses top-down `Mtx_Ortho` projection (`top = 0, bottom = h`) paired with inverted V texture coordinates (`1 - v`) and bottom-origin `C3D_SetScissor` translation for the 90°-rotated 3DS hardware framebuffers, matching top-left RGSS1 coordinates pixel-for-pixel.
* **Scene Graph & Drawable Semantics:**
  * Root-level drawables and `Viewport`s interleave cleanly by `(z, creation_order)`; each `Viewport` applies clipped scissor bounds, `Viewport#tone`, and a full-rect `Viewport#color` overlay after its children.
  * `Sprite` preserves `src_rect` when reassigned the same `Bitmap` instance and supports `Sprite#pattern` tiled/scrolled/zoomed/stretched overlays (skipping rotated/wave transforms to prevent AABB bleed and enforcing a minimum 4 px tile step).
  * `Window` renders non-stretched tiled frame borders and all 4 cursor border edges alongside 9-slice skin corners and `contents`.
  * `Tilemap` supports `flash_data` 12-bit RGB444 (`0xRGB`) 32-frame pulsing tile overlays on top of paginated ground/priority layers and 48-pattern autotiles.
* **2x Turbo Frame-Skip Mode (`GraphicsContext::set_turbo_mode`):**
  * When enabled, `GraphicsContext::update()` still advances game logic, timers, and animations on every VSync, but skips the PICA200 `begin_frame`/render/`end_frame`/present pass on odd frames—rendering every other frame for 2x speed at a 60 Hz VSync cadence.
  * Frames are **never** skipped while `Graphics.freeze` is active or a `Graphics.transition` is in progress, so freeze captures and transition masks stay complete and pixel-accurate. `rendered_frame_count()` tracks frames that actually rendered, and `turbo_mode()`/`set_turbo_mode()` expose the toggle to the 3DS bottom HUD and autorun config.
* **Bottom-Screen HUD Canvas:**
  * `GraphicsCitro3DBackend` maintains a bounded `512×256` `RGBA5551` HUD texture updated via `set_bottom_hud_rgba` (synchronized with `C3D_FrameSync`) to render the interactive bottom-screen control deck and live telemetry without touching game VRAM targets.

# Tall `Tilemap` Pagination (>1024 px)

`citro3d` enforces power-of-two texture dimensions capped at **1024×1024**[^citro3d-tex], whereas RGSS1 tilesets are routinely `256 px` wide by `4000–16000+ px` tall:

* Any tileset bitmap taller than `1024 px` is transparently sliced into `256×1024` (or packed `512×1024`) texture pages—either offline by `pxp-pack` (see [PXP Archive Format (v1)](../specs/pxp-archive-format.md)) or on load in direct mode.
* `Tilemap` maps each tile ID to `(page_index, u0, v0, u1, v1)`, animates autotiles by swapping UV offsets, and batches quads per Z-priority row and texture page to minimize PICA200 state changes.

# Top-Screen Scaling & Readability

RGSS1 projects typically target `512×384` or `640×480` (4:3), while the 3DS top screen is `400×240` (5:3):

* **Aspect-preserving fit (default):** Scales 4:3 cleanly to `320×240` centered on the `400×240` top screen with configurable filtering (linear vs. sharp nearest/hybrid).
* **Full-width / crop modes (optional):** User-selectable in runtime overlay for wide-view preference.

[^hardware-3ds]: Nintendo 3DS Hardware Reference
[^citro3d-tex]: devkitPro citro3d Library
