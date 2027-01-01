# PocketXP Agent Guide

Concise onboarding and handoff guide for AI coding agents working on **PocketXP** (clean-room MIT RGSS1 runtime for Nintendo 3DS homebrew).

## Start Here

1. Read [CONTRIBUTING.md](CONTRIBUTING.md) for mandatory clean-room and copyright rules.
2. Read the **Open Knowledge Format (OKF) v0.3** documentation bundle starting at [docs/index.md](docs/index.md):
   - [docs/architecture/overview.md](docs/architecture/overview.md) — hybrid runtime + PAL design.
   - [docs/architecture/hardware-3ds.md](docs/architecture/hardware-3ds.md) — CPU, FCRAM, 6 MB VRAM, PICA200, `ndsp`, and SD I/O limits.
   - [docs/specs/rgss1-compatibility.md](docs/specs/rgss1-compatibility.md) — RGSS1 + extension compatibility contract.
   - [docs/specs/pxp-archive-format.md](docs/specs/pxp-archive-format.md) — `.pxp` v1 container format.
   - [docs/roadmap/milestones.md](docs/roadmap/milestones.md) — phased milestones (M0–M6) and parallel workstreams.

## Non-Negotiable Rules

- **100% generic & IP-agnostic:** Zero third-party trademarks, logos, game titles, or IP-specific references anywhere in code, docs, commits, tests, or screenshots.
- **Zero copyrighted assets:** Never commit external graphics, audio, fonts, RTP packages, or `.rxdata`/`.rgssad` files. Use synthetically generated fixtures only.
- **Clean-room MIT license:** Never copy source code from GPL/copyleft engines. Implement strictly from public specifications and behavior testing.
- **Open-source toolchain only:** `devkitARM`, `libctru`, `citro3d`, `3ds-portlibs`, CRuby, and permissively/compatibly licensed open-source libraries.
- **Line endings:** Follow [.gitattributes](.gitattributes) (LF for source/docs/shell scripts; CRLF only for `.bat`/`.ps1`).

## Build & Validation Commands

Build the unified dev container (`host`, `3ds`, and CRuby cross-compile dependencies):

```bash
docker build -t pocketxp-dev:latest -f docker/Dockerfile.3ds .
```

Run checks inside `pocketxp-dev:latest` (mount repo root at `/workspace`):

```bash
# 1. Validate OKF v0.3 documentation bundle
python3 scripts/validate-okf-docs.py

# 2. Host build & CTest smoke tests (must pass with zero warnings)
cmake -B build-host -G Ninja -DPOCKETXP_TARGET=host -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-host
ctest --test-dir build-host --output-on-failure

# 3. Nintendo 3DS build (.3dsx artifact)
cmake -B build-3ds -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/3DS.cmake \
  -DPOCKETXP_TARGET=3ds \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-3ds
```

`build-*/`, `*.elf`, `*.3dsx`, `third_party/ruby-src/`, and `third_party/install-*/` are gitignored—never commit them.

## Documentation Maintenance (OKF v0.3)

- `docs/index.md` must keep `okf_version: "0.3"` (as a quoted string) in YAML frontmatter.
- `docs/log.md` and subdirectory `index.md` files must **not** have YAML frontmatter.
- All other `.md` files under `docs/` must include valid YAML frontmatter (`type`, `title`, RFC 3339 timestamps, valid `sources`), relative or bundle-root links, and an entry in their directory's `index.md`.
- Record meaningful documentation changes in [docs/log.md](docs/log.md).
- Always run `python3 scripts/validate-okf-docs.py` before committing doc edits.

## Worktree, Branch & CI Workflow

- Work in an isolated git worktree and branch per task/issue (`wip/...` or feature branch). Do not edit files owned by another concurrent workstream.
- Do **not** push to git remotes or force-push unless explicitly instructed by the maintainer/coordinator.
- CI ([.github/workflows/ci.yml](.github/workflows/ci.yml)) runs three checks on push/PR to `main` and `dev`:
  - `docs-okf` — `python3 scripts/validate-okf-docs.py`
  - `build-host` — host CMake build + `ctest --output-on-failure`
  - `build-3ds` — 3DS CMake build in `devkitpro/devkitarm:latest` + `pocketxp.3dsx` artifact upload
- Keep commits focused, clean, and warning-free. Before handing off: remove temporary untracked artifacts, confirm `git status` is clean, and report your commit SHA plus exact verification outputs.
