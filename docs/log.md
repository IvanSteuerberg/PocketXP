# PocketXP Documentation Update Log

## 2027-01-02
* **Update**: Documented PICA200 quad batching/state caching, mixed-sign Tone+Color TEV reservation, zero-alloc scene scratch reuse, `AdpcmBlockStreamer::seek_sample`, and 15 ms deferred `linearFree` for owned ADPCM SE voices across [Graphics Pipeline Specification](architecture/graphics-pipeline.md), [Audio and Input Specification](architecture/audio-and-input.md), and [Implementation Status and Agent Handoff](roadmap/status.md).
* **Update**: Refreshed [Implementation Status and Agent Handoff](roadmap/status.md) and [Project Milestones (M0–M6)](roadmap/milestones.md) to reflect M0–M5 completion (Issues #1–#3 closed, 3DS `Thread.new` fix, 36/36 M0 bench pass), live emulated New 3DS visual QA, full host gameplay/save/reload verification, and M6 playable `.3dsx` status.
* **Update**: Documented post-upload `packed_pages` FCRAM release + LRU reload, PICA200 top-down ortho/scissor, root/`Viewport` Z-interleaving, `Tilemap#flash_data`, `Sprite#pattern`, `Window` cursor/frame rendering, and the 512×256 bottom HUD canvas in [Graphics Pipeline Specification](architecture/graphics-pipeline.md).
* **Update**: Documented deferred SE DMA `linearFree`, OGG 64-bit loop clamping & `OV_HOLE` cap, bottom HUD touch masking, and deterministic host CLI input injection (`--press`, `--text`, `--save-dir`, `--profile`) in [Audio and Input Specification](architecture/audio-and-input.md).
* **Update**: Documented `read_slice` streaming, `--inspect`/`--verify`/`--quiet`, O(1) ETC1/ETC1A4 fast paths, and hybrid `.mp3 -> .ogg` transcoding in [PXP Archive Format (v1)](specs/pxp-archive-format.md).
* **Update**: Documented `LegacyByte`, C-level `String#[]`, `VfsReadStream` read-ahead, archive-mode relative save overlay, `Ruby18Rewriter` top-level `proc { return }` -> `lambda`, `Kernel.respond_to?`, UTF-8 Marshal re-tagging, and expanded `Win32API` shims (`SHGetKnownFolderPath`, `SHGetFolderPathW`, `GetUserNameA/W`) in [RGSS1 and Compatibility Contract](specs/rgss1-compatibility.md).

## 2027-01-01
* **Creation**: Added [Implementation Status and Agent Handoff](roadmap/status.md) recording verified M0–M5 builds, Azahar New 3DS CRuby 3.1.6 metrics, and next tasks.
* **Update**: Standardized the canonical 16-byte 2D-paginated `TEX_PICA` header (`page_cols`, `page_rows`, `page_stride_x`, `page_stride_y`, `flags`) in [PXP Archive Format (v1)](specs/pxp-archive-format.md) to match `pal/graphics.hpp`, `PxpArchiveVfs`, and `pxp-pack`.
* **Initialization**: Structured `docs/` as an Open Knowledge Format (OKF) v0.3 bundle with root metadata in [index.md](index.md).
* **Creation**: Authored core architecture concepts: [Architecture Overview](architecture/overview.md), [Nintendo 3DS Hardware Reference](architecture/hardware-3ds.md), [Graphics Pipeline Specification](architecture/graphics-pipeline.md), and [Audio and Input Specification](architecture/audio-and-input.md).
* **Creation**: Authored technical specifications: [PXP Archive Format (v1)](specs/pxp-archive-format.md) and [RGSS1 and Compatibility Contract](specs/rgss1-compatibility.md).
* **Creation**: Authored milestone roadmap in [Project Milestones (M0–M6)](roadmap/milestones.md).
