#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate Open Knowledge Format (OKF) v0.3 conformance for docs/.

Checks performed (Python stdlib only):
  1. docs/index.md exists, has valid YAML frontmatter, and specifies
     `okf_version: "0.3"` (as a string).
  2. docs/log.md and every subdirectory index.md do NOT have YAML frontmatter.
  3. Every other .md file under docs/ (concept doc) has valid YAML frontmatter
     with a non-empty `type` (and `title`), valid RFC 3339 timestamps for any
     `at` / `*_at` timestamp fields, and valid `sources` entries if present.
  4. Every concept doc is listed in its parent directory's index.md.
  5. All relative and bundle-root links (and local `sources[*].resource` paths)
     resolve cleanly within docs/ (zero broken internal links, no file:// or
     backslash paths).
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path
from typing import Any
from urllib.parse import unquote, urlparse

# Strict RFC 3339 date-time (supports Z or ±HH:MM offset, optional fractional seconds)
RFC3339_RE = re.compile(
    r"^\d{4}-(?:0[1-9]|1[0-2])-(?:0[1-9]|[12]\d|3[01])"
    r"[Tt](?:[01]\d|2[0-3]):[0-5]\d:[0-5]\d(?:\.\d+)?"
    r"(?:[Zz]|[+-](?:[01]\d|2[0-3]):[0-5]\d)$"
)

# Inline Markdown links / images: [text](target) or ![alt](target)
INLINE_LINK_RE = re.compile(r"!?\[[^\]]*\]\(([^)]+)\)")
# Reference-style link definitions: [id]: target (excluding footnote defs [^id]: ...)
REF_DEF_RE = re.compile(r"^\s*\[(?!\^)[^\]]+\]:\s*(\S+)")
# Fenced code block delimiter
FENCE_RE = re.compile(r"^\s*(`{3,}|~{3,})")


class ValidationError(Exception):
    """Raised when YAML frontmatter cannot be parsed."""


def strip_inline_comment(value: str) -> str:
    """Strip an unquoted `# ...` YAML comment."""
    in_single = False
    in_double = False
    escaped = False
    for idx, ch in enumerate(value):
        if escaped:
            escaped = False
            continue
        if in_double and ch == "\\":
            escaped = True
            continue
        if ch == "'" and not in_double:
            in_single = not in_single
        elif ch == '"' and not in_single:
            in_double = not in_double
        elif ch == "#" and not in_single and not in_double:
            if idx == 0 or value[idx - 1].isspace():
                return value[:idx].rstrip()
    return value.rstrip()


def split_top_level(text: str, sep: str) -> list[str]:
    """Split text on `sep` outside quotes and nested []/{}."""
    parts: list[str] = []
    buf: list[str] = []
    in_single = False
    in_double = False
    escaped = False
    depth = 0
    for ch in text:
        if escaped:
            buf.append(ch)
            escaped = False
            continue
        if in_double and ch == "\\":
            buf.append(ch)
            escaped = True
            continue
        if ch == "'" and not in_double:
            in_single = not in_single
            buf.append(ch)
            continue
        if ch == '"' and not in_single:
            in_double = not in_double
            buf.append(ch)
            continue
        if not in_single and not in_double:
            if ch in "[{":
                depth += 1
            elif ch in "]}":
                depth -= 1
                if depth < 0:
                    raise ValidationError(f"Unbalanced closing bracket '{ch}' in {text!r}")
            elif ch == sep and depth == 0:
                parts.append("".join(buf).strip())
                buf = []
                continue
        buf.append(ch)
    if in_single or in_double:
        raise ValidationError(f"Unterminated quote in {text!r}")
    if depth != 0:
        raise ValidationError(f"Unbalanced brackets in {text!r}")
    tail = "".join(buf).strip()
    if tail:
        parts.append(tail)
    return parts


def find_mapping_colon(text: str) -> int:
    """Return index of the YAML key/value colon outside quotes, or -1."""
    in_single = False
    in_double = False
    escaped = False
    for idx, ch in enumerate(text):
        if escaped:
            escaped = False
            continue
        if in_double and ch == "\\":
            escaped = True
            continue
        if ch == "'" and not in_double:
            in_single = not in_single
        elif ch == '"' and not in_single:
            in_double = not in_double
        elif ch == ":" and not in_single and not in_double:
            if idx + 1 == len(text) or text[idx + 1].isspace():
                return idx
    return -1


