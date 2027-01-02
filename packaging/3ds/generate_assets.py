#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Clean-room procedural 3DS Home Menu asset generator for PocketXP (Python stdlib only).

Generates 100% original, IP-agnostic packaging assets on demand into a build or
staging directory (never committed to git):
  - icon.png   : 48x48 RGBA8 PNG (SMDH Home Menu icon)
  - banner.png : 256x128 RGBA8 PNG (Home Menu top-screen banner)
  - banner.wav : 22050 Hz 16-bit mono PCM WAV (~1.2s harmonic chime)
"""

from __future__ import annotations

import argparse
import math
import struct
import sys
import wave
import zlib
from pathlib import Path

# Minimal clean-room 5x7 uppercase ASCII glyph bitmaps (5-bit rows, MSB left).
GLYPHS_5X7: dict[str, tuple[int, ...]] = {
    "0": (0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E),
    "1": (0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E),
    "2": (0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F),
    "3": (0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E),
    "4": (0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02),
    "5": (0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E),
    "6": (0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E),
    "7": (0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08),
    "8": (0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E),
    "9": (0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C),
    "A": (0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),
    "B": (0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E),
    "C": (0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E),
    "D": (0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C),
    "E": (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F),
    "F": (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10),
    "G": (0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F),
    "H": (0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),
    "I": (0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E),
    "J": (0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C),
    "K": (0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11),
    "L": (0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F),
    "M": (0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11),
    "N": (0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11),
    "O": (0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),
    "P": (0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10),
    "Q": (0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D),
    "R": (0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11),
    "S": (0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E),
    "T": (0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04),
    "U": (0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),
    "V": (0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04),
    "W": (0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11),
    "X": (0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11),
    "Y": (0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04),
    "Z": (0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F),
    "-": (0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00),
    ".": (0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C),
    " ": (0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00),
}

RGBA = tuple[int, int, int, int]


class Canvas:
    def __init__(self, width: int, height: int) -> None:
        self.width = width
        self.height = height
        self.buf = bytearray(width * height * 4)

    def blend_px(self, x: int, y: int, col: RGBA) -> None:
        if x < 0 or x >= self.width or y < 0 or y >= self.height:
            return
        sr, sg, sb, sa = col
        if sa <= 0:
            return
        idx = (y * self.width + x) * 4
        if sa >= 255 or self.buf[idx + 3] == 0:
            self.buf[idx] = sr
            self.buf[idx + 1] = sg
            self.buf[idx + 2] = sb
            self.buf[idx + 3] = sa
            return
        inv = 255 - sa
        self.buf[idx] = (sr * sa + self.buf[idx] * inv) // 255
        self.buf[idx + 1] = (sg * sa + self.buf[idx + 1] * inv) // 255
        self.buf[idx + 2] = (sb * sa + self.buf[idx + 2] * inv) // 255
        self.buf[idx + 3] = min(255, sa + (self.buf[idx + 3] * inv) // 255)

    def fill_rect(self, x: int, y: int, w: int, h: int, col: RGBA) -> None:
        x0 = max(0, x)
        y0 = max(0, y)
        x1 = min(self.width, x + w)
        y1 = min(self.height, y + h)
        for py in range(y0, y1):
            for px in range(x0, x1):
                self.blend_px(px, py, col)

    def fill_rounded_rect(self, x: int, y: int, w: int, h: int, radius: int, col: RGBA) -> None:
        r2 = radius * radius
        for py in range(y, y + h):
            for px in range(x, x + w):
                dx = 0
                dy = 0
                if px < x + radius:
                    dx = (x + radius) - px
                elif px >= x + w - radius:
                    dx = px - (x + w - radius - 1)
                if py < y + radius:
                    dy = (y + radius) - py
                elif py >= y + h - radius:
                    dy = py - (y + h - radius - 1)
                if dx * dx + dy * dy <= r2:
                    self.blend_px(px, py, col)

    def stroke_rect(self, x: int, y: int, w: int, h: int, thickness: int, col: RGBA) -> None:
        self.fill_rect(x, y, w, thickness, col)
        self.fill_rect(x, y + h - thickness, w, thickness, col)
        self.fill_rect(x, y, thickness, h, col)
        self.fill_rect(x + w - thickness, y, thickness, h, col)

    def draw_text(self, x: int, y: int, text: str, scale: int, col: RGBA, spacing: int = 1) -> None:
        cx = x
        step = (5 + spacing) * scale
        for ch in text.upper():
            rows = GLYPHS_5X7.get(ch, GLYPHS_5X7[" "])
            for ry, bits in enumerate(rows):
                for rx in range(5):
                    if (bits >> (4 - rx)) & 1:
                        self.fill_rect(cx + rx * scale, y + ry * scale, scale, scale, col)
            cx += step

    def text_width(self, text: str, scale: int, spacing: int = 1) -> int:
        if not text:
            return 0
        return (len(text) * (5 + spacing) - spacing) * scale


def encode_png_rgba(width: int, height: int, rgba: bytes | bytearray) -> bytes:
    """Encode an RGBA8888 buffer as a valid PNG image using Python stdlib only."""
    if len(rgba) != width * height * 4:
        raise ValueError("RGBA buffer size does not match width * height * 4")

    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    raw_rows = bytearray()
    stride = width * 4
    for y in range(height):
        raw_rows.append(0)  # Filter type 0 (None)
        start = y * stride
        raw_rows.extend(rgba[start : start + stride])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw_rows), level=9)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def render_icon_48x48() -> bytes:
    """Generate a clean-room 48x48 PocketXP Home Menu icon."""
    w, h = 48, 48
    c = Canvas(w, h)

    # Subtle vertical dark-slate gradient background.
    for y in range(h):
        t = y / (h - 1)
        r = int(14 + 12 * t)
        g = int(22 + 18 * t)
        b = int(38 + 28 * t)
        c.fill_rect(0, y, w, 1, (r, g, b, 255))

    # Rounded badge frame with cyan/emerald accent.
    c.fill_rounded_rect(3, 3, 42, 42, 7, (24, 38, 66, 255))
    c.stroke_rect(4, 4, 40, 40, 1, (56, 189, 248, 255))
    c.fill_rect(5, 5, 38, 3, (52, 211, 153, 255))

    # Stylized dual-screen geometric glyph.
    c.fill_rect(12, 11, 24, 9, (12, 20, 36, 255))
    c.stroke_rect(12, 11, 24, 9, 1, (56, 189, 248, 255))
    c.fill_rect(16, 22, 16, 6, (12, 20, 36, 255))
    c.stroke_rect(16, 22, 16, 6, 1, (52, 211, 153, 255))

    # Crisp "PXP" label at bottom of icon.
    label = "PXP"
    tw = c.text_width(label, scale=1, spacing=2)
    tx = (w - tw) // 2
    c.draw_text(tx + 1, 34, label, scale=1, col=(8, 12, 22, 200), spacing=2)
    c.draw_text(tx, 33, label, scale=1, col=(248, 250, 252, 255), spacing=2)

    return encode_png_rgba(w, h, c.buf)


def render_banner_256x128() -> bytes:
    """Generate a clean-room 256x128 PocketXP Home Menu banner image."""
    w, h = 256, 128
    c = Canvas(w, h)

    # Diagonal slate-to-indigo backdrop.
    for y in range(h):
        ty = y / (h - 1)
        for x in range(w):
            tx = x / (w - 1)
            r = int(12 + 10 * tx + 8 * ty)
            g = int(20 + 14 * tx + 14 * ty)
            b = int(38 + 26 * tx + 24 * ty)
            idx = (y * w + x) * 4
            c.buf[idx] = r
            c.buf[idx + 1] = g
            c.buf[idx + 2] = b
            c.buf[idx + 3] = 255

    # Subtle grid accents & framed card.
    for gx in range(16, w, 16):
        c.fill_rect(gx, 0, 1, h, (56, 189, 248, 18))
    for gy in range(16, h, 16):
        c.fill_rect(0, gy, w, 1, (56, 189, 248, 18))

    c.fill_rounded_rect(10, 10, w - 20, h - 20, 10, (18, 30, 54, 235))
    c.stroke_rect(10, 10, w - 20, h - 20, 2, (56, 189, 248, 255))
    c.fill_rect(14, 14, w - 28, 3, (52, 211, 153, 255))

    # Decorative pixel blocks flanking the header.
    c.fill_rect(22, 28, 10, 10, (56, 189, 248, 255))
    c.fill_rect(26, 32, 10, 10, (52, 211, 153, 220))
    c.fill_rect(w - 32, 28, 10, 10, (56, 189, 248, 255))
    c.fill_rect(w - 36, 32, 10, 10, (52, 211, 153, 220))

    # Main title: "POCKETXP" (scale 3 -> 8 chars * 18 - 3 = 141 px wide).
    title = "POCKETXP"
    title_w = c.text_width(title, scale=3, spacing=1)
    title_x = (w - title_w) // 2
    c.draw_text(title_x + 2, 34, title, scale=3, col=(8, 12, 24, 210), spacing=1)
    c.draw_text(title_x, 32, title, scale=3, col=(248, 250, 252, 255), spacing=1)

    # Accent divider.
    c.fill_rect(44, 62, w - 88, 2, (56, 189, 248, 210))

    # Subtitle: "OPEN-SOURCE RGSS1 RUNTIME"
    sub1 = "OPEN-SOURCE RGSS1 RUNTIME"
    sub1_w = c.text_width(sub1, scale=1, spacing=1)
    c.draw_text((w - sub1_w) // 2, 74, sub1, scale=1, col=(56, 189, 248, 255), spacing=1)

    sub2 = "CLEAN-ROOM MIT ENGINE"
    sub2_w = c.text_width(sub2, scale=1, spacing=1)
    c.draw_text((w - sub2_w) // 2, 92, sub2, scale=1, col=(52, 211, 153, 255), spacing=1)

    return encode_png_rgba(w, h, c.buf)


def render_banner_wav(out_path: Path) -> None:
    """Generate a gentle 1.2s 22050 Hz 16-bit mono PCM harmonic chime WAV."""
    sample_rate = 22050
    duration_sec = 1.20
    total_samples = int(sample_rate * duration_sec)

    # Clean-room ascending C-major-9 arpeggio (C5, E5, G5, D6).
    notes = (
        (0.00, 523.25, 0.34),
        (0.11, 659.25, 0.30),
        (0.22, 783.99, 0.28),
        (0.34, 1174.66, 0.24),
    )

    pcm = bytearray(total_samples * 2)
    two_pi = 2.0 * math.pi
    for i in range(total_samples):
        t = i / sample_rate
        acc = 0.0
        for onset, freq, amp in notes:
            dt = t - onset
            if dt < 0.0:
                continue
            attack = min(1.0, dt / 0.015)
            decay = math.exp(-dt * 4.5)
            env = attack * decay
            # Soft fundamental + gentle second harmonic for warm bell timbre.
            acc += amp * env * (0.80 * math.sin(two_pi * freq * dt) + 0.20 * math.sin(two_pi * 2.0 * freq * dt))

        # Smooth tail fade-out over the last 80 ms so there is zero click.
        tail = duration_sec - t
        if tail < 0.08:
            acc *= max(0.0, tail / 0.08)

        sample = max(-32767, min(32767, int(round(acc * 26000.0))))
        struct.pack_into("<h", pcm, i * 2, sample)

    with wave.open(str(out_path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(bytes(pcm))


def verify_png(path: Path, expected_w: int, expected_h: int) -> None:
    data = path.read_bytes()
    if len(data) < 33 or data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: invalid PNG signature")
    ihdr_len, ihdr_tag = struct.unpack(">I4s", data[8:16])
    if ihdr_len != 13 or ihdr_tag != b"IHDR":
        raise ValueError(f"{path}: missing IHDR chunk")
    w, h, bit_depth, color_type = struct.unpack(">IIBB", data[16:26])
    if (w, h, bit_depth, color_type) != (expected_w, expected_h, 8, 6):
        raise ValueError(
            f"{path}: expected {expected_w}x{expected_h} 8-bit RGBA PNG, "
            f"got {w}x{h} depth={bit_depth} color_type={color_type}"
        )


def verify_wav(path: Path) -> None:
    with wave.open(str(path), "rb") as wf:
        if wf.getnchannels() != 1 or wf.getsampwidth() != 2 or wf.getframerate() != 22050:
            raise ValueError(f"{path}: unexpected WAV format")
        frames = wf.getnframes()
        if frames < 11025 or frames > 66150:
            raise ValueError(f"{path}: unexpected WAV frame count {frames}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Generate clean-room procedural 3DS Home Menu assets (icon.png, banner.png, banner.wav)."
    )
    parser.add_argument("--out-dir", type=Path, required=True, help="Output directory for generated assets")
    parser.add_argument("--icon", type=Path, default=None, help="Override icon PNG path")
    parser.add_argument("--banner", type=Path, default=None, help="Override banner PNG path")
    parser.add_argument("--audio", type=Path, default=None, help="Override banner WAV path")
    parser.add_argument("--check", action="store_true", help="Verify generated PNG and WAV headers")
    args = parser.parse_args(argv)

    args.out_dir.mkdir(parents=True, exist_ok=True)
    icon_path = args.icon or (args.out_dir / "icon.png")
    banner_path = args.banner or (args.out_dir / "banner.png")
    audio_path = args.audio or (args.out_dir / "banner.wav")

    icon_path.parent.mkdir(parents=True, exist_ok=True)
    banner_path.parent.mkdir(parents=True, exist_ok=True)
    audio_path.parent.mkdir(parents=True, exist_ok=True)

    icon_path.write_bytes(render_icon_48x48())
    banner_path.write_bytes(render_banner_256x128())
    render_banner_wav(audio_path)

    if args.check:
        verify_png(icon_path, 48, 48)
        verify_png(banner_path, 256, 128)
        verify_wav(audio_path)

    print(
        f"Generated 3DS assets: icon={icon_path} ({icon_path.stat().st_size} B), "
        f"banner={banner_path} ({banner_path.stat().st_size} B), "
        f"audio={audio_path} ({audio_path.stat().st_size} B)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
