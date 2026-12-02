#!/usr/bin/env python3
"""Unit tests for tools/p6_visual_verify.py."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import p6_visual_verify as vv  # noqa: E402


def _make_solid(w: int, h: int, r: int, g: int, b: int) -> bytearray:
    buf = bytearray(w * h * 3)
    for i in range(w * h):
        buf[3 * i] = r
        buf[3 * i + 1] = g
        buf[3 * i + 2] = b
    return buf


def _make_night_scene(w: int, h: int) -> bytearray:
    """Dark night scene (mostly dark sky/road) with streetlights and building edges."""
    buf = _make_solid(w, h, 3, 4, 8)
    for y in range(h // 3, h):
        for x in range(w):
            # Building silhouettes & lit windows
            if (x // 16 + y // 16) % 2 == 0:
                idx = 3 * (y * w + x)
                buf[idx] = 18
                buf[idx + 1] = 22
                buf[idx + 2] = 35
            if (x % 16 in (4, 5, 6)) and (y % 16 in (4, 5)):
                idx = 3 * (y * w + x)
                buf[idx] = 180
                buf[idx + 1] = 150
                buf[idx + 2] = 70
    return buf


class VisualVerifyTests(unittest.TestCase):
    def test_blank_black_detected(self) -> None:
        rgb = _make_solid(64, 36, 0, 0, 0)
        m = vv.analyze_rgb(64, 36, rgb, "black.png")
        v = vv.classify_frame(m, draws_per_frame=3.0)
        self.assertEqual(v.state, "BLANK_BLACK")
        self.assertTrue(v.is_blank)
        self.assertFalse(v.is_visible_world)

    def test_blank_world_fade_distinguished_from_visible_world(self) -> None:
        rgb = _make_solid(64, 36, 1, 1, 1)
        m = vv.analyze_rgb(64, 36, rgb, "world_black.png")
        v = vv.classify_frame(m, draws_per_frame=1200.0, dispatches_per_frame=1800.0, psos_completed=1100)
        self.assertEqual(v.state, "WORLD_BLACK_FADE")
        self.assertTrue(v.is_blank)
        self.assertFalse(v.is_visible_world)

    def test_dark_night_3d_scene_not_misclassified_as_blank(self) -> None:
        rgb = _make_night_scene(64, 36)
        m = vv.analyze_rgb(64, 36, rgb, "night_world.png")
        v = vv.classify_frame(m, draws_per_frame=1400.0, dispatches_per_frame=1500.0, psos_completed=1200)
        self.assertEqual(v.state, "WORLD_VISIBLE_3D")
        self.assertFalse(v.is_blank)
        self.assertTrue(v.is_visible_world)

    def test_frozen_frame_detected_despite_presents(self) -> None:
        rgb = _make_night_scene(64, 36)
        m1 = vv.analyze_rgb(64, 36, rgb, "f1.png")
        m2 = vv.analyze_rgb(64, 36, rgb, "f2.png", prev_rgb=(64, 36, rgb), prev_dhash=m1.dhash_hex)
        v = vv.classify_frame(
            m2,
            draws_per_frame=1400.0,
            dispatches_per_frame=1500.0,
            psos_completed=1200,
            presents_delta=60,
        )
        self.assertEqual(v.state, "WORLD_FROZEN")
        self.assertTrue(v.is_frozen)

    def test_camera_motion_produces_nonzero_diff(self) -> None:
        rgb1 = _make_night_scene(64, 36)
        rgb2 = bytearray(rgb1)
        # Shift image horizontally by 4 pixels (simulating camera pan)
        for y in range(36):
            for x in range(64):
                sx = (x + 4) % 64
                dst = 3 * (y * 64 + x)
                src = 3 * (y * 64 + sx)
                rgb2[dst : dst + 3] = rgb1[src : src + 3]
        m1 = vv.analyze_rgb(64, 36, rgb1, "cam1.png")
        m2 = vv.analyze_rgb(64, 36, rgb2, "cam2.png", prev_rgb=(64, 36, rgb1), prev_dhash=m1.dhash_hex)
        self.assertIsNotNone(m2.frame_diff_l1)
        self.assertGreater(m2.frame_diff_l1, 2.0)

    def test_not_responding_white_ghost_rejected(self) -> None:
        rgb = bytearray([255] * (64 * 36 * 3))
        # Simulate a dark taskbar strip at top (like Windows ghost window)
        for y in range(2):
            for x in range(64):
                off = 3 * (y * 64 + x)
                rgb[off : off + 3] = bytes((20, 20, 20))
        m = vv.analyze_rgb(64, 36, rgb, "ghost.png")
        v = vv.classify_frame(m, draws_per_frame=400.0, dispatches_per_frame=1200.0, psos_completed=1200)
        self.assertEqual(v.state, "NOT_RESPONDING_WHITE")
        self.assertTrue(v.is_blank)
        self.assertFalse(v.is_visible_world)


if __name__ == "__main__":
    unittest.main()