def parse_scalar(raw: str) -> Any:
    """Parse a YAML 1.2 scalar into a Python value."""
    s = raw.strip()
    if s == "" or s in ("null", "~"):
        return None
    if s == "true":
        return True
    if s == "false":
        return False
    if s.startswith('"'):
        if len(s) < 2 or not s.endswith('"'):
            raise ValidationError(f"Unterminated double-quoted string: {raw!r}")
        inner = s[1:-1]
        out: list[str] = []
        i = 0
        while i < len(inner):
            ch = inner[i]
            if ch == "\\" and i + 1 < len(inner):
                nxt = inner[i + 1]
                escapes = {'"': '"', "\\": "\\", "n": "\n", "r": "\r", "t": "\t", "/": "/"}
                out.append(escapes.get(nxt, nxt))
                i += 2
            else:
                out.append(ch)
                i += 1
        return "".join(out)
    if s.startswith("'"):
        if len(s) < 2 or not s.endswith("'"):
            raise ValidationError(f"Unterminated single-quoted string: {raw!r}")
        return s[1:-1].replace("''", "'")
    if s.startswith("["):
        if not s.endswith("]"):
            raise ValidationError(f"Unterminated flow sequence: {raw!r}")
        inner = s[1:-1].strip()
        if not inner:
            return []
        return [parse_value(item) for item in split_top_level(inner, ",")]
    if s.startswith("{"):
        if not s.endswith("}"):
            raise ValidationError(f"Unterminated flow mapping: {raw!r}")
        inner = s[1:-1].strip()
        if not inner:
            return {}
        result: dict[str, Any] = {}
        for entry in split_top_level(inner, ","):
            colon = find_mapping_colon(entry)
            if colon == -1:
                raise ValidationError(f"Invalid flow mapping entry: {entry!r}")
            k = entry[:colon].strip()
            v = entry[colon + 1 :].strip()
            if not k:
                raise ValidationError(f"Empty key in flow mapping: {entry!r}")
            result[str(parse_scalar(k))] = parse_value(v)
        return result
    if re.fullmatch(r"[+-]?\d+", s):
        return int(s)
    if re.fullmatch(r"[+-]?\d+\.\d+", s):
        return float(s)
    return s


def parse_value(raw: str) -> Any:
    return parse_scalar(strip_inline_comment(raw))


def parse_yaml_block(lines: list[tuple[int, str]], base_indent: int) -> Any:
    """Parse a YAML block mapping or sequence starting at lines[0]."""
    if not lines:
        return {}
    first_lineno, first_content = lines[0]
    first_indent = len(first_content) - len(first_content.lstrip(" "))
    if first_indent < base_indent:
        raise ValidationError(f"Line {first_lineno}: unexpected indentation")
    if first_content.lstrip(" ").startswith("- ") or first_content.lstrip(" ") == "-":
        return _parse_sequence(lines, first_indent)
    return _parse_mapping(lines, first_indent)


def _parse_sequence(lines: list[tuple[int, str]], indent: int) -> list[Any]:
    items: list[Any] = []
    idx = 0
    while idx < len(lines):
        lineno, raw = lines[idx]
        cur_indent = len(raw) - len(raw.lstrip(" "))
        stripped = raw.lstrip(" ")
        if cur_indent != indent or not (stripped == "-" or stripped.startswith("- ")):
            raise ValidationError(f"Line {lineno}: invalid sequence item indentation")
        after_dash = stripped[1:].lstrip(" ") if stripped.startswith("- ") else ""
        child_lines: list[tuple[int, str]] = []
        idx += 1
        while idx < len(lines):
            next_raw = lines[idx][1]
            next_indent = len(next_raw) - len(next_raw.lstrip(" "))
            if next_indent > indent:
                child_lines.append(lines[idx])
                idx += 1
            else:
                break
        if after_dash:
            colon = find_mapping_colon(after_dash)
            if colon != -1:
                synthetic_indent = cur_indent + (len(stripped) - len(after_dash))
                synthetic = [(lineno, (" " * synthetic_indent) + after_dash)] + child_lines
                items.append(_parse_mapping(synthetic, synthetic_indent))
            elif child_lines:
                raise ValidationError(f"Line {lineno}: unexpected nested block under scalar item")
            else:
                items.append(parse_value(after_dash))
        elif child_lines:
            items.append(parse_yaml_block(child_lines, indent + 1))
        else:
            items.append(None)
    return items


