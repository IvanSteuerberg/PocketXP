# Contributing to PocketXP

Thank you for your interest in contributing to **PocketXP**!

## Strict Copyright & Clean-Room Policy

To keep PocketXP legally clean and 100% open-source, all contributions **must** follow these rules without exception:

1. **Generic & IP-agnostic:** Do not include third-party trademarks, logos, game titles, or IP-specific references in code, comments, commit messages, PR descriptions, issues, documentation, or screenshots.
2. **Zero third-party assets:** Never commit external graphics, audio, fonts, RTP packages, or third-party scripts/data files (`.rxdata`, `.rgssad`, etc.).
3. **Synthetic test fixtures only:** Unit, integration, and benchmark tests must generate their own data programmatically or use original, permissively licensed assets.
4. **Open-source toolchain only:** Only use `devkitARM`, `libctru`, `citro3d`, `3ds-portlibs`, and permissively/compatibly licensed open-source libraries. Never reference or incorporate proprietary SDKs or decompiled code.
5. **License hygiene:** PocketXP is developed clean-room under the MIT License. Do not copy code from GPL/copyleft engines (such as `mkxp`/`mkxp-z`) into this repository. Implementing public API compatibility from specifications and behavior testing is fine; copying implementation source is not.

## Development Workflow

- Keep PRs focused on a single subsystem or milestone issue.
- Add synthetic unit tests in `tests/` for any new RGSS1 class, compatibility shim, or `pxp-pack` transformation.
- Ensure both the desktop host build and the `devkitARM` 3DS build compile cleanly without warnings before merging.
- Keep [`docs/`](docs/index.md) conformant with **Open Knowledge Format (OKF) v0.3**: every concept `.md` must include valid YAML 1.2 frontmatter with `type`, RFC 3339 timestamps, relative or bundle-root links, updated `index.md` listings, and a `docs/log.md` entry for meaningful changes.
