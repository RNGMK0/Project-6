#!/usr/bin/env python3
"""Pure-Python visual correctness and frame-state analyzer for Project 6.

Supports 24-bit/32-bit uncompressed BMP and 8-bit RGB/RGBA PNG screenshots without
third-party dependencies (Pillow/numpy not required).
"""

from __future__ import annotations

import json
import math
import struct
import sys
import zlib
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Dict, List, Optional, Tuple


@dataclass
class FrameMetrics:
    path: str
    width: int
    height: int
    mean_luma: float
    p05_luma: float
    p50_luma: float
    p95_luma: float
    pct_near_black: float
    pct_near_white: float
    spatial_edge_energy: float
    color_spread_mean: float
    dhash_hex: str
    frame_diff_l1: Optional[float] = None
    dhash_hamming: Optional[int] = None


@dataclass
class FrameVerdict:
    state: str
    reason: str
    is_blank: bool
    is_frozen: bool
    is_visible_world: bool


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def load_image_rgb(path: Path, max_dim: int = 320) -> Tuple[int, int, bytearray]:
    """Load BMP or PNG into downsampled RGB bytes (row-major, 3 bytes/pixel)."""
    data = path.read_bytes()
    if data[:2] == b"BM":
        return _decode_bmp_rgb(data, max_dim)
    if data[:8] == b"\x89PNG\r\n\x1a\n":
        return _decode_png_rgb(data, max_dim)
    raise ValueError(f"Unsupported image format: {path}")