def _parse_mapping(lines: list[tuple[int, str]], indent: int) -> dict[str, Any]:
    mapping: dict[str, Any] = {}
    idx = 0
    while idx < len(lines):
        lineno, raw = lines[idx]
        cur_indent = len(raw) - len(raw.lstrip(" "))
        if cur_indent != indent:
            raise ValidationError(f"Line {lineno}: unexpected indentation (got {cur_indent}, expected {indent})")
        stripped = raw.lstrip(" ")
        colon = find_mapping_colon(stripped)
        if colon == -1:
            raise ValidationError(f"Line {lineno}: expected 'key: value' mapping entry, got {stripped!r}")
        key_raw = stripped[:colon].strip()
        if not key_raw:
            raise ValidationError(f"Line {lineno}: empty mapping key")
        key = str(parse_scalar(key_raw))
        if key in mapping:
            raise ValidationError(f"Line {lineno}: duplicate mapping key {key!r}")
        rest = strip_inline_comment(stripped[colon + 1 :].strip())

        child_lines: list[tuple[int, str]] = []
        idx += 1
        while idx < len(lines):
            next_raw = lines[idx][1]
            next_indent = len(next_raw) - len(next_raw.lstrip(" "))
            if next_indent > indent:
                child_lines.append(lines[idx])
                idx += 1
            else:
                break

        if rest:
            if child_lines:
                raise ValidationError(f"Line {lineno}: key {key!r} has both inline value and nested block")
            mapping[key] = parse_value(rest)
        elif child_lines:
            mapping[key] = parse_yaml_block(child_lines, indent + 1)
        else:
            mapping[key] = None
    return mapping


def extract_frontmatter(text: str) -> tuple[bool, dict[str, Any] | None, str, str | None]:
    """Extract YAML frontmatter from Markdown text.

    Returns (has_frontmatter, parsed_dict, body_text, error_message).
    """
    lines = text.splitlines()
    if not lines or lines[0].strip() != "---":
        return False, None, text, None

    end_idx: int | None = None
    for i in range(1, len(lines)):
        if lines[i].strip() in ("---", "..."):
            end_idx = i
            break
    if end_idx is None:
        return True, None, "", "Opening '---' frontmatter fence has no closing '---'"

    fm_lines: list[tuple[int, str]] = []
    for i in range(1, end_idx):
        line = lines[i]
        if "\t" in line[: len(line) - len(line.lstrip())]:
            return True, None, "", f"Line {i + 1}: tab character used for YAML indentation"
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        fm_lines.append((i + 1, line))

    body = "\n".join(lines[end_idx + 1 :])
    if not fm_lines:
        return True, {}, body, None

    try:
        parsed = parse_yaml_block(fm_lines, 0)
    except ValidationError as exc:
        return True, None, body, f"Invalid YAML frontmatter: {exc}"

    if not isinstance(parsed, dict):
        return True, None, body, "Frontmatter root must be a YAML mapping"
    return True, parsed, body, None


def strip_inline_code(line: str) -> str:
    """Remove backtick-delimited inline code spans from a Markdown line."""
    return re.sub(r"(`+)(?:(?!\1).)*?\1", "", line)


def is_external_url(target: str) -> bool:
    parsed = urlparse(target)
    return parsed.scheme in ("http", "https", "mailto", "tel")


