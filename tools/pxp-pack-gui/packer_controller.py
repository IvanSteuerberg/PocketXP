#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Pure Python 3 standard-library controller for the PocketXP pxp-pack GUI.

Kept strictly independent from tkinter so presets, CLI construction, binary
discovery, 3DS SD card detection/copy, and subprocess execution are 100%
testable headlessly in CI without a display server.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
import threading
from typing import Callable, Iterable, Sequence

ARCHIVE_INPUT_EXTENSIONS = frozenset({".rgssad", ".rgss2a", ".rgss3a"})
SD_GAMES_SUBDIR = Path("3ds") / "pocketxp" / "games"


@dataclass(frozen=True)
class PackPreset:
    id: str
    label: str
    description: str
    cli_args: tuple[str, ...]


PRESETS: tuple[PackPreset, ...] = (
    PackPreset(
        id="compact_n3ds",
        label="Compact New 3DS (Recommended)",
        description=(
            "ETC1A4 hardware textures + LZ4 + hybrid audio (<= 22.05 kHz ADPCM). "
            "Smaller than the original PC folder with fast PICA200 decode."
        ),
        cli_args=(
            "--tex-format", "etc1a4",
            "--compress-tex", "lz4",
            "--audio-mode", "hybrid",
            "--audio-max-rate", "22050",
        ),
    ),
    PackPreset(
        id="max_quality_n3ds",
        label="Max Quality New 3DS",
        description=(
            "Automatic high-fidelity textures + LZ4 + hybrid audio at original "
            "sample rate. Larger output size, sharper sprites and UI text."
        ),
        cli_args=(
            "--tex-format", "auto",
            "--compress-tex", "lz4",
            "--audio-mode", "hybrid",
        ),
    ),
    PackPreset(
        id="legacy_ruby18_compact",
        label="Legacy Ruby 1.8 Compact",
        description=(
            "Compact New 3DS settings plus offline Ruby 1.8 syntax rewrite "
            "patches (--rewrite-ruby18) for older RGSS1 projects."
        ),
        cli_args=(
            "--tex-format", "etc1a4",
            "--compress-tex", "lz4",
            "--audio-mode", "hybrid",
            "--audio-max-rate", "22050",
            "--rewrite-ruby18",
        ),
    ),
)

PRESET_BY_ID: dict[str, PackPreset] = {preset.id: preset for preset in PRESETS}


@dataclass
class PackRequest:
    input_path: Path
    output_path: Path
    preset_id: str = "compact_n3ds"
    soundfont_path: Path | None = None
    verify: bool = True
    threads: int | None = None
    report_path: Path | None = None
    binary_path: Path | None = None


@dataclass
class PackSummary:
    ok: bool
    exit_code: int
    command: list[str] = field(default_factory=list)
    input_bytes: int = 0
    output_bytes: int = 0
    entry_count: int = 0
    warnings: list[str] = field(default_factory=list)
    fat32_limit_exceeded: bool = False
    cancelled: bool = False
    error_message: str = ""
    log_lines: list[str] = field(default_factory=list)

    @property
    def size_delta_percent(self) -> float | None:
        if self.input_bytes <= 0 or self.output_bytes <= 0:
            return None
        return ((self.output_bytes - self.input_bytes) / self.input_bytes) * 100.0


def get_preset(preset_id: str) -> PackPreset:
    if preset_id not in PRESET_BY_ID:
        valid = ", ".join(PRESET_BY_ID)
        raise ValueError(f"Unknown preset '{preset_id}' (expected one of: {valid})")
    return PRESET_BY_ID[preset_id]


def suggest_output_path(input_path: str | Path) -> Path:
    """Suggest a sibling `<name>.pxp` path for a project folder or RGSSAD file."""
    raw = Path(input_path)
    if raw.suffix.lower() in ARCHIVE_INPUT_EXTENSIONS:
        stem = raw.stem or "game"
        return raw.with_name(f"{stem}.pxp")
    name = raw.name or "game"
    return raw.parent / f"{name}.pxp"


