#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Clean-room Nintendo 3DS Home Menu Forwarder (.cia) Builder for PocketXP.

Uses only the Python 3 standard library (no Pillow or third-party packages):
  - Derives a deterministic, non-colliding homebrew TitleID (`0x000400000Fxxxx00`)
    and ProductCode (`CTR-P-PFxx`) from the game slug.
  - Auto-reads `Game.ini` (`Title=`) from loose project folders or `.pxp` v1 archives.
  - Auto-extracts or resizes a custom PNG icon (`48x48`) and banner (`256x128`)
    with pure-Python PNG decode/resize/encode, or generates clean-room procedural
    PocketXP artwork and a harmonic chime WAV.
  - Patches a prebuilt `pxp-forwarder.elf` (`PXPFWD01` config block) in a staging
    directory and invokes `bannertool` + `makerom` to emit `<slug>-forwarder.cia`.
  - Supports `--check-only` / `--dry-run` for headless CI validation without
    requiring `bannertool` or `makerom` on PATH.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import wave
import zlib

POCKETXP_MAIN_TITLE_ID = 0x000400000050C000
FORWARDER_MAGIC = b"PXPFWD01"
FORWARDER_STRUCT_FMT = "<8sIIQ512s128s"
FORWARDER_STRUCT_SIZE = struct.calcsize(FORWARDER_STRUCT_FMT)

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
    ":": (0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00),
    " ": (0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00),
}

ACCENT_PALETTES: tuple[tuple[tuple[int, int, int], tuple[int, int, int], tuple[int, int, int]], ...] = (
    ((24, 58, 92), (14, 24, 44), (56, 189, 248)),
    ((20, 74, 62), (13, 30, 34), (52, 211, 153)),
    ((76, 42, 98), (26, 18, 46), (192, 132, 252)),
    ((96, 58, 22), (38, 22, 16), (251, 191, 36)),
    ((92, 34, 54), (34, 16, 28), (251, 113, 133)),
    ((36, 54, 102), (16, 22, 46), (96, 165, 250)),
)


@dataclass(frozen=True)
class ForwarderMetadata:
    slug: str
    title: str
    publisher: str
    sd_game_path: str
    unique_id: int        # 20-bit RSF UniqueId (0xF0001..0xFFFFE)
    title_id: int         # Full 64-bit CTR TitleID (0x000400000Fxxxx00)
    product_code: str     # CTR-P-PFxx


def fnv1a_64(data: bytes) -> int:
    h = 14695981039346656037
    for b in data:
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def sanitize_slug(raw_path: str) -> str:
    base = raw_path.replace("\\", "/").rstrip("/")
    if "/" in base:
        base = base.rsplit("/", 1)[1]
    lower = base.lower()
    for ext in (".pxp", ".rgssad", ".rgss2a", ".rgss3a"):
        if lower.endswith(ext):
            base = base[: -len(ext)]
            break
    out: list[str] = []
    last_us = False
    for ch in base:
        if ch.isalnum():
            out.append(ch.lower())
            last_us = False
        elif ch in ("-", "_"):
            if out and not last_us:
                out.append(ch)
                last_us = ch == "_"
        elif out and not last_us:
            out.append("_")
            last_us = True
        if len(out) >= 40:
            break
    slug = "".join(out).strip("_-")
    return slug or "default"