def resolve_local_link(
    raw_target: str,
    current_file: Path,
    docs_dir: Path,
) -> tuple[bool, str | None]:
    """Validate an internal Markdown link or source resource path."""
    target = raw_target.strip()
    if target.startswith("<") and target.endswith(">"):
        target = target[1:-1].strip()
    # Drop optional link title: path "title"
    if not target.startswith(("http://", "https://")) and " " in target:
        target = target.split(None, 1)[0]
    if not target or target.startswith("#"):
        return True, None
    if target.lower().startswith("file:"):
        return False, f"Forbidden file:// URI link: {target}"
    if "\\" in target:
        return False, f"Backslash path separator in link: {target}"
    if is_external_url(target):
        return True, None

    parsed = urlparse(target)
    if parsed.scheme:
        return False, f"Unsupported URI scheme in link: {target}"

    path_part = unquote(parsed.path)
    if not path_part:
        return True, None

    docs_root = docs_dir.resolve()
    if path_part.startswith("/"):
        resolved = (docs_root / path_part.lstrip("/")).resolve()
    else:
        resolved = (current_file.parent / path_part).resolve()

    try:
        resolved.relative_to(docs_root)
    except ValueError:
        return False, f"Link escapes docs/ bundle root: {target}"

    if not resolved.exists():
        return False, f"Broken internal link target: {target}"

    return True, None


def collect_links(markdown_body: str, start_line: int) -> list[tuple[int, str]]:
    """Collect (line_number, raw_target) tuples from Markdown text outside code."""
    links: list[tuple[int, str]] = []
    in_fence = False
    fence_char = ""
    fence_len = 0

    for offset, line in enumerate(markdown_body.splitlines()):
        lineno = start_line + offset
        fence_match = FENCE_RE.match(line)
        if fence_match:
            delim = fence_match.group(1)
            if not in_fence:
                in_fence = True
                fence_char = delim[0]
                fence_len = len(delim)
            elif delim[0] == fence_char and len(delim) >= fence_len:
                in_fence = False
            continue
        if in_fence:
            continue

        cleaned = strip_inline_code(line)
        ref_match = REF_DEF_RE.match(cleaned)
        if ref_match:
            links.append((lineno, ref_match.group(1)))
            continue
        for match in INLINE_LINK_RE.finditer(cleaned):
            links.append((lineno, match.group(1)))
    return links


def validate_timestamps(
    obj: Any,
    key_path: str,
    rel_file: str,
    errors: list[str],
) -> None:
    """Recursively validate RFC 3339 format for timestamp fields."""
    if isinstance(obj, dict):
        for k, v in obj.items():
            sub_path = f"{key_path}.{k}" if key_path else k
            if (k == "at" or k.endswith("_at")) and v is not None:
                if not isinstance(v, str) or not RFC3339_RE.match(v):
                    errors.append(
                        f"{rel_file}: frontmatter '{sub_path}' must be an RFC 3339 timestamp, got {v!r}"
                    )
            else:
                validate_timestamps(v, sub_path, rel_file, errors)
    elif isinstance(obj, list):
        for idx, item in enumerate(obj):
            validate_timestamps(item, f"{key_path}[{idx}]", rel_file, errors)


