---
type: Specification
title: Graphics Pipeline Specification
description: Hybrid linear-RAM Bitmap model, LRU texture cache, PICA200 TEV compositor, and >1024 px Tilemap pagination.
tags: [graphics, citro3d, pica200, bitmap, tilemap, tev]
status: draft
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-01T17:35:00Z" }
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
   - Zero PNG decode and zero CPU Morton swizzling at load time.
   - If a Ruby script mutates a static bitmap (`set_pixel`, `blt`, `stretch_blt`, `fill_rect`, `draw_text`, `hue_change`), it promotes **copy-on-write** to a mutable linear pixel buffer.
2. **Mutable / Dynamic Bitmaps:**
   - Maintain a CPU-accessible pixel buffer in FCRAM for immediate `blt`, `stretch_blt`, `fill_rect`, `clear`, `get_pixel`/`set_pixel`, `hue_change`, and FreeType `draw_text` without VRAM exhaustion or GPU readback stalls.
   - Track dirty bounds (`Rect`) and upload/swizzle into a pooled `C3D_Tex` in `linearAlloc` lazily on the next `Graphics.update`.
3. **LRU Texture Residency:**
   - GPU-bound textures occupy a bounded `linearAlloc` pool (40–50 MB target on New 3DS).[^hardware-3ds]
   - Least-recently-used immutable textures evict cleanly and reload from VFS on demand.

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
* **PICASO Vertex Shader:**
  * Handles `ox`/`oy`, `zoom_x`/`zoom_y`, `angle`, `mirror`, `Viewport` scissor/offset, and sliced horizontal strips for `Sprite#wave_amp` and `bush_depth`.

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