def derive_forwarder_ids(slug: str) -> tuple[int, int, str]:
    """Return deterministic (unique_id, title_id, product_code) in 0x000400000Fxxxx00."""
    h = fnv1a_64(slug.encode("utf-8"))
    # Map into 0x0001..0xFFFE so UniqueId stays strictly inside 0xF0001..0xFFFFE.
    low16 = (h % 0xFFFE) + 1
    unique_id = 0xF0000 | low16
    title_id = (0x00040000 << 32) | (unique_id << 8)
    alpha = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    c1 = alpha[(low16 // 36) % 36]
    c2 = alpha[low16 % 36]
    product_code = f"CTR-P-PF{c1}{c2}"
    return unique_id, title_id, product_code


def default_sd_game_path(game_path: str) -> str:
    norm = game_path.replace("\\", "/").strip()
    if norm.lower().startswith("sdmc:/"):
        return "sdmc:/" + norm[6:]
    name = Path(norm).name or "boot.pxp"
    return f"sdmc:/3ds/pocketxp/games/{name}"


def parse_game_ini_title(raw_bytes: bytes) -> str:
    text = raw_bytes.decode("utf-8", errors="replace")
    if text.startswith("\ufeff"):
        text = text[1:]
    in_game = True
    saw_sec = False
    fallback = ""
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line[0] in (";", "#"):
            continue
        if line.startswith("[") and line.endswith("]"):
            saw_sec = True
            in_game = line[1:-1].strip().lower() == "game"
            continue
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        if k.strip().lower() != "title":
            continue
        val = v.strip()
        if len(val) >= 2 and val[0] == val[-1] and val[0] in ('"', "'"):
            val = val[1:-1].strip()
        if not val:
            continue
        if in_game:
            return val
        if not saw_sec and not fallback:
            fallback = val
    return fallback


def try_extract_game_ini_title(local_path: Path) -> str:
    if local_path.is_dir():
        for name in ("Game.ini", "game.ini", "GAME.INI"):
            cand = local_path / name
            if cand.is_file():
                try:
                    return parse_game_ini_title(cand.read_bytes())
                except OSError:
                    return ""
        return ""
    if local_path.is_file() and local_path.suffix.lower() == ".pxp":
        # Lightweight .pxp v1 TOC scan for raw uncompressed Game.ini.
        try:
            with local_path.open("rb") as f:
                hdr = f.read(64)
                if len(hdr) < 64 or hdr[:4] != b"PXP1":
                    return ""
                entry_count = struct.unpack_from("<I", hdr, 12)[0]
                index_off, str_off, str_sz = struct.unpack_from("<QQQ", hdr, 16)
                if entry_count == 0 or str_sz > 16 * 1024 * 1024:
                    return ""
                f.seek(str_off)
                strings = f.read(str_sz)
                f.seek(index_off)
                idx_bytes = f.read(entry_count * 32)
                for i in range(entry_count):
                    off = i * 32
                    if off + 32 > len(idx_bytes):
                        break
                    _h, data_off, stored_sz, uncomp_sz, name_off, _atype, comp, _flags = (
                        struct.unpack_from("<QQIIIBBH", idx_bytes, off)
                    )
                    if name_off >= len(strings):
                        continue
                    end_nul = strings.find(b"\x00", name_off)
                    if end_nul < 0:
                        continue
                    lpath = strings[name_off:end_nul].decode("utf-8", errors="ignore").lower()
                    if lpath == "game.ini" and comp == 0 and 0 < stored_sz <= 65536:
                        f.seek(data_off)
                        return parse_game_ini_title(f.read(stored_sz))
        except OSError:
            return ""
    return ""


def _paeth_predictor(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def decode_png_rgba(png_bytes: bytes) -> tuple[int, int, bytearray]:
    """Pure-Python stdlib PNG decoder (8-bit RGB, RGBA, Gray, Gray+Alpha, Indexed)."""
    if len(png_bytes) < 33 or png_bytes[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("Not a valid PNG signature")
    pos = 8
    width = height = bit_depth = color_type = interlace = 0
    palette: list[tuple[int, int, int, int]] = []
    trns: bytes = b""
    idat_parts: list[bytes] = []

    while pos + 12 <= len(png_bytes):
        length = struct.unpack_from(">I", png_bytes, pos)[0]
        ctype = png_bytes[pos + 4 : pos + 8]
        cdata = png_bytes[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, _comp, _filt, interlace = struct.unpack(
                ">IIBBBBB", cdata[:13]
            )
        elif ctype == b"PLTE":
            palette = [
                (cdata[i], cdata[i + 1], cdata[i + 2], 255)
                for i in range(0, len(cdata) - 2, 3)
            ]
        elif ctype == b"tRNS":
            trns = cdata
        elif ctype == b"IDAT":
            idat_parts.append(cdata)
        elif ctype == b"IEND":
            break

    if width <= 0 or height <= 0 or width > 4096 or height > 4096:
        raise ValueError(f"Unsupported PNG dimensions: {width}x{height}")
    if bit_depth != 8 or interlace != 0:
        raise ValueError(f"Unsupported PNG format (bit_depth={bit_depth}, interlace={interlace})")

    channels_map = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
    if color_type not in channels_map:
        raise ValueError(f"Unsupported PNG color_type={color_type}")
    bpp = channels_map[color_type]

    if color_type == 3 and trns:
        for i, alpha in enumerate(trns):
            if i < len(palette):
                r, g, b, _ = palette[i]
                palette[i] = (r, g, b, alpha)

    raw = zlib.decompress(b"".join(idat_parts))
    stride = width * bpp
    expected = height * (1 + stride)
    if len(raw) < expected:
        raise ValueError("Truncated PNG IDAT payload")

    recon = bytearray(height * stride)
    for y in range(height):
        filt = raw[y * (1 + stride)]
        src_off = y * (1 + stride) + 1
        dst_off = y * stride
        for x in range(stride):
            val = raw[src_off + x]
            a = recon[dst_off + x - bpp] if x >= bpp else 0
            b = recon[dst_off - stride + x] if y > 0 else 0
            c = recon[dst_off - stride + x - bpp] if (y > 0 and x >= bpp) else 0
            if filt == 0:
                rval = val
            elif filt == 1:
                rval = (val + a) & 0xFF
            elif filt == 2:
                rval = (val + b) & 0xFF
            elif filt == 3:
                rval = (val + ((a + b) >> 1)) & 0xFF
            elif filt == 4:
                rval = (val + _paeth_predictor(a, b, c)) & 0xFF
            else:
                raise ValueError(f"Invalid PNG filter {filt}")
            recon[dst_off + x] = rval

    rgba = bytearray(width * height * 4)
    if color_type == 6:
        rgba[:] = recon
    elif color_type == 2:
        for i in range(width * height):
            rgba[i * 4 + 0] = recon[i * 3 + 0]
            rgba[i * 4 + 1] = recon[i * 3 + 1]
            rgba[i * 4 + 2] = recon[i * 3 + 2]
            rgba[i * 4 + 3] = 255
    elif color_type == 0:
        for i in range(width * height):
            v = recon[i]
            rgba[i * 4 + 0] = v
            rgba[i * 4 + 1] = v
            rgba[i * 4 + 2] = v
            rgba[i * 4 + 3] = 255
    elif color_type == 4:
        for i in range(width * height):
            v = recon[i * 2]
            a = recon[i * 2 + 1]
            rgba[i * 4 + 0] = v
            rgba[i * 4 + 1] = v
            rgba[i * 4 + 2] = v
            rgba[i * 4 + 3] = a
    elif color_type == 3:
        for i in range(width * height):
            idx = recon[i]
            r, g, b, a = palette[idx] if idx < len(palette) else (0, 0, 0, 255)
            rgba[i * 4 + 0] = r
            rgba[i * 4 + 1] = g
            rgba[i * 4 + 2] = b
            rgba[i * 4 + 3] = a

    return width, height, rgba


def encode_png_rgba(width: int, height: int, rgba: bytes | bytearray) -> bytes:
    def chunk(ctype: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(ctype + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)

    raw = bytearray()
    row_bytes = width * 4
    for y in range(height):
        raw.append(0)
        start = y * row_bytes
        raw.extend(rgba[start : start + row_bytes])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw), level=6)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def resize_rgba_fit(
    src_rgba: bytes | bytearray,
    src_w: int,
    src_h: int,
    dst_w: int,
    dst_h: int,
    bg_rgb: tuple[int, int, int] = (14, 21, 37),
) -> bytearray:
    out = bytearray(dst_w * dst_h * 4)
    for i in range(dst_w * dst_h):
        out[i * 4 + 0] = bg_rgb[0]
        out[i * 4 + 1] = bg_rgb[1]
        out[i * 4 + 2] = bg_rgb[2]
        out[i * 4 + 3] = 255

    scale = min(dst_w / src_w, dst_h / src_h)
    fit_w = max(1, min(dst_w, round(src_w * scale)))
    fit_h = max(1, min(dst_h, round(src_h * scale)))
    ox = (dst_w - fit_w) // 2
    oy = (dst_h - fit_h) // 2

    for dy in range(fit_h):
        sy0 = (dy * src_h) // fit_h
        sy1 = max(sy0 + 1, min(src_h, ((dy + 1) * src_h) // fit_h))
        step_y = max(1, (sy1 - sy0) // 4)
        for dx in range(fit_w):
            sx0 = (dx * src_w) // fit_w
            sx1 = max(sx0 + 1, min(src_w, ((dx + 1) * src_w) // fit_w))
            step_x = max(1, (sx1 - sx0) // 4)
            sr = sg = sb = sa = cnt = 0
            for sy in range(sy0, sy1, step_y):
                row_off = sy * src_w * 4
                for sx in range(sx0, sx1, step_x):
                    off = row_off + sx * 4
                    sr += src_rgba[off]
                    sg += src_rgba[off + 1]
                    sb += src_rgba[off + 2]
                    sa += src_rgba[off + 3]
                    cnt += 1
            if cnt == 0:
                continue
            r, g, b, a = sr // cnt, sg // cnt, sb // cnt, sa // cnt
            doff = ((oy + dy) * dst_w + (ox + dx)) * 4
            inv = 255 - a
            out[doff + 0] = (r * a + bg_rgb[0] * inv) // 255
            out[doff + 1] = (g * a + bg_rgb[1] * inv) // 255
            out[doff + 2] = (b * a + bg_rgb[2] * inv) // 255
            out[doff + 3] = 255
    return out


def _draw_text_5x7(
    buf: bytearray, w: int, h: int, x: int, y: int, text: str, scale: int, col: tuple[int, int, int]
) -> None:
    cx = x
    for ch in text.upper():
        rows = GLYPHS_5X7.get(ch, GLYPHS_5X7[" "])
        for ry, bits in enumerate(rows):
            for rx in range(5):
                if (bits >> (4 - rx)) & 1:
                    for sy in range(scale):
                        py = y + ry * scale + sy
                        if py < 0 or py >= h:
                            continue
                        for sx in range(scale):
                            px = cx + rx * scale + sx
                            if 0 <= px < w:
                                off = (py * w + px) * 4
                                buf[off + 0] = col[0]
                                buf[off + 1] = col[1]
                                buf[off + 2] = col[2]
                                buf[off + 3] = 255
        cx += 6 * scale


def render_procedural_png(width: int, height: int, title: str, slug: str, subtitle: str = "") -> bytes:
    top_rgb, bot_rgb, acc_rgb = ACCENT_PALETTES[fnv1a_64(slug.encode("utf-8")) % len(ACCENT_PALETTES)]
    buf = bytearray(width * height * 4)
    for y in range(height):
        ty = y / max(1, height - 1)
        for x in range(width):
            border = x < 2 or y < 2 or x >= width - 2 or y >= height - 2
            off = (y * width + x) * 4
            if border:
                buf[off : off + 4] = bytes((*acc_rgb, 255))
            else:
                r = int(top_rgb[0] * (1.0 - ty) + bot_rgb[0] * ty)
                g = int(top_rgb[1] * (1.0 - ty) + bot_rgb[1] * ty)
                b = int(top_rgb[2] * (1.0 - ty) + bot_rgb[2] * ty)
                buf[off : off + 4] = bytes((r, g, b, 255))

    if width <= 64:
        # 48x48 SMDH icon: 2-letter initials centered.
        words = [w for w in "".join(c if c.isalnum() else " " for c in title).split() if w]
        if len(words) >= 2:
            initials = (words[0][0] + words[1][0]).upper()
        elif words:
            initials = words[0][:2].upper()
        else:
            initials = "PX"
        scale = 2
        tw = len(initials) * 6 * scale - scale
        _draw_text_5x7(buf, width, height, (width - tw) // 2, (height - 7 * scale) // 2, initials,
                       scale, (248, 250, 252))
    else:
        # 256x128 Home Menu banner: title + subtitle + PocketXP accent bar.
        disp = title.strip()[:18] or slug[:18]
        scale = 2 if len(disp) <= 18 else 1
        tw = len(disp) * 6 * scale - scale
        _draw_text_5x7(buf, width, height, max(8, (width - tw) // 2), 40, disp, scale, (248, 250, 252))
        sub = (subtitle or "POCKETXP 3DS FORWARDER")[:34]
        stw = len(sub) * 6 - 1
        _draw_text_5x7(buf, width, height, max(8, (width - stw) // 2), 78, sub, 1, acc_rgb)

    return encode_png_rgba(width, height, buf)


def generate_chime_wav(out_path: Path) -> None:
    sample_rate = 22050
    duration = 0.85
    n_samples = int(sample_rate * duration)
    freqs = (523.25, 659.25, 783.99)  # Clean C-E-G triad
    samples = bytearray()
    for i in range(n_samples):
        t = i / sample_rate
        env = min(1.0, t / 0.02) * math.exp(-t * 3.8)
        v = 0.0
        for idx, f in enumerate(freqs):
            if t >= idx * 0.06:
                v += math.sin(2.0 * math.pi * f * (t - idx * 0.06))
        s16 = max(-32767, min(32767, int((v / len(freqs)) * env * 22000.0)))
        samples.extend(struct.pack("<h", s16))
    with wave.open(str(out_path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(bytes(samples))


def find_game_png_candidate(local_path: Path) -> Path | None:
    if not local_path.is_dir():
        return None
    for rel in ("icon.png", "Icon.png", "Graphics/Icon.png", "Graphics/Icons/icon.png"):
        cand = local_path / rel
        if cand.is_file():
            return cand
    titles_dir = local_path / "Graphics" / "Titles"
    if titles_dir.is_dir():
        for child in sorted(titles_dir.iterdir()):
            if child.is_file() and child.suffix.lower() == ".png":
                return child
    return None


def generate_forwarder_rsf(meta: ForwarderMetadata) -> str:
    safe_title = meta.title.replace('"', "'")[:64]
    return f"""# SPDX-License-Identifier: MIT
# Generated clean-room PocketXP 3DS Home Menu Forwarder RSF (makerom v0.19.0).

BasicInfo:
  Title                   : "{safe_title}"
  CompanyCode             : "00"
  ProductCode             : "{meta.product_code}"
  ContentType             : Application
  Logo                    : Homebrew

TitleInfo:
  Platform                : CTR
  Category                : Application
  UniqueId                : 0x{meta.unique_id:05X}
  Version                 : 1

CardInfo:
  MediaSize               : 128MB
  MediaType               : Card1
  CardDevice              : NorFlash

Option:
  UseOnSD                 : true
  FreeProductCode         : true
  MediaFootPadding        : false
  EnableCrypt             : false
  EnableCompress          : true

AccessControlInfo:
  CoreVersion             : 2
  DescVersion             : 2
  MemoryType              : Application
  SystemMode              : 64MB
  SystemModeExt           : 124MB
  CpuSpeed                : 804MHz
  EnableL2Cache           : true
  IdealProcessor          : 0
  AffinityMask            : 1
  Priority                : 16
  MaxCpu                  : 0x9E
  HandleTableSize         : 0x200
  ResourceLimitCategory   : Application
  ReleaseKernelMajor      : "02"
  ReleaseKernelMinor      : "33"

  FileSystemAccess:
    - DirectSdmc

  ServiceAccessControl:
    - apt:U
    - cfg:u
    - fs:USER
    - gsp::Gpu
    - hid:USER

  SystemCallAccess:
    ControlMemory: 1
    QueryMemory: 2
    ExitProcess: 3
    CreateThread: 8
    ExitThread: 9
    SleepThread: 10
    GetThreadPriority: 11
    SetThreadPriority: 12
    GetCurrentProcessorNumber: 17
    CreateMutex: 19
    ReleaseMutex: 20
    CreateSemaphore: 21
    ReleaseSemaphore: 22
    CreateEvent: 23
    SignalEvent: 24
    ClearEvent: 25
    CreateTimer: 26
    SetTimer: 27
    CancelTimer: 28
    ClearTimer: 29
    CreateMemoryBlock: 30
    MapMemoryBlock: 31
    UnmapMemoryBlock: 32
    CreateAddressArbiter: 33
    ArbitrateAddress: 34
    CloseHandle: 35
    WaitSynchronization1: 36
    WaitSynchronizationN: 37
    DuplicateHandle: 39
    GetSystemTick: 40
    GetHandleInfo: 41
    GetSystemInfo: 42
    GetProcessInfo: 43
    GetThreadInfo: 44
    ConnectToPort: 45
    SendSyncRequest1: 46
    SendSyncRequest2: 47
    SendSyncRequest3: 48
    SendSyncRequest4: 49
    SendSyncRequest: 50
    GetProcessId: 53
    GetThreadId: 55
    GetResourceLimit: 56
    GetResourceLimitLimitValues: 57
    GetResourceLimitCurrentValues: 58
    Break: 60
    OutputDebugString: 61

SystemControlInfo:
  SaveDataSize            : 0KB
  RemasterVersion         : 0
  StackSize               : 0x00040000
  JumpId                  : 0x{meta.title_id:016X}L
"""


def patch_forwarder_elf(
    stub_elf_path: Path,
    out_elf_path: Path,
    sd_game_path: str,
    display_title: str,
    target_title_id: int = POCKETXP_MAIN_TITLE_ID,
) -> None:
    """Stamp sd_game_path and display_title into the PXPFWD01 config block of a prebuilt ELF."""
    raw = bytearray(stub_elf_path.read_bytes())
    offset = raw.find(FORWARDER_MAGIC)
    if offset < 0 or offset + FORWARDER_STRUCT_SIZE > len(raw):
        raise ValueError(
            f"Forwarder ELF does not contain a valid {FORWARDER_MAGIC.decode()} config block: {stub_elf_path}"
        )
    path_bytes = sd_game_path.encode("utf-8")
    title_bytes = display_title.encode("utf-8")
    if len(path_bytes) >= 512:
        raise ValueError("Target SD game path exceeds 511 UTF-8 bytes")
    if len(title_bytes) >= 128:
        title_bytes = title_bytes[:127]

    packed = struct.pack(
        FORWARDER_STRUCT_FMT,
        FORWARDER_MAGIC,
        1,
        0,
        target_title_id,
        path_bytes,
        title_bytes,
    )
    raw[offset : offset + FORWARDER_STRUCT_SIZE] = packed
    out_elf_path.parent.mkdir(parents=True, exist_ok=True)
    out_elf_path.write_bytes(raw)


def prepare_icon_and_banner(
    staging_dir: Path,
    meta: ForwarderMetadata,
    icon_src: Path | None,
    banner_src: Path | None,
    audio_src: Path | None,
    local_game: Path | None,
) -> tuple[Path, Path, Path]:
    auto_png = find_game_png_candidate(local_game) if local_game else None

    icon_out = staging_dir / "icon.png"
    chosen_icon = icon_src or auto_png
    if chosen_icon is not None and chosen_icon.is_file():
        sw, sh, srgba = decode_png_rgba(chosen_icon.read_bytes())
        icon_out.write_bytes(encode_png_rgba(48, 48, resize_rgba_fit(srgba, sw, sh, 48, 48)))
    else:
        icon_out.write_bytes(render_procedural_png(48, 48, meta.title, meta.slug))

    banner_out = staging_dir / "banner.png"
    chosen_banner = banner_src or auto_png
    if chosen_banner is not None and chosen_banner.is_file():
        sw, sh, srgba = decode_png_rgba(chosen_banner.read_bytes())
        banner_out.write_bytes(encode_png_rgba(256, 128, resize_rgba_fit(srgba, sw, sh, 256, 128)))
    else:
        banner_out.write_bytes(render_procedural_png(256, 128, meta.title, meta.slug))

    audio_out = staging_dir / "banner.wav"
    if audio_src is not None and audio_src.is_file():
        shutil.copy2(audio_src, audio_out)
    else:
        generate_chime_wav(audio_out)

    return icon_out, banner_out, audio_out


def build_forwarder_cia(
    game_path: str,
    out_cia: Path,
    *,
    sd_path: str = "",
    title: str = "",
    publisher: str = "PocketXP Forwarder",
    icon_path: Path | None = None,
    banner_path: Path | None = None,
    audio_path: Path | None = None,
    stub_elf_path: Path | None = None,
    dry_run: bool = False,
) -> ForwarderMetadata:
    local_candidate = Path(game_path)
    resolved_sd = sd_path.strip() or default_sd_game_path(game_path)
    if not resolved_sd.lower().startswith("sdmc:/"):
        raise ValueError(f"SD target path must start with sdmc:/ (got: {resolved_sd})")

    slug = sanitize_slug(resolved_sd)
    resolved_title = title.strip()
    if not resolved_title and local_candidate.exists():
        resolved_title = try_extract_game_ini_title(local_candidate)
    if not resolved_title:
        resolved_title = slug.replace("_", " ").replace("-", " ").title() or "PocketXP Game"

    unique_id, title_id, product_code = derive_forwarder_ids(slug)
    meta = ForwarderMetadata(
        slug=slug,
        title=resolved_title,
        publisher=publisher.strip() or "PocketXP Forwarder",
        sd_game_path=resolved_sd,
        unique_id=unique_id,
        title_id=title_id,
        product_code=product_code,
    )

    with tempfile.TemporaryDirectory(prefix="pocketxp_fwd_") as tmp:
        staging = Path(tmp)
        icon_out, banner_out, audio_out = prepare_icon_and_banner(
            staging,
            meta,
            icon_path,
            banner_path,
            audio_path,
            local_candidate if local_candidate.exists() else None,
        )
        rsf_path = staging / f"{slug}.rsf"
        rsf_path.write_text(generate_forwarder_rsf(meta), encoding="utf-8", newline="\n")

        # Validate generated icon (48x48) & banner (256x128) dimensions.
        iw, ih, _ = decode_png_rgba(icon_out.read_bytes())
        bw, bh, _ = decode_png_rgba(banner_out.read_bytes())
        if (iw, ih) != (48, 48) or (bw, bh) != (256, 128):
            raise RuntimeError(f"Unexpected asset dimensions icon={iw}x{ih} banner={bw}x{bh}")

        if dry_run:
            if stub_elf_path is not None and stub_elf_path.is_file():
                patch_forwarder_elf(stub_elf_path, staging / "patched.elf", meta.sd_game_path, meta.title)
            print(
                f"[dry-run] Forwarder validated: title={meta.title!r} slug={meta.slug} "
                f"title_id=0x{meta.title_id:016X} unique_id=0x{meta.unique_id:05X} "
                f"product={meta.product_code} sd_path={meta.sd_game_path} out={out_cia}"
            )
            return meta

        makerom = shutil.which("makerom")
        bannertool = shutil.which("bannertool")
        missing = []
        if not bannertool:
            missing.append("bannertool")
        if not makerom:
            missing.append("makerom")
        if stub_elf_path is None or not stub_elf_path.is_file():
            missing.append("pxp-forwarder.elf (build with 3DS CMake target `pxp-forwarder`)")
        if missing:
            raise FileNotFoundError(
                "Missing required 3DS forwarder packaging tool(s): " + ", ".join(missing)
            )

        patched_elf = staging / f"{slug}-forwarder.elf"
        patch_forwarder_elf(stub_elf_path, patched_elf, meta.sd_game_path, meta.title)

        smdh_out = staging / f"{slug}.smdh"
        bnr_out = staging / f"{slug}.bnr"

        subprocess.run(
            [
                bannertool,
                "makesmdh",
                "-s",
                meta.title[:64],
                "-l",
                f"{meta.title[:96]} (PocketXP)",
                "-p",
                meta.publisher[:64],
                "-i",
                str(icon_out),
                "-o",
                str(smdh_out),
            ],
            check=True,
        )
        subprocess.run(
            [bannertool, "makebanner", "-i", str(banner_out), "-a", str(audio_out), "-o", str(bnr_out)],
            check=True,
        )
        out_cia.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(
            [
                makerom,
                "-f",
                "cia",
                "-o",
                str(out_cia),
                "-rsf",
                str(rsf_path),
                "-elf",
                str(patched_elf),
                "-exefslogo",
                "-icon",
                str(smdh_out),
                "-banner",
                str(bnr_out),
            ],
            check=True,
        )
        print(
            f"Built 3DS Home Menu forwarder: {out_cia} "
            f"(TitleID=0x{meta.title_id:016X}, target={meta.sd_game_path})"
        )
    return meta


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build a clean-room Nintendo 3DS Home Menu forwarder (.cia) for a PocketXP game."
    )
    parser.add_argument(
        "--game-path",
        required=True,
        help="Local .pxp / project folder path OR sdmc:/3ds/pocketxp/games/<name>.pxp path",
    )
    parser.add_argument(
        "--sd-path",
        default="",
        help="Explicit 3DS SD target path (default: sdmc:/3ds/pocketxp/games/<basename>)",
    )
    parser.add_argument("--title", default="", help="Display title (auto-detected from Game.ini if omitted)")
    parser.add_argument("--publisher", default="PocketXP Forwarder", help="SMDH publisher string")
    parser.add_argument("--icon", default="", help="Optional custom icon PNG (auto-resized to 48x48)")
    parser.add_argument("--banner", default="", help="Optional custom banner PNG (auto-resized to 256x128)")
    parser.add_argument("--audio", default="", help="Optional custom banner WAV audio")
    parser.add_argument("--stub-elf", default="", help="Path to prebuilt pxp-forwarder.elf stub")
    parser.add_argument("--out", default="", help="Output .cia path (default: <slug>-forwarder.cia)")
    parser.add_argument(
        "--dry-run",
        "--check-only",
        dest="dry_run",
        action="store_true",
        help="Validate IDs, RSF, PNG resizing, chime WAV, and optional ELF patching without running makerom",
    )
    args = parser.parse_args(argv)

    slug = sanitize_slug(args.sd_path or args.game_path)
    out_path = Path(args.out) if args.out else Path(f"{slug}-forwarder.cia")
    try:
        build_forwarder_cia(
            game_path=args.game_path,
            out_cia=out_path,
            sd_path=args.sd_path,
            title=args.title,
            publisher=args.publisher,
            icon_path=Path(args.icon) if args.icon else None,
            banner_path=Path(args.banner) if args.banner else None,
            audio_path=Path(args.audio) if args.audio else None,
            stub_elf_path=Path(args.stub_elf) if args.stub_elf else None,
            dry_run=args.dry_run,
        )
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