def validate_docs(docs_dir: Path, repo_root: Path) -> list[str]:
    errors: list[str] = []

    if not docs_dir.is_dir():
        return [f"docs directory does not exist: {docs_dir}"]

    root_index = docs_dir / "index.md"
    if not root_index.is_file():
        errors.append("docs/index.md: missing root bundle index file")

    md_files = sorted(docs_dir.rglob("*.md"))
    index_links_by_dir: dict[Path, set[Path]] = {}

    for md_file in md_files:
        try:
            rel_file = md_file.relative_to(repo_root).as_posix()
        except ValueError:
            rel_file = md_file.as_posix()

        text = md_file.read_text(encoding="utf-8")
        has_fm, fm, body, fm_err = extract_frontmatter(text)
        body_start_line = len(text.splitlines()) - len(body.splitlines()) + 1

        is_root_index = md_file.resolve() == root_index.resolve()
        is_log = md_file.resolve() == (docs_dir / "log.md").resolve()
        is_subdir_index = (not is_root_index) and md_file.name == "index.md"

        if is_root_index:
            if not has_fm:
                errors.append(f"{rel_file}: missing required YAML frontmatter")
            elif fm_err:
                errors.append(f"{rel_file}: {fm_err}")
            elif fm is not None:
                okf_ver = fm.get("okf_version")
                if not isinstance(okf_ver, str) or okf_ver != "0.3":
                    errors.append(
                        f'{rel_file}: frontmatter must contain okf_version: "0.3" (string), got {okf_ver!r}'
                    )
                for req in ("title", "description"):
                    val = fm.get(req)
                    if not isinstance(val, str) or not val.strip():
                        errors.append(f"{rel_file}: frontmatter missing non-empty '{req}'")
                validate_timestamps(fm, "", rel_file, errors)
        elif is_log or is_subdir_index:
            if has_fm:
                errors.append(f"{rel_file}: must NOT contain YAML frontmatter (OKF v0.3)")
        else:
            # Concept document
            if not has_fm:
                errors.append(f"{rel_file}: concept document missing required YAML frontmatter")
            elif fm_err:
                errors.append(f"{rel_file}: {fm_err}")
            elif fm is not None:
                for req in ("type", "title"):
                    val = fm.get(req)
                    if not isinstance(val, str) or not val.strip():
                        errors.append(f"{rel_file}: frontmatter missing non-empty '{req}'")
                validate_timestamps(fm, "", rel_file, errors)

                sources = fm.get("sources")
                if sources is not None:
                    if not isinstance(sources, list):
                        errors.append(f"{rel_file}: frontmatter 'sources' must be a list")
                    else:
                        for idx, src in enumerate(sources):
                            if not isinstance(src, dict):
                                errors.append(f"{rel_file}: sources[{idx}] must be a mapping")
                                continue
                            src_id = src.get("id")
                            if not isinstance(src_id, str) or not src_id.strip():
                                errors.append(f"{rel_file}: sources[{idx}] missing non-empty 'id'")
                            resource = src.get("resource")
                            if not isinstance(resource, str) or not resource.strip():
                                errors.append(f"{rel_file}: sources[{idx}] missing non-empty 'resource'")
                            else:
                                ok, link_err = resolve_local_link(resource, md_file, docs_dir)
                                if not ok:
                                    errors.append(f"{rel_file}: sources[{idx}].resource: {link_err}")

        # Validate Markdown links inside body (and entire file if no frontmatter)
        links = collect_links(body if has_fm else text, body_start_line if has_fm else 1)
        resolved_targets: set[Path] = set()
        for lineno, raw_target in links:
            ok, link_err = resolve_local_link(raw_target, md_file, docs_dir)
            if not ok:
                errors.append(f"{rel_file}:{lineno}: {link_err}")
            else:
                target = raw_target.strip().strip("<>")
                if not target.startswith("#") and not is_external_url(target) and "\\" not in target:
                    parsed = urlparse(target.split(None, 1)[0] if " " in target else target)
                    path_part = unquote(parsed.path)
                    if path_part:
                        if path_part.startswith("/"):
                            resolved_targets.add((docs_dir.resolve() / path_part.lstrip("/")).resolve())
                        else:
                            resolved_targets.add((md_file.parent / path_part).resolve())

        if is_subdir_index or is_root_index:
            index_links_by_dir[md_file.parent.resolve()] = resolved_targets

    # Ensure every concept doc is listed in its directory's index.md (if present)
    for md_file in md_files:
        if md_file.name in ("index.md", "log.md"):
            continue
        parent_dir = md_file.parent.resolve()
        if parent_dir in index_links_by_dir and md_file.resolve() not in index_links_by_dir[parent_dir]:
            rel_file = md_file.relative_to(repo_root).as_posix()
            rel_idx = (md_file.parent / "index.md").relative_to(repo_root).as_posix()
            errors.append(f"{rel_file}: not listed in {rel_idx}")

    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate OKF v0.3 docs bundle.")
    repo_root = Path(__file__).resolve().parent.parent
    parser.add_argument(
        "--docs-dir",
        type=Path,
        default=repo_root / "docs",
        help="Path to the docs/ bundle directory (default: <repo>/docs)",
    )
    args = parser.parse_args()

    docs_dir = args.docs_dir.resolve()
    errors = validate_docs(docs_dir, repo_root)
    md_count = len(list(docs_dir.rglob("*.md"))) if docs_dir.is_dir() else 0

    if errors:
        print(f"OKF v0.3 validation FAILED ({len(errors)} error(s) across {md_count} Markdown files):", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print(f"OKF v0.3 validation PASSED ({md_count} Markdown files checked).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