def _is_usable_executable(path: Path) -> bool:
    if not path.is_file():
        return False
    if platform.system() == "Windows":
        return True
    return os.access(path, os.X_OK)


def find_pxp_pack_binary(
    extra_search_dirs: Sequence[str | Path] | None = None,
    env_path: str | None = None,
    module_file: str | Path | None = None,
) -> Path | None:
    """Locate `pxp-pack` / `pxp-pack.exe` next to the script, in build-host/, or on PATH."""
    names = ("pxp-pack.exe", "pxp-pack") if platform.system() == "Windows" else ("pxp-pack", "pxp-pack.exe")
    search_dirs: list[Path] = []

    if extra_search_dirs:
        for d in extra_search_dirs:
            search_dirs.append(Path(d))

    origin = Path(module_file if module_file is not None else __file__).resolve().parent
    repo_root = origin.parent.parent
    search_dirs.extend([
        origin,
        repo_root / "build-host",
        repo_root / "build-host" / "Release",
        repo_root / "build",
        repo_root / "build" / "Release",
        repo_root,
    ])

    seen: set[Path] = set()
    for directory in search_dirs:
        try:
            resolved_dir = directory.resolve()
        except OSError:
            resolved_dir = directory
        if resolved_dir in seen:
            continue
        seen.add(resolved_dir)
        for name in names:
            candidate = resolved_dir / name
            if _is_usable_executable(candidate):
                return candidate

    which_path = os.environ.get("PATH", "") if env_path is None else env_path
    for name in names:
        found = shutil.which(name, path=which_path)
        if found:
            return Path(found)
    return None


def build_pack_command(binary: str | Path, request: PackRequest) -> list[str]:
    """Build the validated `pxp-pack` CLI argv list for a PackRequest."""
    preset = get_preset(request.preset_id)
    if not str(request.input_path).strip():
        raise ValueError("Input game folder or archive path is required.")
    if not str(request.output_path).strip():
        raise ValueError("Output .pxp path is required.")

    cmd: list[str] = [
        str(binary),
        str(request.input_path),
        "-o",
        str(request.output_path),
    ]
    cmd.extend(preset.cli_args)

    if request.soundfont_path is not None and str(request.soundfont_path).strip():
        cmd.extend(["--soundfont", str(request.soundfont_path)])
    if request.threads is not None and request.threads > 0:
        cmd.extend(["--threads", str(request.threads)])
    if request.verify:
        cmd.append("--verify")
    if request.report_path is not None and str(request.report_path).strip():
        cmd.extend(["--report", str(request.report_path)])

    return cmd


def calculate_path_size_bytes(path: str | Path) -> int:
    """Return total byte size of a single file or recursive directory."""
    target = Path(path)
    if not target.exists():
        return 0
    if target.is_file():
        try:
            return target.stat().st_size
        except OSError:
            return 0
    total = 0
    for root, _dirs, files in os.walk(target):
        for fname in files:
            fpath = Path(root) / fname
            try:
                if fpath.is_file():
                    total += fpath.stat().st_size
            except OSError:
                continue
    return total


def format_bytes(num_bytes: int) -> str:
    """Format a byte count cleanly for human-readable UI summaries."""
    if num_bytes < 0:
        num_bytes = 0
    units = ("B", "KiB", "MiB", "GiB")
    value = float(num_bytes)
    for unit in units:
        if value < 1024.0 or unit == units[-1]:
            if unit == "B":
                return f"{int(value)} B"
            return f"{value:.2f} {unit}"
        value /= 1024.0
    return f"{num_bytes} B"


def _extract_warnings_from_logs(lines: Sequence[str]) -> list[str]:
    warnings: list[str] = []
    for raw in lines:
        line = raw.strip()
        low = line.lower()
        if not line:
            continue
        if (
            "warning:" in low
            or low.startswith("warn:")
            or "[warn]" in low
            or "fat32_limit_exceeded" in low
            or "skipping" in low
        ):
            warnings.append(line)
    return warnings