def _decode_bmp_rgb(data: bytes, max_dim: int) -> Tuple[int, int, bytearray]:
    pixel_offset = struct.unpack_from("<I", data, 10)[0]
    width, raw_height = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    compression = struct.unpack_from("<I", data, 30)[0]
    if compression != 0 or bpp not in (24, 32):
        raise ValueError(f"Unsupported BMP format: bpp={bpp}, compression={compression}")
    top_down = raw_height < 0
    height = abs(raw_height)
    bytes_per_px = bpp // 8
    row_stride = ((width * bytes_per_px + 3) // 4) * 4

    step = max(1, max(width, height) // max_dim)
    out_w = (width + step - 1) // step
    out_h = (height + step - 1) // step
    out = bytearray(out_w * out_h * 3)
    dst = 0
    for oy in range(out_h):
        sy = oy * step
        src_row = sy if top_down else (height - 1 - sy)
        row_base = pixel_offset + src_row * row_stride
        for ox in range(out_w):
            px = row_base + (ox * step) * bytes_per_px
            b = data[px]
            g = data[px + 1]
            r = data[px + 2]
            out[dst] = r
            out[dst + 1] = g
            out[dst + 2] = b
            dst += 3
    return out_w, out_h, out


def _decode_png_rgb(data: bytes, max_dim: int) -> Tuple[int, int, bytearray]:
    pos = 8
    width = height = bit_depth = color_type = 0
    idat = bytearray()
    while pos + 8 <= len(data):
        length, ctype = struct.unpack_from(">I4s", data, pos)
        chunk = data[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, _, _, interlace = struct.unpack(">IIBBBBB", chunk)
            if bit_depth != 8 or color_type not in (2, 6) or interlace != 0:
                raise ValueError(f"Unsupported PNG: depth={bit_depth}, type={color_type}, interlace={interlace}")
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
    bpp = 3 if color_type == 2 else 4
    raw = zlib.decompress(bytes(idat))
    stride = width * bpp
    recon = bytearray(height * stride)
    src = 0
    for y in range(height):
        flt = raw[src]
        src += 1
        row_off = y * stride
        prev_off = (y - 1) * stride
        for x in range(stride):
            val = raw[src + x]
            a = recon[row_off + x - bpp] if x >= bpp else 0
            b = recon[prev_off + x] if y > 0 else 0
            c = recon[prev_off + x - bpp] if (x >= bpp and y > 0) else 0
            if flt == 0:
                recon[row_off + x] = val
            elif flt == 1:
                recon[row_off + x] = (val + a) & 0xFF
            elif flt == 2:
                recon[row_off + x] = (val + b) & 0xFF
            elif flt == 3:
                recon[row_off + x] = (val + ((a + b) >> 1)) & 0xFF
            elif flt == 4:
                recon[row_off + x] = (val + _paeth(a, b, c)) & 0xFF
            else:
                raise ValueError(f"Invalid PNG filter {flt}")
        src += stride

    step = max(1, max(width, height) // max_dim)
    out_w = (width + step - 1) // step
    out_h = (height + step - 1) // step
    out = bytearray(out_w * out_h * 3)
    dst = 0
    for oy in range(out_h):
        row_off = (oy * step) * stride
        for ox in range(out_w):
            px = row_off + (ox * step) * bpp
            out[dst] = recon[px]
            out[dst + 1] = recon[px + 1]
            out[dst + 2] = recon[px + 2]
            dst += 3
    return out_w, out_h, out


def _compute_dhash(w: int, h: int, luma: List[float]) -> str:
    # 9x8 grid -> 64 horizontal gradient bits
    gw, gh = 9, 8
    grid = []
    for gy in range(gh):
        sy = min(h - 1, int((gy + 0.5) * h / gh))
        row = []
        for gx in range(gw):
            sx = min(w - 1, int((gx + 0.5) * w / gw))
            row.append(luma[sy * w + sx])
        grid.append(row)
    bits = 0
    for gy in range(gh):
        for gx in range(gw - 1):
            bits = (bits << 1) | (1 if grid[gy][gx] > grid[gy][gx + 1] else 0)
    return f"{bits:016x}"


def analyze_rgb(
    w: int,
    h: int,
    rgb: bytearray,
    path_label: str = "",
    prev_rgb: Optional[Tuple[int, int, bytearray]] = None,
    prev_dhash: Optional[str] = None,
) -> FrameMetrics:
    n = w * h
    if n == 0:
        raise ValueError("Empty image")
    luma: List[float] = [0.0] * n
    hist = [0] * 256
    near_black = 0
    near_white = 0
    luma_sum = 0.0
    spread_sum = 0.0

    for i in range(n):
        r = rgb[3 * i]
        g = rgb[3 * i + 1]
        b = rgb[3 * i + 2]
        y = 0.2126 * r + 0.7152 * g + 0.0722 * b
        luma[i] = y
        luma_sum += y
        yi = min(255, max(0, int(y)))
        hist[yi] += 1
        if yi < 8:
            near_black += 1
        if yi > 248:
            near_white += 1
        spread_sum += max(r, g, b) - min(r, g, b)

    def percentile(p: float) -> float:
        target = n * p
        acc = 0
        for val, cnt in enumerate(hist):
            acc += cnt
            if acc >= target:
                return float(val)
        return 255.0

    edge_sum = 0.0
    edge_cnt = 0
    for y in range(h - 1):
        row = y * w
        nxt = (y + 1) * w
        for x in range(w - 1):
            c = luma[row + x]
            edge_sum += abs(c - luma[row + x + 1]) + abs(c - luma[nxt + x])
            edge_cnt += 2
    edge_energy = (edge_sum / edge_cnt) if edge_cnt > 0 else 0.0
    dhash = _compute_dhash(w, h, luma)

    diff_l1: Optional[float] = None
    if prev_rgb is not None and prev_rgb[0] == w and prev_rgb[1] == h:
        prgb = prev_rgb[2]
        total_diff = 0
        for i in range(len(rgb)):
            total_diff += abs(rgb[i] - prgb[i])
        diff_l1 = total_diff / len(rgb)

    hamming: Optional[int] = None
    if prev_dhash is not None:
        hamming = bin(int(dhash, 16) ^ int(prev_dhash, 16)).count("1")

    return FrameMetrics(
        path=path_label,
        width=w,
        height=h,
        mean_luma=round(luma_sum / n, 3),
        p05_luma=round(percentile(0.05), 2),
        p50_luma=round(percentile(0.50), 2),
        p95_luma=round(percentile(0.95), 2),
        pct_near_black=round(100.0 * near_black / n, 2),
        pct_near_white=round(100.0 * near_white / n, 2),
        spatial_edge_energy=round(edge_energy, 3),
        color_spread_mean=round(spread_sum / n, 3),
        dhash_hex=dhash,
        frame_diff_l1=round(diff_l1, 3) if diff_l1 is not None else None,
        dhash_hamming=hamming,
    )


def analyze_file(
    path: Path,
    prev_rgb: Optional[Tuple[int, int, bytearray]] = None,
    prev_dhash: Optional[str] = None,
) -> Tuple[FrameMetrics, Tuple[int, int, bytearray]]:
    w, h, rgb = load_image_rgb(path)
    metrics = analyze_rgb(w, h, rgb, str(path), prev_rgb=prev_rgb, prev_dhash=prev_dhash)
    return metrics, (w, h, rgb)


def classify_frame(
    metrics: FrameMetrics,
    *,
    draws_per_frame: float = 0.0,
    dispatches_per_frame: float = 0.0,
    psos_completed: int = 0,
    ds_requests: int = 0,
    presents_delta: int = 0,
) -> FrameVerdict:
    """Classify frame visual state combining image statistics with live telemetry.

    Avoids single-threshold black detection: a dark scene with real edges and luminance
    spread (e.g. night/interior) is NOT classified as blank.
    """
    luma_span = metrics.p95_luma - metrics.p05_luma
    is_blank_black = metrics.p95_luma < 6.0 and metrics.spatial_edge_energy < 1.0
    is_blank_uniform = metrics.spatial_edge_energy < 0.8 and luma_span < 4.0
    is_white_ghost = metrics.pct_near_white >= 75.0 and metrics.color_spread_mean < 10.0
    is_blank = is_blank_black or is_blank_uniform or is_white_ghost

    if is_white_ghost:
        return FrameVerdict(
            state="NOT_RESPONDING_WHITE",
            reason=f"Window is mostly white/ghosted (pct_near_white={metrics.pct_near_white}%, color_spread={metrics.color_spread_mean})",
            is_blank=True,
            is_frozen=False,
            is_visible_world=False,
        )

    is_frozen = (
        metrics.frame_diff_l1 is not None
        and metrics.frame_diff_l1 < 0.35
        and presents_delta > 0
        and not is_blank
    )

    in_world_workload = (
        draws_per_frame >= 200.0
        or (draws_per_frame >= 80.0 and dispatches_per_frame >= 100.0 and psos_completed >= 200)
    )

    if in_world_workload:
        if is_blank:
            return FrameVerdict(
                state="WORLD_BLACK_FADE",
                reason=f"3D world workload active ({draws_per_frame:.0f} draws/f, {psos_completed} PSOs) but frame is blank (p95={metrics.p95_luma}, edge={metrics.spatial_edge_energy})",
                is_blank=True,
                is_frozen=False,
                is_visible_world=False,
            )
        if is_frozen:
            return FrameVerdict(
                state="WORLD_FROZEN",
                reason=f"3D world frame unchanged (diff_l1={metrics.frame_diff_l1}) despite +{presents_delta} presents",
                is_blank=False,
                is_frozen=True,
                is_visible_world=True,
            )
        return FrameVerdict(
            state="WORLD_VISIBLE_3D",
            reason=f"Visible 3D world frame ({draws_per_frame:.0f} draws/f, {psos_completed} PSOs, p95={metrics.p95_luma}, edge={metrics.spatial_edge_energy}, color={metrics.color_spread_mean})",
            is_blank=False,
            is_frozen=False,
            is_visible_world=True,
        )

    if is_blank:
        return FrameVerdict(
            state="BLANK_BLACK" if is_blank_black else "BLANK_UNIFORM",
            reason=f"Blank screen (p95={metrics.p95_luma}, span={luma_span:.1f}, edge={metrics.spatial_edge_energy}, draws/f={draws_per_frame:.1f})",
            is_blank=True,
            is_frozen=False,
            is_visible_world=False,
        )

    if ds_requests > 0 and draws_per_frame < 200.0:
        return FrameVerdict(
            state="LOADING_SLIDESHOW",
            reason=f"Loading screen active ({ds_requests} DS reqs, {draws_per_frame:.1f} draws/f)",
            is_blank=False,
            is_frozen=is_frozen,
            is_visible_world=False,
        )

    if draws_per_frame >= 5.0:
        return FrameVerdict(
            state="TITLE_OR_MENU",
            reason=f"Menu/title screen ({draws_per_frame:.1f} draws/f, edge={metrics.spatial_edge_energy})",
            is_blank=False,
            is_frozen=is_frozen,
            is_visible_world=False,
        )

    return FrameVerdict(
        state="INTRO_OR_UI",
        reason=f"Low-draw intro/UI ({draws_per_frame:.1f} draws/f, p95={metrics.p95_luma}, edge={metrics.spatial_edge_energy})",
        is_blank=False,
        is_frozen=is_frozen,
        is_visible_world=False,
    )


def main(argv: List[str]) -> int:
    if len(argv) < 2:
        print("Usage: p6_visual_verify.py <image_path> [prev_image_path]", file=sys.stderr)
        return 2
    img = Path(argv[1])
    prev_rgb = None
    prev_dhash = None
    if len(argv) >= 3:
        prev_m, prev_rgb = analyze_file(Path(argv[2]))
        prev_dhash = prev_m.dhash_hex
    metrics, _ = analyze_file(img, prev_rgb=prev_rgb, prev_dhash=prev_dhash)
    verdict = classify_frame(metrics)
    print(json.dumps({"metrics": asdict(metrics), "verdict": asdict(verdict)}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
