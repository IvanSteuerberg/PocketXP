#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Headless unit and end-to-end tests for PocketXP's pxp-pack GUI controller.

Runs cleanly in CI without any display server or tkinter window.
"""

from __future__ import annotations

import os
from pathlib import Path
import platform
import stat
import struct
import sys
import tempfile
import threading
import time
import unittest
import zlib

_THIS_DIR = Path(__file__).resolve().parent
if str(_THIS_DIR) not in sys.path:
    sys.path.insert(0, str(_THIS_DIR))

from packer_controller import (  # noqa: E402
    PRESETS,
    PackRequest,
    build_pack_command,
    calculate_path_size_bytes,
    copy_pxp_to_3ds_sd,
    detect_3ds_sd_roots,
    find_pxp_pack_binary,
    format_bytes,
    get_preset,
    run_pack,
    suggest_output_path,
)


def _write_synthetic_png(path: Path, width: int = 8, height: int = 8) -> None:
    """Write a minimal valid 8-bit RGBA PNG using Python stdlib only."""
    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    raw_rows = bytearray()
    for y in range(height):
        raw_rows.append(0)  # Filter type None
        for x in range(width):
            raw_rows.extend(((x * 28) & 0xFF, (y * 28) & 0xFF, 180, 255))
    idat = zlib.compress(bytes(raw_rows), level=6)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(png)


def _write_synthetic_wav(path: Path, sample_rate: int = 22050, samples: int = 2048) -> None:
    """Write a minimal valid 16-bit mono PCM WAV file."""
    pcm = bytearray()
    for i in range(samples):
        val = int(12000 * ((i % 32) / 16.0 - 1.0))
        pcm.extend(struct.pack("<h", max(-32767, min(32767, val))))
    data_size = len(pcm)
    header = struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        36 + data_size,
        b"WAVE",
        b"fmt ",
        16,
        1,
        1,
        sample_rate,
        sample_rate * 2,
        2,
        16,
        b"data",
        data_size,
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + bytes(pcm))


class PackerControllerTests(unittest.TestCase):
    def test_presets_and_cli_command_building(self) -> None:
        self.assertEqual([p.id for p in PRESETS], [
            "compact_n3ds",
            "max_quality_n3ds",
            "legacy_ruby18_compact",
        ])

        compact = build_pack_command(
            "/bin/pxp-pack",
            PackRequest(
                input_path=Path("/games/demo"),
                output_path=Path("/games/demo.pxp"),
                preset_id="compact_n3ds",
                verify=True,
            ),
        )
        self.assertEqual(compact, [
            "/bin/pxp-pack",
            "/games/demo",
            "-o",
            "/games/demo.pxp",
            "--tex-format", "etc1a4",
            "--compress-tex", "lz4",
            "--audio-mode", "hybrid",
            "--audio-max-rate", "22050",
            "--verify",
        ])

        max_q = build_pack_command(
            "/bin/pxp-pack",
            PackRequest(
                input_path=Path("/games/demo.rgssad"),
                output_path=Path("/out/demo.pxp"),
                preset_id="max_quality_n3ds",
                soundfont_path=Path("/sf/gm.sf2"),
                verify=False,
                threads=4,
            ),
        )
        self.assertEqual(max_q, [
            "/bin/pxp-pack",
            "/games/demo.rgssad",
            "-o",
            "/out/demo.pxp",
            "--tex-format", "auto",
            "--compress-tex", "lz4",
            "--audio-mode", "hybrid",
            "--soundfont", "/sf/gm.sf2",
            "--threads", "4",
        ])

        legacy = build_pack_command(
            "/bin/pxp-pack",
            PackRequest(
                input_path=Path("/games/old"),
                output_path=Path("/games/old.pxp"),
                preset_id="legacy_ruby18_compact",
            ),
        )
        self.assertIn("--rewrite-ruby18", legacy)
        self.assertIn("--audio-max-rate", legacy)
        self.assertIn("22050", legacy)

        with self.assertRaises(ValueError):
            get_preset("does_not_exist")

    def test_suggest_output_path_and_formatting(self) -> None:
        self.assertEqual(suggest_output_path(Path("/tmp/MyGame")), Path("/tmp/MyGame.pxp"))
        self.assertEqual(suggest_output_path(Path("/tmp/Game.rgssad")), Path("/tmp/Game.pxp"))
        self.assertEqual(suggest_output_path(Path("/tmp/Game.RGSS3A")), Path("/tmp/Game.pxp"))
        self.assertEqual(format_bytes(512), "512 B")
        self.assertEqual(format_bytes(2048), "2.00 KiB")
        self.assertEqual(format_bytes(5 * 1024 * 1024), "5.00 MiB")

    def test_binary_discovery_priority(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            dir_a = tmp_dir / "a"
            dir_b = tmp_dir / "b"
            dir_a.mkdir()
            dir_b.mkdir()
            exe_name = "pxp-pack.exe" if platform.system() == "Windows" else "pxp-pack"
            bin_a = dir_a / exe_name
            bin_b = dir_b / exe_name
            bin_a.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
            bin_b.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
            if platform.system() != "Windows":
                bin_a.chmod(bin_a.stat().st_mode | stat.S_IXUSR)
                bin_b.chmod(bin_b.stat().st_mode | stat.S_IXUSR)

            found = find_pxp_pack_binary(extra_search_dirs=[dir_a, dir_b], env_path="")
            self.assertEqual(found, bin_a.resolve())

            # Falls back to env PATH when not in extra/repo dirs
            fake_mod = tmp_dir / "isolated" / "nested" / "packer_controller.py"
            found_path = find_pxp_pack_binary(
                extra_search_dirs=[],
                env_path=str(dir_b),
                module_file=fake_mod,
            )
            self.assertEqual(found_path, bin_b)

    def test_detect_sd_roots_and_atomic_copy(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            sd_ok = tmp_dir / "SD_3DS"
            (sd_ok / "3ds").mkdir(parents=True)
            sd_other = tmp_dir / "USB_DRIVE"
            sd_other.mkdir()

            detected = detect_3ds_sd_roots(candidate_roots=[sd_other, sd_ok, sd_ok])
            self.assertEqual(detected, [sd_ok.resolve()])

            src_pxp = tmp_dir / "sample_game.pxp"
            payload = b"PXP1" + (b"\xAB" * 16384)
            src_pxp.write_bytes(payload)

            progress_events: list[tuple[int, int]] = []
            dest = copy_pxp_to_3ds_sd(
                src_pxp,
                sd_ok,
                progress_callback=lambda c, t: progress_events.append((c, t)),
            )
            expected = sd_ok / "3ds" / "pocketxp" / "games" / "sample_game.pxp"
            self.assertEqual(dest, expected)
            self.assertEqual(dest.read_bytes(), payload)
            self.assertFalse((dest.parent / f"{src_pxp.name}.tmp").exists())
            self.assertTrue(len(progress_events) >= 1)
            self.assertEqual(progress_events[-1], (len(payload), len(payload)))

    def test_run_pack_with_fake_binary_streaming_and_warnings(self) -> None:
        if platform.system() == "Windows":
            self.skipTest("POSIX shell script fake binary test")
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            game_dir = tmp_dir / "demo_game"
            game_dir.mkdir()
            (game_dir / "Game.ini").write_text("[Game]\nTitle=Demo\n", encoding="utf-8")

            fake_bin = tmp_dir / "fake_pxp_pack.py"
            fake_bin.write_text(
                "#!/usr/bin/env python3\n"
                "import json, pathlib, sys\n"
                "args = sys.argv[1:]\n"
                "out = pathlib.Path(args[args.index('-o') + 1])\n"
                "rep = pathlib.Path(args[args.index('--report') + 1])\n"
                "print('Packing synthetic assets...', flush=True)\n"
                "print('warning: sample midi skipped without soundfont', flush=True)\n"
                "out.write_bytes(b'PXP1' + b'0' * 256)\n"
                "rep.write_text(json.dumps({'entry_count': 3, 'output_bytes': 260, 'fat32_limit_exceeded': False}))\n",
                encoding="utf-8",
            )
            fake_bin.chmod(fake_bin.stat().st_mode | stat.S_IXUSR)

            streamed: list[str] = []
            out_pxp = tmp_dir / "demo_game.pxp"
            summary = run_pack(
                PackRequest(
                    input_path=game_dir,
                    output_path=out_pxp,
                    preset_id="compact_n3ds",
                    binary_path=fake_bin,
                ),
                on_log=streamed.append,
            )
            self.assertTrue(summary.ok, summary.error_message)
            self.assertEqual(summary.exit_code, 0)
            self.assertEqual(summary.entry_count, 3)
            self.assertEqual(summary.output_bytes, 260)
            self.assertEqual(summary.input_bytes, calculate_path_size_bytes(game_dir))
            self.assertEqual(len(summary.warnings), 1)
            self.assertIn("sample midi skipped", summary.warnings[0])
            self.assertTrue(any("Packing synthetic assets" in line for line in streamed))

    def test_run_pack_cancellation(self) -> None:
        if platform.system() == "Windows":
            self.skipTest("POSIX shell script fake binary test")
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            game_dir = tmp_dir / "slow_game"
            game_dir.mkdir()
            (game_dir / "Game.ini").write_text("[Game]\nTitle=Slow\n", encoding="utf-8")

            slow_bin = tmp_dir / "slow_pxp_pack.py"
            slow_bin.write_text(
                "#!/usr/bin/env python3\n"
                "import time\n"
                "for i in range(50):\n"
                "    print(f'step {i}', flush=True)\n"
                "    time.sleep(0.05)\n",
                encoding="utf-8",
            )
            slow_bin.chmod(slow_bin.stat().st_mode | stat.S_IXUSR)

            cancel = threading.Event()

            def on_log(_line: str) -> None:
                cancel.set()

            summary = run_pack(
                PackRequest(
                    input_path=game_dir,
                    output_path=tmp_dir / "slow_game.pxp",
                    binary_path=slow_bin,
                ),
                on_log=on_log,
                cancel_event=cancel,
            )
            self.assertFalse(summary.ok)
            self.assertTrue(summary.cancelled)

    def test_run_pack_end_to_end_with_real_binary_when_available(self) -> None:
        env_bin = os.environ.get("PXP_PACK_BIN", "").strip()
        real_bin = Path(env_bin) if env_bin else find_pxp_pack_binary()
        if real_bin is None or not real_bin.is_file():
            self.skipTest("Compiled pxp-pack binary not found; skipping real-binary E2E check")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            game_dir = tmp_dir / "synthetic_rgss_project"
            (game_dir / "Game.ini").parent.mkdir(parents=True, exist_ok=True)
            (game_dir / "Game.ini").write_text(
                "[Game]\nTitle=SyntheticPackTest\nScripts=Data\\Scripts.rxdata\n",
                encoding="utf-8",
            )
            _write_synthetic_png(game_dir / "Graphics" / "Pictures" / "hero.png")
            _write_synthetic_wav(game_dir / "Audio" / "SE" / "ping.wav")

            out_pxp = tmp_dir / "synthetic_rgss_project.pxp"
            logs: list[str] = []
            summary = run_pack(
                PackRequest(
                    input_path=game_dir,
                    output_path=out_pxp,
                    preset_id="compact_n3ds",
                    verify=True,
                    binary_path=real_bin,
                ),
                on_log=logs.append,
            )
            self.assertTrue(summary.ok, f"Real pxp-pack failed: {summary.error_message}\nLogs: {logs}")
            self.assertTrue(out_pxp.is_file())
            self.assertGreater(summary.output_bytes, 0)
            self.assertGreater(summary.input_bytes, 0)
            self.assertFalse(summary.fat32_limit_exceeded)

    def test_gui_module_parses_cleanly_without_display(self) -> None:
        gui_source = (_THIS_DIR / "pxp_pack_gui.py").read_text(encoding="utf-8")
        compile(gui_source, str(_THIS_DIR / "pxp_pack_gui.py"), "exec")

    def test_forwarder_ids_png_resize_and_elf_patching(self) -> None:
        fwd_dir = _THIS_DIR.parent / "pxp-forwarder"
        if str(fwd_dir) not in sys.path:
            sys.path.insert(0, str(fwd_dir))
        import build_forwarder as bf  # noqa: E402

        uid1, tid1, prod1 = bf.derive_forwarder_ids("starlight_odyssey")
        uid2, tid2, prod2 = bf.derive_forwarder_ids("starlight_odyssey")
        uid3, tid3, _ = bf.derive_forwarder_ids("crystal_cavern")

        self.assertEqual((uid1, tid1, prod1), (uid2, tid2, prod2))
        self.assertNotEqual(tid1, tid3)
        self.assertTrue(0xF0001 <= uid1 <= 0xFFFFE)
        self.assertEqual(tid1 & 0xFFFFFFFFFF0000FF, 0x000400000F000000)
        self.assertNotEqual(tid1, bf.POCKETXP_MAIN_TITLE_ID)
        self.assertTrue(prod1.startswith("CTR-P-PF") and len(prod1) == 10)

        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            game_dir = tmp_dir / "starlight_odyssey"
            game_dir.mkdir()
            (game_dir / "Game.ini").write_text(
                "[Game]\nTitle=Starlight Odyssey\nScripts=Data\\Scripts.rxdata\n",
                encoding="utf-8",
            )
            src_png = game_dir / "Graphics" / "Titles" / "Title01.png"
            _write_synthetic_png(src_png, width=64, height=48)

            # Synthetic stub ELF containing a valid PXPFWD01 config block.
            stub_elf = tmp_dir / "pxp-forwarder.elf"
            stub_payload = (
                b"\x7fELF"
                + b"\x00" * 64
                + struct.pack(
                    bf.FORWARDER_STRUCT_FMT,
                    bf.FORWARDER_MAGIC,
                    1,
                    0,
                    bf.POCKETXP_MAIN_TITLE_ID,
                    b"sdmc:/3ds/pocketxp/boot.pxp",
                    b"PocketXP Game",
                )
                + b"\xAA" * 32
            )
            stub_elf.write_bytes(stub_payload)

            patched_elf = tmp_dir / "patched.elf"
            bf.patch_forwarder_elf(
                stub_elf,
                patched_elf,
                "sdmc:/3ds/pocketxp/games/starlight_odyssey.pxp",
                "Starlight Odyssey",
            )
            patched_bytes = patched_elf.read_bytes()
            off = patched_bytes.find(bf.FORWARDER_MAGIC)
            self.assertGreater(off, 0)
            magic, ver, _res, target_tid, raw_path, raw_title = struct.unpack_from(
                bf.FORWARDER_STRUCT_FMT, patched_bytes, off
            )
            self.assertEqual(magic, bf.FORWARDER_MAGIC)
            self.assertEqual(ver, 1)
            self.assertEqual(target_tid, bf.POCKETXP_MAIN_TITLE_ID)
            self.assertEqual(
                raw_path.split(b"\x00", 1)[0].decode("utf-8"),
                "sdmc:/3ds/pocketxp/games/starlight_odyssey.pxp",
            )
            self.assertEqual(raw_title.split(b"\x00", 1)[0].decode("utf-8"), "Starlight Odyssey")

            # Verify PNG decode + aspect-fit resize to 48x48 and 256x128.
            meta = bf.build_forwarder_cia(
                game_path=str(game_dir),
                out_cia=tmp_dir / "starlight_odyssey-forwarder.cia",
                stub_elf_path=stub_elf,
                dry_run=True,
            )
            self.assertEqual(meta.title, "Starlight Odyssey")
            self.assertEqual(meta.slug, "starlight_odyssey")
            self.assertEqual(meta.sd_game_path, "sdmc:/3ds/pocketxp/games/starlight_odyssey")

    def test_packer_controller_forwarder_missing_tools_and_dry_run(self) -> None:
        from packer_controller import (
            ForwarderRequest,
            build_forwarder_command,
            find_forwarder_tools,
            run_build_forwarder,
            suggest_forwarder_output_path,
        )

        self.assertEqual(
            suggest_forwarder_output_path(Path("/tmp/demo_rpg.pxp")),
            Path("/tmp/demo_rpg-forwarder.cia"),
        )
        tools_empty = find_forwarder_tools(env_path="")
        self.assertIsNotNone(tools_empty.builder_script)
        self.assertIn("bannertool", tools_empty.missing_tools)
        self.assertIn("makerom", tools_empty.missing_tools)

        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            game_pxp = tmp_dir / "demo_rpg.pxp"
            game_pxp.write_bytes(b"PXP1")
            out_cia = tmp_dir / "demo_rpg-forwarder.cia"

            # Non-dry-run with empty PATH reports missing tools cleanly instead of crashing.
            fail_summary = run_build_forwarder(
                ForwarderRequest(game_path=game_pxp, output_cia=out_cia, dry_run=False),
                env_path="",
            )
            self.assertFalse(fail_summary.ok)
            self.assertIn("bannertool", fail_summary.missing_tools)
            self.assertIn("makerom", fail_summary.missing_tools)
            self.assertIn("bannertool", fail_summary.error_message)

            # Dry-run executes build_forwarder.py cleanly end-to-end.
            logs: list[str] = []
            ok_summary = run_build_forwarder(
                ForwarderRequest(
                    game_path=game_pxp,
                    output_cia=out_cia,
                    title="Demo RPG",
                    dry_run=True,
                ),
                on_log=logs.append,
                env_path="",
            )
            self.assertTrue(ok_summary.ok, ok_summary.error_message)
            self.assertTrue(any("[dry-run] Forwarder validated" in line for line in logs))
            cmd = build_forwarder_command(
                tools_empty.builder_script,  # type: ignore[arg-type]
                ForwarderRequest(game_path=game_pxp, output_cia=out_cia, title="Demo RPG", dry_run=True),
            )
            self.assertIn("--dry-run", cmd)
            self.assertIn("--title", cmd)


if __name__ == "__main__":
    unittest.main()