def run_pack(
    request: PackRequest,
    on_log: Callable[[str], None] | None = None,
    cancel_event: threading.Event | None = None,
    extra_search_dirs: Sequence[str | Path] | None = None,
) -> PackSummary:
    """Execute `pxp-pack` with live line-by-line log streaming and summary parsing."""
    binary = request.binary_path or find_pxp_pack_binary(extra_search_dirs=extra_search_dirs)
    if binary is None or not Path(binary).is_file():
        return PackSummary(
            ok=False,
            exit_code=-1,
            error_message=(
                "Could not locate pxp-pack binary. Build PocketXP host tools or "
                "select pxp-pack / pxp-pack.exe manually."
            ),
        )

    if not Path(request.input_path).exists():
        return PackSummary(
            ok=False,
            exit_code=-1,
            error_message=f"Input path does not exist: {request.input_path}",
        )

    if request.soundfont_path is not None and str(request.soundfont_path).strip():
        if not Path(request.soundfont_path).is_file():
            return PackSummary(
                ok=False,
                exit_code=-1,
                error_message=f"SoundFont file does not exist: {request.soundfont_path}",
            )

    input_bytes = calculate_path_size_bytes(request.input_path)
    temp_report_file: Path | None = None
    effective_request = request
    if request.report_path is None:
        fd, tmp_name = tempfile.mkstemp(prefix="pocketxp_pack_report_", suffix=".json")
        os.close(fd)
        temp_report_file = Path(tmp_name)
        effective_request = PackRequest(
            input_path=request.input_path,
            output_path=request.output_path,
            preset_id=request.preset_id,
            soundfont_path=request.soundfont_path,
            verify=request.verify,
            threads=request.threads,
            report_path=temp_report_file,
            binary_path=binary,
        )

    cmd = build_pack_command(binary, effective_request)
    log_lines: list[str] = []
    cancelled = False

    def emit(line: str) -> None:
        log_lines.append(line)
        if on_log is not None:
            on_log(line)

    try:
        Path(request.output_path).parent.mkdir(parents=True, exist_ok=True)
        emit(f"$ {' '.join(cmd)}")
        proc = subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
        )
        assert proc.stdout is not None
        for raw_line in proc.stdout:
            emit(raw_line.rstrip("\r\n"))
            if cancel_event is not None and cancel_event.is_set():
                cancelled = True
                proc.terminate()
                break
        if cancelled:
            try:
                proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=3.0)
            exit_code = -2
        else:
            exit_code = proc.wait()
    except OSError as exc:
        if temp_report_file is not None:
            temp_report_file.unlink(missing_ok=True)
        return PackSummary(
            ok=False,
            exit_code=-1,
            command=cmd,
            input_bytes=input_bytes,
            error_message=f"Failed to launch pxp-pack: {exc}",
            log_lines=log_lines,
        )

    warnings = _extract_warnings_from_logs(log_lines)
    entry_count = 0
    fat32_exceeded = False
    output_bytes = calculate_path_size_bytes(request.output_path)

    report_path = effective_request.report_path
    if report_path is not None and report_path.is_file():
        try:
            raw_json = report_path.read_text(encoding="utf-8").strip()
            if raw_json:
                data = json.loads(raw_json)
                if isinstance(data, dict):
                    entry_count = int(data.get("entry_count", data.get("entries", 0)) or 0)
                    fat32_exceeded = bool(data.get("fat32_limit_exceeded", False))
                    rep_out = data.get("output_bytes", data.get("archive_bytes"))
                    if isinstance(rep_out, int) and rep_out > 0:
                        output_bytes = rep_out
                    rep_warnings = data.get("warnings")
                    if isinstance(rep_warnings, list):
                        for item in rep_warnings:
                            text = str(item).strip()
                            if text and text not in warnings:
                                warnings.append(text)
        except (OSError, ValueError, TypeError):
            pass

    if temp_report_file is not None:
        temp_report_file.unlink(missing_ok=True)

    if fat32_exceeded:
        msg = "Output .pxp exceeded FAT32 4 GiB single-file limit."
        if msg not in warnings:
            warnings.append(msg)

    ok = (not cancelled) and (exit_code == 0) and Path(request.output_path).is_file()
    error_message = ""
    if cancelled:
        error_message = "Packing cancelled by user."
    elif not ok:
        error_message = f"pxp-pack exited with code {exit_code}."

    return PackSummary(
        ok=ok,
        exit_code=exit_code,
        command=cmd,
        input_bytes=input_bytes,
        output_bytes=output_bytes,
        entry_count=entry_count,
        warnings=warnings,
        fat32_limit_exceeded=fat32_exceeded,
        cancelled=cancelled,
        error_message=error_message,
        log_lines=log_lines,
    )


