# PocketXP Agent Guide

Concise onboarding and handoff guide for AI coding agents working on **PocketXP** (clean-room MIT RGSS1 runtime for Nintendo 3DS homebrew).

## Start Here

1. Read [CONTRIBUTING.md](CONTRIBUTING.md) for mandatory clean-room and copyright rules.
2. Read the **Open Knowledge Format (OKF) v0.3** documentation bundle starting at [docs/index.md](docs/index.md):
   - [docs/roadmap/status.md](docs/roadmap/status.md) — **live implementation snapshot, verified metrics, and next tasks.**
   - [docs/architecture/overview.md](docs/architecture/overview.md) — hybrid runtime + PAL design.
   - [docs/architecture/hardware-3ds.md](docs/architecture/hardware-3ds.md) — CPU, FCRAM, 6 MB VRAM, PICA200, `ndsp`, and SD I/O limits.
   - [docs/architecture/graphics-pipeline.md](docs/architecture/graphics-pipeline.md) — hybrid `Bitmap`, `TEX_PICA` pagination, post-upload `packed_pages` release, and PICA200 TEV compositor.
   - [docs/architecture/audio-and-input.md](docs/architecture/audio-and-input.md) — Core 2 `ndsp`, deferred SE DMA free, bottom HUD touch masking, and host CLI input injection.
   - [docs/specs/rgss1-compatibility.md](docs/specs/rgss1-compatibility.md) — RGSS1 + extension compatibility contract and `Win32API` shim table.
   - [docs/specs/pxp-archive-format.md](docs/specs/pxp-archive-format.md) — `.pxp` v1 container format and `pxp-pack` CLI.
   - [docs/roadmap/milestones.md](docs/roadmap/milestones.md) — phased milestones (M0–M6) and parallel workstreams.

## Non-Negotiable Rules

- **100% generic & IP-agnostic:** Zero third-party trademarks, logos, game titles, or IP-specific references anywhere in code, docs, commits, tests, issues, or screenshots.
- **Zero copyrighted assets:** Never commit external graphics, audio, fonts, RTP packages, or `.rxdata`/`.rgssad`/`.pxp`/`.3dsx` files. Use synthetically generated fixtures only.
- **Clean-room MIT license:** Never copy source code from GPL/copyleft engines. Implement strictly from public specifications and behavior testing.
- **Open-source toolchain only:** `devkitARM`, `libctru`, `citro3d`, `3ds-portlibs`, CRuby, and permissively/compatibly licensed open-source libraries.
- **Preload header sync:** Any edit to `runtime/scripts/rgss1_preload.rb` MUST be mirrored byte-for-byte in `runtime/include/pocketxp/compat/rgss1_preload.hpp` (enforced by `scripts/check-repo-hygiene.py` and `pocketxp_compat` unit test).
- **Line endings:** Follow [.gitattributes](.gitattributes) (LF for source/docs/shell scripts; CRLF only for `.bat`/`.ps1`).

## Build & Validation Commands

Build the unified dev container (`host`, `3ds`, `ffmpeg`, and CRuby cross-compile dependencies):

```bash
docker build -t pocketxp-dev:latest -f docker/Dockerfile.3ds .
```

Run checks inside `pocketxp-dev:latest` (mount repo root at `/workspace`):

```bash
# 1. Validate OKF v0.3 documentation bundle & repository hygiene
python3 scripts/validate-okf-docs.py
python3 scripts/check-repo-hygiene.py

# 2. Host build & CTest suite (10/10 tests, must pass with zero warnings)
cmake -B build-host -G Ninja -DPOCKETXP_TARGET=host -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-host
ctest --test-dir build-host --output-on-failure

# 3. Nintendo 3DS CI-mode build (POCKETXP_ENABLE_3DS_RUBY=OFF)
cmake -B build-3ds -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/3DS.cmake \
  -DPOCKETXP_TARGET=3ds \
  -DPOCKETXP_ENABLE_3DS_RUBY=OFF \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-3ds

# 4. Full Nintendo 3DS playable build (requires third_party/install-3ds/ruby)
#    Build CRuby once via: bash scripts/build-ruby-3ds.sh
bash scripts/build-3ds-full.sh --check-ci
```

`build-*/`, `*.elf`, `*.3dsx`, `third_party/ruby-src/`, and `third_party/install-*/` are gitignored—never commit them.

## Documentation Maintenance (OKF v0.3)

- `docs/index.md` must keep `okf_version: "0.3"` (as a quoted string) in YAML frontmatter.
- `docs/log.md` and subdirectory `index.md` files must **not** have YAML frontmatter.
- All other `.md` files under `docs/` must include valid YAML frontmatter (`type`, `title`, RFC 3339 timestamps, valid `sources`), relative or bundle-root links, and an entry in their directory's `index.md`.
- Record meaningful documentation changes in [docs/log.md](docs/log.md).
- Always run `python3 scripts/validate-okf-docs.py` and `python3 scripts/check-repo-hygiene.py` before committing doc edits.

## Worktree, Branch, CI & Handoff Workflow

- **Active integration branch:** `dev` (`main` stays clean for maintainer release merges).
- **Isolated worktrees:** Work in a dedicated git worktree and branch per task/issue (`wip/...`, `docs/...`, or feature branch). Do not edit files owned by another concurrent workstream.
- **Remote push policy:** Do **not** push to `main` or force-push unless explicitly instructed by the maintainer.
- **CI ([.github/workflows/ci.yml](.github/workflows/ci.yml)):** Runs three checks on push/PR to `main` and `dev`:
  - `docs-okf` — `python3 scripts/validate-okf-docs.py` + `python3 scripts/check-repo-hygiene.py`
  - `build-host` — Ubuntu host CMake build + `ctest --output-on-failure` (10/10 tests)
  - `build-3ds` — 3DS CMake build in `devkitpro/devkitarm:latest` (with `dkp-pacman` retry) + `pocketxp.3dsx` artifact upload
- **Cross-agent handoff:** Keep private external test projects, `.pxp` captures, and screenshots strictly outside the git repository. When handing off to another session or tool (e.g., Codex Desktop / Astra), confirm `git status` is clean, prebuilt `third_party/install-3ds/ruby` is untouched if present, CI on `dev` is green, and update [docs/roadmap/status.md](docs/roadmap/status.md) with verified metrics and next tasks.
