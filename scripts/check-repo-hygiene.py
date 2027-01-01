#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Repository hygiene checks for PocketXP (Python stdlib only).

Checks performed:
  1. runtime/scripts/rgss1_preload.rb is byte-for-byte identical to the
     raw string literal embedded in
     runtime/include/pocketxp/compat/rgss1_preload.hpp.
  2. No tracked file (per `git ls-files`) uses a forbidden binary/asset/
     archive/temp extension.
  3. No tracked file has a stray temporary basename (.tmp*, tmp_*, _tmp*).
  4. Tracked source/text files use LF line endings (no CRLF).
"""

from __future__ import annotations

import difflib
import os
import subprocess
import sys
from pathlib import Path, PurePosixPath

PRELOAD_RB = Path("runtime/scripts/rgss1_preload.rb")
PRELOAD_HPP = Path("runtime/include/pocketxp/compat/rgss1_preload.hpp")
PRELOAD_RAW_PREFIX = b'R"PXP_PRELOAD('
PRELOAD_RAW_SUFFIX = b')PXP_PRELOAD"'

FORBIDDEN_EXTENSIONS = frozenset({
    ".rxdata", ".rgssad", ".rgss2a", ".rgss3a", ".pxp",
    ".3dsx", ".elf", ".cia",
    ".png", ".jpg", ".jpeg", ".bmp", ".gif",
    ".ttf", ".otf",
    ".ogg", ".wav", ".mp3", ".mid", ".midi",
    ".dll", ".exe", ".so", ".a",
})

FORBIDDEN_TEMP_PREFIXES = (".tmp", "tmp_", "_tmp")

LF_REQUIRED_EXTENSIONS = frozenset({
    ".c", ".h", ".cpp", ".hpp", ".rb", ".py", ".sh",
    ".md", ".yml", ".yaml", ".cmake", ".pica",
})

MAX_DIFF_LINES = 40


def extract_embedded_preload(hpp_bytes: bytes) -> tuple[bytes | None, str | None]:
    """Return the bytes between the raw string delimiters in the header."""
    start = hpp_bytes.find(PRELOAD_RAW_PREFIX)
    if start == -1:
        return None, f"{PRELOAD_HPP.as_posix()}: raw delimiter R\"PXP_PRELOAD( not found"
    start += len(PRELOAD_RAW_PREFIX)
    end = hpp_bytes.find(PRELOAD_RAW_SUFFIX, start)
    if end == -1:
        return None, f"{PRELOAD_HPP.as_posix()}: closing delimiter )PXP_PRELOAD\" not found"
    return hpp_bytes[start:end], None


def preload_diff_report(rb_bytes: bytes, embedded: bytes) -> list[str]:
    """Build a concise human-readable line diff between the two scripts."""
    common = min(len(rb_bytes), len(embedded))
    diff_offset = common
    for idx in range(common):
        if rb_bytes[idx] != embedded[idx]:
            diff_offset = idx
            break
    line_no = rb_bytes.count(b"\n", 0, diff_offset) + 1

    report = [
        f"preload script drift: {PRELOAD_RB.as_posix()} ({len(rb_bytes)} bytes) != "
        f"{PRELOAD_HPP.as_posix()} embedded literal ({len(embedded)} bytes); "
        f"first difference at byte {diff_offset} (line {line_no} of the .rb file)"
    ]

    rb_lines = rb_bytes.decode("utf-8", errors="replace").splitlines(keepends=True)
    hpp_lines = embedded.decode("utf-8", errors="replace").splitlines(keepends=True)
    diff_lines = list(difflib.unified_diff(
        rb_lines,
        hpp_lines,
        fromfile=PRELOAD_RB.as_posix(),
        tofile=f"{PRELOAD_HPP.as_posix()} (embedded)",
        n=2,
    ))
    if not diff_lines:
        report.append(
            "  (line content matches; difference is trailing newline / byte-level encoding)"
        )
        return report

    for idx, line in enumerate(diff_lines):
        if idx >= MAX_DIFF_LINES:
            report.append(f"  ... diff truncated after {MAX_DIFF_LINES} lines")
            break
        text = line.rstrip("\r\n")
        if line.endswith("\n") is False and idx > 0:
            text += "  [no newline at end of file]"
        report.append("  " + text)
    return report


FALLBACK_SKIP_DIR_NAMES = frozenset({".git", "__pycache__"})
FALLBACK_SKIP_DIR_PREFIXES = ("build-",)
FALLBACK_SKIP_TOP_PREFIXES = frozenset({"third_party/ruby-src"})


def _fallback_skip_dir(rel_posix: PurePosixPath) -> bool:
    """Return True if a repository-relative directory should be skipped."""
    name = rel_posix.name
    if name in FALLBACK_SKIP_DIR_NAMES:
        return True
    if any(name.startswith(prefix) for prefix in FALLBACK_SKIP_DIR_PREFIXES):
        return True
    parts = rel_posix.parts
    if len(parts) >= 2 and parts[0] == "third_party" and parts[1].startswith("install-"):
        return True
    for prefix in FALLBACK_SKIP_TOP_PREFIXES:
        if rel_posix.as_posix() == prefix:
            return True
    return False


def list_git_tracked_files(repo_root: Path) -> tuple[list[str] | None, str | None]:
    """List tracked repo-relative POSIX paths via `git ls-files -z`."""
    try:
        result = subprocess.run(
            ["git", "-C", str(repo_root), "ls-files", "-z"],
            capture_output=True,
            check=False,
        )
    except OSError as exc:
        return None, f"unable to run git ls-files: {exc}"
    if result.returncode != 0:
        stderr = result.stderr.decode("utf-8", errors="replace").strip()
        return None, f"git ls-files failed with exit code {result.returncode}: {stderr}"
    entries = [
        raw.decode("utf-8", errors="surrogateescape")
        for raw in result.stdout.split(b"\x00")
        if raw
    ]
    return entries, None


def list_filesystem_files(repo_root: Path) -> tuple[list[str], str | None]:
    """Walk the working tree, skipping VCS/build/dependency directories."""
    entries: list[str] = []
    try:
        for dirpath, dirnames, filenames in os.walk(repo_root, topdown=True):
            current = Path(dirpath)
            rel_dir = current.relative_to(repo_root)
            kept: list[str] = []
            for name in dirnames:
                rel_child = PurePosixPath(rel_dir.as_posix()) / name
                if not _fallback_skip_dir(rel_child):
                    kept.append(name)
            dirnames[:] = sorted(kept)
            for name in filenames:
                if name == ".git":
                    continue
                rel_file = PurePosixPath(rel_dir.as_posix()) / name
                entries.append(rel_file.as_posix())
    except OSError as exc:
        return [], f"filesystem walk failed: {exc}"
    return sorted(entries), None


def list_tracked_files(repo_root: Path) -> tuple[list[str], str | None, bool]:
    """List repo-relative POSIX paths, preferring `git ls-files -z`.

    Falls back to a filtered directory walk when git is unavailable or fails
    (for example, a Windows worktree mounted inside a Linux container where
    `.git` points at a host path). Returns (entries, error, used_fallback).
    """
    git_entries, git_err = list_git_tracked_files(repo_root)
    if git_err is None and git_entries is not None:
        return git_entries, None, False
    fs_entries, fs_err = list_filesystem_files(repo_root)
    if fs_err is not None:
        return [], f"{git_err}; {fs_err}", False
    return fs_entries, None, True


def check_repo(repo_root: Path) -> tuple[list[str], int, bool]:
    """Run every hygiene check and return (violations, file_count, used_fallback)."""
    violations: list[str] = []

    # 1. Embedded RGSS1 preload script must match the standalone .rb file.
    rb_path = repo_root / PRELOAD_RB
    hpp_path = repo_root / PRELOAD_HPP
    if not rb_path.is_file():
        violations.append(f"missing required file: {PRELOAD_RB.as_posix()}")
    elif not hpp_path.is_file():
        violations.append(f"missing required file: {PRELOAD_HPP.as_posix()}")
    else:
        embedded, err = extract_embedded_preload(hpp_path.read_bytes())
        if err is not None:
            violations.append(err)
        else:
            rb_bytes = rb_path.read_bytes()
            assert embedded is not None
            if rb_bytes != embedded:
                violations.extend(preload_diff_report(rb_bytes, embedded))

    # 2-4. Tracked file checks.
    tracked, git_err, used_fallback = list_tracked_files(repo_root)
    if git_err is not None:
        violations.append(git_err)
        return violations, 0, False

    for rel in sorted(tracked):
        posix = PurePosixPath(rel)
        basename = posix.name
        suffix = posix.suffix.lower()

        if suffix in FORBIDDEN_EXTENSIONS:
            violations.append(
                f"forbidden tracked file extension '{suffix}': {rel}"
            )

        for prefix in FORBIDDEN_TEMP_PREFIXES:
            if basename.startswith(prefix):
                violations.append(
                    f"forbidden tracked temporary file name: {rel}"
                )
                break

        if suffix in LF_REQUIRED_EXTENSIONS:
            file_path = repo_root / rel
            if not file_path.is_file():
                continue
            data = file_path.read_bytes()
            crlf = data.find(b"\r\n")
            if crlf != -1:
                line_no = data.count(b"\n", 0, crlf) + 1
                violations.append(
                    f"CRLF line ending in tracked text file: {rel} (line {line_no})"
                )

    return violations, len(tracked), used_fallback


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    violations, tracked_count, used_fallback = check_repo(repo_root)

    if violations:
        print(
            f"Repo hygiene check FAILED ({len(violations)} violation(s) across "
            f"{tracked_count} tracked files checked):",
            file=sys.stderr,
        )
        for violation in violations:
            print(f"  - {violation}", file=sys.stderr)
        return 1

    if used_fallback:
        print(
            f"Repo hygiene check PASSED ({tracked_count} files checked via "
            "filesystem fallback; git ls-files unavailable)."
        )
    else:
        print(f"Repo hygiene check PASSED ({tracked_count} tracked files checked).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