def _default_mount_candidates() -> list[Path]:
    candidates: list[Path] = []
    sys_name = platform.system()
    if sys_name == "Windows":
        for code in range(ord("D"), ord("Z") + 1):
            drive = Path(f"{chr(code)}:\\")
            if drive.exists():
                candidates.append(drive)
    elif sys_name == "Darwin":
        vols = Path("/Volumes")
        if vols.is_dir():
            candidates.extend(sorted(vols.iterdir()))
    else:
        user = os.environ.get("USER", "")
        bases = [Path("/mnt"), Path("/media"), Path("/run/media")]
        if user:
            bases.extend([Path("/media") / user, Path("/run/media") / user])
        for base in bases:
            if base.is_dir():
                try:
                    for child in sorted(base.iterdir()):
                        if child.is_dir():
                            candidates.append(child)
                except OSError:
                    continue
    return candidates


def detect_3ds_sd_roots(candidate_roots: Iterable[str | Path] | None = None) -> list[Path]:
    """Return mounted drive roots that contain a `/3ds/` directory."""
    roots = (
        [Path(p) for p in candidate_roots]
        if candidate_roots is not None
        else _default_mount_candidates()
    )
    detected: list[Path] = []
    seen: set[Path] = set()
    for root in roots:
        try:
            resolved = root.resolve()
        except OSError:
            resolved = root
        if resolved in seen:
            continue
        seen.add(resolved)
        if (resolved / "3ds").is_dir():
            detected.append(resolved)
    return detected


def copy_pxp_to_3ds_sd(
    pxp_path: str | Path,
    sd_root: str | Path,
    progress_callback: Callable[[int, int], None] | None = None,
) -> Path:
    """Atomically copy `<name>.pxp` to `<sd_root>/3ds/pocketxp/games/<name>.pxp`."""
    src = Path(pxp_path)
    if not src.is_file():
        raise FileNotFoundError(f"Packed archive not found: {src}")
    root = Path(sd_root)
    if not root.is_dir():
        raise FileNotFoundError(f"3DS SD root directory not found: {root}")

    dest_dir = root / SD_GAMES_SUBDIR
    dest_dir.mkdir(parents=True, exist_ok=True)
    dest = dest_dir / src.name
    tmp_dest = dest_dir / f"{src.name}.tmp"

    total_bytes = src.stat().st_size
    copied = 0
    chunk_size = 1024 * 1024  # 1 MiB streaming copy chunks
    try:
        with src.open("rb") as fin, tmp_dest.open("wb") as fout:
            while True:
                chunk = fin.read(chunk_size)
                if not chunk:
                    break
                fout.write(chunk)
                copied += len(chunk)
                if progress_callback is not None:
                    progress_callback(copied, total_bytes)
            fout.flush()
            try:
                os.fsync(fout.fileno())
            except OSError:
                pass
        os.replace(tmp_dest, dest)
    except Exception:
        tmp_dest.unlink(missing_ok=True)
        raise

    if progress_callback is not None and total_bytes == 0:
        progress_callback(0, 0)
    return dest


