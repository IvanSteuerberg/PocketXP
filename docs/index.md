---
okf_version: "0.3"
title: PocketXP Knowledge Bundle
description: Architecture, Nintendo 3DS hardware constraints, RGSS1 compatibility contracts, archive formats, and milestone roadmap for the PocketXP runtime. Use this bundle for engine design and implementation decisions.
license: MIT
---

# Architecture

* [Architecture Overview](architecture/overview.md) - Hybrid system architecture combining the native 3DS runtime, desktop host backend, and optional PC optimizer (`pxp-pack`).
* [Nintendo 3DS Hardware Reference](architecture/hardware-3ds.md) - Old 3DS vs. New 3DS CPU, FCRAM, 6 MB VRAM, PICA200 GPU, `ndsp` audio, and SD I/O constraints with target memory budgets.
* [Graphics Pipeline Specification](architecture/graphics-pipeline.md) - Hybrid linear-RAM `Bitmap` model, LRU texture cache, PICA200 TEV compositor, and >1024 px `Tilemap` pagination.
* [Audio and Input Specification](architecture/audio-and-input.md) - Core 2 `ndsp` DSP-ADPCM/Tremor audio streaming, 3DS HID mapping, bottom-screen touch-to-mouse, and `swkbd` integration.

# Specifications

* [PXP Archive Format (v1)](specs/pxp-archive-format.md) - Binary specification for `.pxp` single-file indexed containers, pre-swizzled PICA200 textures, DSP-ADPCM audio, and script patches.
* [RGSS1 and Compatibility Contract](specs/rgss1-compatibility.md) - Required RGSS1 API surface, `mkxp-z` extensions, Ruby 1.8 to 3.x bridging strategy, and `Win32API`/`MiniFFI` shims.
* [Dual-Screen Plugin SDK Specification](specs/dual-screen-plugins.md) - Developer contract for `PocketXP::BottomScreen`, `PocketXP::Autosave`, drop-in SD Ruby plugins, 60 FPS dirty-region best practices, and `SELECT` HUD override guarantees.

# Roadmap

* [Project Milestones (M0–M6)](roadmap/milestones.md) - Phased implementation roadmap, exit criteria, and parallel workstreams from CRuby 3DS bring-up to v0.1.0 release.
* [Implementation Status and Agent Handoff](roadmap/status.md) - Live progress snapshot, verified build/benchmark metrics, active branches, and next steps for seamless handoff across agents.

# Bundle Directory

* [architecture/](architecture/) - Runtime architecture, hardware limits, graphics, audio, and input design documents.
* [specs/](specs/) - Binary container formats and RGSS1 compatibility specifications.
* [roadmap/](roadmap/) - Milestone plans and workstream decomposition.
* [Change Log](log.md) - Chronological history of updates to this knowledge bundle.
