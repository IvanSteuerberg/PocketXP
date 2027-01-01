---
type: Architecture
title: Architecture Overview
description: Hybrid system architecture combining the native 3DS runtime, desktop host backend, and optional PC optimizer (pxp-pack).
tags: [architecture, runtime, hybrid, 3ds, pxp-pack]
status: draft
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-01T17:35:00Z" }
sources:
  - id: hardware-3ds
    resource: ./hardware-3ds.md
    title: Nintendo 3DS Hardware Reference
  - id: rgss1-compat
    resource: ../specs/rgss1-compatibility.md
    title: RGSS1 and Compatibility Contract
---

# System Overview

PocketXP uses a **hybrid clean-room architecture** tailored specifically to the memory, GPU, and I/O limits of Nintendo 3DS homebrew (prioritizing New 3DS) while keeping development fast and testable on desktop hosts.[^hardware-3ds]

```text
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
|  | - ndsp Core 2 audio       |        | - CI & sanitizers      |  |
|  | - HID + Touch->Mouse/swkbd|        |                        |  |
|  +---------------------------+        +------------------------+  |
+-------------------------------------------------------------------+
```

# Core Design Decisions

1. **Clean-room C++17 runtime over direct port:** Porting desktop OpenGL RGSS engines (`mkxp-z`) directly onto 3DS collides with the PICA200's 6 MB VRAM limit (which prohibits per-`Bitmap` FBOs), lacks native OpenGL/SDL2 support, and forces GPLv2+/v3 licensing. Building natively over `libctru`, `citro3d`, and `ndsp` gives full control over linear memory, TEV combiners, and MIT licensing.
2. **Embedded CRuby 3.x over `mruby`:** Complex RGSS1 frameworks rely on full `Marshal 4.8`, `Zlib`, Onigmo regular expressions, `Encoding`, `ObjectSpace`, and dynamic metaprogramming that `mruby` lacks.[^rgss1-compat]
3. **Dual execution modes:**
   - **Direct mode:** Runs loose folders or `RGSSAD` archives directly (convenient for development and small projects).
   - **Packed mode (`.pxp`):** Eliminates FAT32 random I/O, CPU PNG decoding, CPU swizzling, and CPU audio decoding on heavy projects. See [PXP Archive Format (v1)](../specs/pxp-archive-format.md).
4. **Strict Platform Abstraction Layer (PAL):** Separating core RGSS semantics from `platform/3ds` and `platform/host` allows synthetic test suites and sanitizers to run in desktop CI on every commit.

# Subsystem References

* [Nintendo 3DS Hardware Reference](hardware-3ds.md)
* [Graphics Pipeline Specification](graphics-pipeline.md)
* [Audio and Input Specification](audio-and-input.md)
* [PXP Archive Format (v1)](../specs/pxp-archive-format.md)
* [RGSS1 and Compatibility Contract](../specs/rgss1-compatibility.md)
* [Project Milestones (M0–M6)](../roadmap/milestones.md)

[^hardware-3ds]: Nintendo 3DS Hardware Reference
[^rgss1-compat]: RGSS1 and Compatibility Contract