# ============================================================================
# 3DS Home Menu Forwarder (.cia) Integration
# ============================================================================


@dataclass(frozen=True)
class ForwarderTools:
    builder_script: Path | None
    bannertool: Path | None
    makerom: Path | None
    stub_elf: Path | None

    @property
    def missing_tools(self) -> list[str]:
        missing: list[str] = []
        if self.builder_script is None:
            missing.append("tools/pxp-forwarder/build_forwarder.py")
        if self.bannertool is None:
            missing.append("bannertool")
        if self.makerom is None:
            missing.append("makerom")
        if self.stub_elf is None:
            missing.append("pxp-forwarder.elf")
        return missing

    @property
    def ready_for_cia(self) -> bool:
        return len(self.missing_tools) == 0


@dataclass
class ForwarderRequest:
    game_path: Path
    output_cia: Path
    title: str = ""
    sd_path: str = ""
    icon_path: Path | None = None
    banner_path: Path | None = None
    stub_elf_path: Path | None = None
    dry_run: bool = False


@dataclass
class ForwarderSummary:
    ok: bool
    exit_code: int
    command: list[str] = field(default_factory=list)
    output_cia: Path | None = None
    missing_tools: list[str] = field(default_factory=list)
    error_message: str = ""
    log_lines: list[str] = field(default_factory=list)


def suggest_forwarder_output_path(game_path: str | Path) -> Path:
    """Suggest `<stem>-forwarder.cia` beside the target `.pxp` or folder."""
    raw = Path(game_path)
    if raw.suffix.lower() in ({".pxp"} | ARCHIVE_INPUT_EXTENSIONS):
        stem = raw.stem or "game"
        return raw.with_name(f"{stem}-forwarder.cia")
    name = raw.name or "game"
    return raw.parent / f"{name}-forwarder.cia"


def find_forwarder_tools(
    env_path: str | None = None,
    module_file: str | Path | None = None,
    extra_stub_dirs: Sequence[str | Path] | None = None,
) -> ForwarderTools:
    """Locate build_forwarder.py, bannertool, makerom, and prebuilt pxp-forwarder.elf."""
    origin = Path(module_file if module_file is not None else __file__).resolve().parent
    repo_root = origin.parent.parent

    builder_cand = repo_root / "tools" / "pxp-forwarder" / "build_forwarder.py"
    builder = builder_cand if builder_cand.is_file() else None

    which_path = os.environ.get("PATH", "") if env_path is None else env_path
    bt = shutil.which("bannertool", path=which_path)
    mr = shutil.which("makerom", path=which_path)

    stub_dirs: list[Path] = []
    if extra_stub_dirs:
        stub_dirs.extend(Path(d) for d in extra_stub_dirs)
    stub_dirs.extend([
        origin,
        repo_root / "tools" / "pxp-forwarder",
        repo_root / "build-3ds-full" / "tools" / "pxp-forwarder",
        repo_root / "build-3ds" / "tools" / "pxp-forwarder",
        repo_root / "build-3ds-full",
        repo_root / "build-3ds",
    ])
    stub_elf: Path | None = None
    for d in stub_dirs:
        cand = d / "pxp-forwarder.elf"
        if cand.is_file() and cand.stat().st_size > 0:
            stub_elf = cand.resolve()
            break

    return ForwarderTools(
        builder_script=builder,
        bannertool=Path(bt) if bt else None,
        makerom=Path(mr) if mr else None,
        stub_elf=stub_elf,
    )


