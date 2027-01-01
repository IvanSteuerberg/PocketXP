# Architecture Concepts

* [Architecture Overview](overview.md) - Hybrid system architecture combining the native 3DS runtime, desktop host backend, and optional PC optimizer (`pxp-pack`).
* [Nintendo 3DS Hardware Reference](hardware-3ds.md) - Old 3DS vs. New 3DS CPU, FCRAM, 6 MB VRAM, PICA200 GPU, `ndsp` audio, and SD I/O constraints with target memory budgets.
* [Graphics Pipeline Specification](graphics-pipeline.md) - Hybrid linear-RAM `Bitmap` model, LRU texture cache, PICA200 TEV compositor, and >1024 px `Tilemap` pagination.
* [Audio and Input Specification](audio-and-input.md) - Core 2 `ndsp` DSP-ADPCM/Tremor audio streaming, 3DS HID mapping, bottom-screen touch-to-mouse, and `swkbd` integration.
