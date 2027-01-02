---
type: Hardware Reference
title: Nintendo 3DS Hardware Reference
description: Old 3DS vs. New 3DS CPU, FCRAM, 6 MB VRAM, PICA200 GPU, ndsp audio, and SD I/O constraints with target memory budgets.
tags: [hardware, 3ds, new-3ds, pica200, memory, performance]
status: active
generated: { by: "antigravity/pocketxp-architect", at: "2027-01-02T13:20:00Z" }
sources:
  - id: 3dbrew-mem
    resource: https://www.3dbrew.org/wiki/Memory_layout
    title: 3dbrew Memory Layout
    author: "team:3dbrew"
  - id: 3dbrew-cpu
    resource: https://www.3dbrew.org/wiki/Hardware
    title: 3dbrew Hardware Reference
    author: "team:3dbrew"
  - id: citro3d-tex
    resource: https://github.com/devkitPro/citro3d
    title: devkitPro citro3d Library
    author: "team:devkitpro"
  - id: libctru-ndsp
    resource: https://github.com/devkitPro/libctru
    title: devkitPro libctru Library
    author: "team:devkitpro"
---

# Hardware Comparison

| Resource | Old 3DS | New 3DS (Primary Target) | Engine Impact |
| :--- | :--- | :--- | :--- |
| **CPU** | 2× ARM11 MPCore @ 268 MHz (Core 0 app, Core 1 sys)[^3dbrew-cpu] | 4× ARM11 MPCore @ 804 MHz + 2 MB L2 (Core 0 & Core 2 app; optional Core 1 slice via `APT_SetAppCpuTimeLimit`)[^3dbrew-cpu] | No ARMv6K JIT in CRuby (YARV bytecode interpreted). New 3DS is required for heavy RGSS1 frameworks. |
| **FCRAM (Total / App)** | 128 MB total / 64 MB app (`APPMEMTYPE=0`)[^3dbrew-mem] | 256 MB total / **124 MB app** (`APPMEMTYPE=6/8`; up to 178 MB in extended `.cia` mode `APPMEMTYPE=7`)[^3dbrew-mem] | Shared across Ruby heap, deserialized data, linear GPU textures, and audio buffers. |
| **VRAM** | **6 MB** (Banks A + B)[^3dbrew-mem] | **6 MB** (+2 MB GPU-accessible extra block)[^3dbrew-mem] | Screen framebuffers consume ~1.5–2 MB. Only ~4 MB remains for offscreen render targets. |
| **GPU (PICA200)** | Max **1024×1024** power-of-two textures, Morton swizzle, 6 TEV stages, PICASO vertex shaders[^citro3d-tex] | Same | Render targets MUST live in VRAM; sampled textures MAY live in `linearAlloc` FCRAM.[^citro3d-tex] Supports hardware `ETC1`/`ETC1A4`. |
| **Displays** | Top `400×240` (5:3), Bottom `320×240` (4:3) | Same | RGSS1 standard `512×384` / `640×480` requires aspect-aware downscaling on top screen. |
| **SD Card (FAT32)** | ~10 MB/s max sequential | ~12–25 MB/s max sequential; severe random I/O latency | Thousands of loose files cause stuttering; single-file `.pxp` containers remove FAT32 lookup overhead. |
| **Audio (`ndsp`)** | 24 hardware voices, native **DSP-ADPCM** (~3.6:1 compression)[^libctru-ndsp] | Same | Offloads audio decoding off ARM11. Buffers MUST reside in `linearAlloc` with `DSP_FlushDataCache`.[^libctru-ndsp] |

# New 3DS Memory Budget (124 MB FCRAM)

PocketXP targets safe operation within the standard **124 MB** `.3dsx` / `.cia` New 3DS application allocation. The verified runtime configuration sets `__stacksize__ = 2 MiB` for deep CRuby recursion and `Marshal.load`, and `__ctru_linear_heap_size = 22 MiB` for `linearAlloc` consumers (GPU textures, audio buffers, and large transient decompression buffers).

| Partition | Budget | Notes |
| :--- | :---: | :--- |
| Main thread stack (`__stacksize__`) | 2 MiB | Dedicated CRuby recursion / `Marshal.load` stack; keeps deep scripts off the default 3DS stack. |
| Linear heap (`linearAlloc`, `22 MiB` total) | 22 MiB | `~18.46 MiB` effective GPU texture budget at runtime (`min(44 MiB target, free - 2 MiB)`), plus shared `2 MiB` linear headroom floor, audio streaming/SE cache, and `>= 256 KiB` transient `TEX_PICA` decode buffers. |
| Newlib FCRAM heap (remaining app memory) | ~94.5 MiB | CRuby VM + Ruby heap + GC headroom, VFS index, FreeType cache, deserialized data, and runtime core. |
| VRAM (`6 MB` + `2 MB` extra block) | 6–8 MiB | Two screen framebuffers (~1.5–2 MiB) + 1–2 offscreen transition/freeze render targets; benchmark run observed `vram_free = 3.84 MiB`. |