def build_forwarder_command(
    builder_script: str | Path,
    request: ForwarderRequest,
    python_executable: str | None = None,
) -> list[str]:
    """Build the validated `build_forwarder.py` subprocess argv list."""
    if not str(request.game_path).strip():
        raise ValueError("Game path (.pxp or folder) is required for forwarder creation.")
    if not str(request.output_cia).strip():
        raise ValueError("Output forwarder .cia path is required.")

    py = python_executable or os.environ.get("PYTHON3") or shutil.which("python3") or "python3"
    cmd: list[str] = [
        py,
        str(builder_script),
        "--game-path",
        str(request.game_path),
        "--out",
        str(request.output_cia),
    ]
    if request.title.strip():
        cmd.extend(["--title", request.title.strip()])
    if request.sd_path.strip():
        cmd.extend(["--sd-path", request.sd_path.strip()])
    if request.icon_path is not None and str(request.icon_path).strip():
        cmd.extend(["--icon", str(request.icon_path)])
    if request.banner_path is not None and str(request.banner_path).strip():
        cmd.extend(["--banner", str(request.banner_path)])
    if request.stub_elf_path is not None and str(request.stub_elf_path).strip():
        cmd.extend(["--stub-elf", str(request.stub_elf_path)])
    if request.dry_run:
        cmd.append("--dry-run")
    return cmd


def run_build_forwarder(
    request: ForwarderRequest,
    on_log: Callable[[str], None] | None = None,
    env_path: str | None = None,
    extra_stub_dirs: Sequence[str | Path] | None = None,
) -> ForwarderSummary:
    """Invoke `tools/pxp-forwarder/build_forwarder.py` and stream output cleanly."""
    tools = find_forwarder_tools(env_path=env_path, extra_stub_dirs=extra_stub_dirs)
    if tools.builder_script is None:
        return ForwarderSummary(
            ok=False,
            exit_code=-1,
            missing_tools=["tools/pxp-forwarder/build_forwarder.py"],
            error_message="Forwarder builder script not found: tools/pxp-forwarder/build_forwarder.py",
        )

    effective_stub = request.stub_elf_path or tools.stub_elf
    if not request.dry_run:
        missing: list[str] = []
        if tools.bannertool is None:
            missing.append("bannertool")
        if tools.makerom is None:
            missing.append("makerom")
        if effective_stub is None or not Path(effective_stub).is_file():
            missing.append("pxp-forwarder.elf")
        if missing:
            return ForwarderSummary(
                ok=False,
                exit_code=-1,
                missing_tools=missing,
                error_message=(
                    "Cannot build 3DS Home Menu forwarder (.cia) because required tool(s) "
                    f"are unavailable: {', '.join(missing)}. Install bannertool + makerom "
                    "(or run inside docker/Dockerfile.3ds) and build target `pxp-forwarder`."
                ),
            )

    effective_req = ForwarderRequest(
        game_path=request.game_path,
        output_cia=request.output_cia,
        title=request.title,
        sd_path=request.sd_path,
        icon_path=request.icon_path,
        banner_path=request.banner_path,
        stub_elf_path=effective_stub,
        dry_run=request.dry_run,
    )
    cmd = build_forwarder_command(tools.builder_script, effective_req)
    log_lines: list[str] = []

    def emit(line: str) -> None:
        log_lines.append(line)
        if on_log is not None:
            on_log(line)

    try:
        emit(f"$ {' '.join(cmd)}")
        with subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
        ) as proc:
            assert proc.stdout is not None
            for raw_line in proc.stdout:
                emit(raw_line.rstrip("\r\n"))
            exit_code = proc.wait()
    except OSError as exc:
        return ForwarderSummary(
            ok=False,
            exit_code=-1,
            command=cmd,
            error_message=f"Failed to launch forwarder builder: {exc}",
            log_lines=log_lines,
        )

    ok = (exit_code == 0) and (request.dry_run or Path(request.output_cia).is_file())
    return ForwarderSummary(
        ok=ok,
        exit_code=exit_code,
        command=cmd,
        output_cia=request.output_cia if ok else None,
        error_message="" if ok else f"Forwarder builder exited with code {exit_code}.",
        log_lines=log_lines,
    )