**Verified 450-frame heavy-project benchmark (emulated New 3DS):** sustained **`56.6–59.5 FPS`** (`57.4–59.5 FPS` across frames `100..450`), **`0` texture evictions (`ev=0`)**, **`22` active textures**, **`13.64 / 18.46 MiB`** GPU texture usage/budget, **`heap = 74.14 / 81.36 MiB`** newlib heap used/arena (within the `~94.5 MiB` available), and **`vram_free = 3.84 MiB`**. The `22 MiB` linear heap + `2 MiB` headroom floor keeps GPU texture allocation eviction-free while avoiding newlib heap fragmentation.

# Critical Platform Pitfalls

1. **Stack Size:** Default 3DS thread stacks are too small for CRuby recursion and `Marshal.load`; main thread stack must be enlarged explicitly (e.g., `__stacksize__` ≥ 2–4 MB).
2. **Cache Coherency:** CPU writes to `linearAlloc` memory (dynamic textures, vertex buffers, audio wave buffers) must flush data caches (`GSPGPU_FlushDataCache` / `C3D_TexFlush` / `DSP_FlushDataCache`) before GPU or DSP consumption.[^citro3d-tex][^libctru-ndsp]
3. **VRAM Starvation:** Never allocate per-`Bitmap` FBOs in VRAM. See [Graphics Pipeline Specification](graphics-pipeline.md).
4. **Core 2 Exheader Permissions:** Using Core 2 (`svcCreateThread(..., 2)`) and extended memory modes requires appropriate `.3dsx` / `.cia` configuration on New 3DS.[^3dbrew-cpu]

# Fast 3DS Boot Acceleration & Live Loading Progress

Large RGSS1 projects can ship hundreds of Ruby scripts (`Scripts.rxdata`) and multi-megabyte `Marshal` databases (`>= 1 MiB`), which historically caused several seconds of blank-screen compilation and ~25+ redundant full CRuby GC sweeps on the 804 MHz ARM11 CPU:

* **Live Bottom-Screen Loading Bar (`EngineOptions::on_boot_progress`):** `EngineRuntime` reports progress during VFS mount, script compilation/cache batches, and large `load_data` calls (`>= 512 KiB`). On Nintendo 3DS, `main_3ds.cpp` renders a throttled bottom-screen loading progress bar via `BottomHudRenderer::render_loading` so the player always sees live stage/percent telemetry during startup.
* **Headroom-Gated RAII Boot GC Pausing (`GcPauseGuard`):** Around `Scripts.rxdata` evaluation and large `load_data` calls (`>= 1 MiB`), `GcPauseGuard` temporarily suspends CRuby garbage collection and unconditionally restores the previous GC state on scope exit (including across Ruby exceptions via `rb_protect`). On 3DS (`__3DS__`), GC pausing is only engaged when linear memory headroom is `>= 4 MiB` and FCRAM headroom is `>= 16 MiB`, and nested pauses are guarded safely.
* **Atomic YARV Bytecode Cache (`<save_root>/cache/<slug>_iseq.bin`):** When `EngineOptions::enable_iseq_cache` is enabled, compiled `Scripts.rxdata` instruction sequences (`RubyVM::InstructionSequence.compile(...).to_binary`) are persisted atomically (`.tmp` + flush + rename) with a `PXPISEQ1` header storing cache format version, the exact `RUBY_DESCRIPTION` ABI tag, the 64-bit FNV-1a hash of the post-rewrite script bundle, and a trailing full-file FNV-1a integrity checksum. Any ABI mismatch, script edit, truncation, or `load_from_binary` error silently falls back to standard source compilation.

# 3DS Self-Updating Ecosystem (GitHub Releases & Universal-Updater)

PocketXP supports zero-PC console updates over Nintendo 3DS Wi-Fi through two complementary layers:

1. **Universal-Updater UniStore (`packaging/3ds/pocketxp.unistore`):** A valid UniStore v3 manifest referencing `IvanSteuerberg/PocketXP` GitHub Releases so 3DS users can install or update both **`PocketXP (.3dsx)`** (`sdmc:/3ds/pocketxp/pocketxp.3dsx`) and **`PocketXP (.cia)`** (`downloadRelease` → `installCia` → `deleteFile`) directly on hardware.
2. **Release Automation & In-App Updater (`pocketxp::net::release_updater`):** Tag pushes matching `v*` trigger `.github/workflows/release.yml`, which verifies docs/hygiene/CIA/UniStore, builds host `pxp-pack` + GUI + Windows drag-and-drop bundles and 3DS `.3dsx`/`.cia` artifacts, emits `SHA256SUMS.txt`, and publishes a GitHub Release. The clean-room `runtime/include/pocketxp/net/release_updater.hpp` module implements SemVer 2.0 comparison, GitHub `/releases/latest` JSON parsing, FIPS 180-4 SHA-256 verification, and atomic `.3dsx.new` → `.3dsx` replacement (with `.prev` rollback and `"3DSX"` header validation) over an injectable HTTPS transport (`HttpGetFn`, designed for TLS 1.2+ `libcurl`/`mbedtls` on 3DS).

[^3dbrew-mem]: 3dbrew Memory Layout
[^3dbrew-cpu]: 3dbrew Hardware Reference
[^citro3d-tex]: devkitPro citro3d Library
[^libctru-ndsp]: devkitPro libctru Library
