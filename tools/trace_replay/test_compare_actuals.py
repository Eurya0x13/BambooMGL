#!/usr/bin/env python3
# MobileGL - tools/trace_replay/test_compare_actuals.py
# Copyright (c) 2025-2026 MobileGL-Dev
# Copyright (c) 2026 Eurya0x13
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

"""Synthetic-only regressions for the actual-vs-actual SSIM and the archive summary.

No device, no PNG the retrace produced and no golden: every raster here is written by the test
so that each expected SSIM is a closed form (see compare_actuals.self_test for the derivations).
The summary half runs on a fabricated --archive-dir tree, because the failure it has to catch -
"three repeats were called identical while one of them had no actual image at all" - is a shape
of the DIRECTORY, not of the images.
"""
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import compare_actuals as ca


# The two closed forms the self-test derives. Written out here as literals rather than
# recomputed from C1/C2, so a typo in the constants cannot agree with itself.
BLACK_VS_WHITE = 9.999000099990002e-05
INVERTED_HALVES = -0.9964064683569576


def solid(width, height, value, alpha=255):
    return bytes([value, value, value, alpha] * (width * height))


def write_png(path, width, height, rgba):
    Path(path).write_bytes(ca._png_bytes(width, height, rgba))


class Ssim(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="compare-actuals-")
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def test_known_pairs(self):
        black, white = self.root / "a.png", self.root / "b.png"
        write_png(black, 8, 4, solid(8, 4, 0))
        write_png(white, 8, 4, solid(8, 4, 255))
        self.assertEqual(ca.compare_files(black, black)["ssim"], 1.0)
        self.assertAlmostEqual(ca.compare_files(black, white)["ssim"], BLACK_VS_WHITE, places=15)
        self.assertEqual(ca.compare_files(black, white)["mismatch_pixels"], 32)

    def test_alpha_is_ignored_and_rgb_is_averaged(self):
        """Alpha must not enter the score: the gate averages three channels, not four."""
        opaque, transparent = self.root / "o.png", self.root / "t.png"
        write_png(opaque, 4, 4, solid(4, 4, 200, alpha=255))
        write_png(transparent, 4, 4, solid(4, 4, 200, alpha=0))
        self.assertEqual(ca.compare_files(opaque, transparent)["ssim"], 1.0)
        self.assertEqual(ca.compare_files(opaque, transparent)["mismatch_pixels"], 0)

    def test_crop_selects_the_window_and_a_size_mismatch_is_refused(self):
        halves, inverse = self.root / "h.png", self.root / "i.png"
        left, right = bytearray(), bytearray()
        for _ in range(4):
            for x in range(8):
                value = 0 if x < 4 else 255
                left += bytes([value, value, value, 255])
                right += bytes([255 - value] * 3 + [255])
        write_png(halves, 8, 4, bytes(left))
        write_png(inverse, 8, 4, bytes(right))
        self.assertAlmostEqual(ca.compare_files(halves, inverse)["ssim"], INVERTED_HALVES, places=15)
        self.assertAlmostEqual(ca.compare_files(halves, inverse, 0, 0, 4, 4)["ssim"],
                               BLACK_VS_WHITE, places=15)
        small = self.root / "s.png"
        write_png(small, 4, 4, solid(4, 4, 0))
        with self.assertRaises(ca.ImageError):
            ca.compare_files(halves, small)

    def test_eight_and_sixteen_bit_and_rgb_decode_to_the_same_raster(self):
        """The three encodings the fixtures and the device actually produce agree."""
        def chunk(kind, body):
            import zlib
            return (len(body).to_bytes(4, "big") + kind + body
                    + zlib.crc32(kind + body).to_bytes(4, "big"))

        def encode(path, width, height, depth, color_type, samples):
            import zlib
            raw = bytearray()
            per_row = len(samples) // height
            for y in range(height):
                raw.append(0)
                raw += samples[y * per_row:(y + 1) * per_row]
            Path(path).write_bytes(
                ca._PNG_MAGIC
                + chunk(b"IHDR", width.to_bytes(4, "big") + height.to_bytes(4, "big")
                        + bytes([depth, color_type, 0, 0, 0]))
                + chunk(b"IDAT", zlib.compress(bytes(raw)))
                + chunk(b"IEND", b""))

        rgba = self.root / "rgba.png"
        rgb = self.root / "rgb.png"
        rgba16 = self.root / "rgba16.png"
        write_png(rgba, 2, 2, solid(2, 2, 96))
        encode(rgb, 2, 2, 8, 2, bytes([96, 96, 96] * 4))
        # 16-bit big-endian samples; png_set_strip_16 keeps the high byte, so RGB reads 96
        # and alpha reads 255 - the same raster the 8-bit files above carry.
        encode(rgba16, 2, 2, 16, 6, bytes([96, 0, 96, 0, 96, 0, 255, 0] * 4))
        first = ca.read_png_rgba(rgba)
        for other in (rgb, rgba16):
            decoded = ca.read_png_rgba(other)
            self.assertEqual((decoded.width, decoded.height), (first.width, first.height))
            self.assertEqual(decoded.pixels, first.pixels, other.name)


class Summary(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="compare-actuals-summary-")
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def repeat(self, arm, index, rgba=None, ssim=1.0, passed=True, crop=(0, 0, 0, 0),
               write_result=True, write_actual=True):
        directory = self.root / arm / ("repeat-%02d" % index)
        directory.mkdir(parents=True)
        if write_actual:
            write_png(directory / (arm + "-actual.png"), 8, 4,
                      rgba if rgba is not None else solid(8, 4, 64))
        if write_result:
            (directory / "result.json").write_text(json.dumps({
                "passed": passed, "statusCode": 0 if passed else 1, "backend": "DirectGLES",
                "ssim": ssim, "ssimThreshold": 0.99, "matchedGoldenPath": "/x/y-golden.png",
                "mismatchPixels": 0, "cropX": crop[0], "cropY": crop[1],
                "cropWidth": crop[2], "cropHeight": crop[3]}), encoding="utf-8")
        return directory

    def test_identical_repeats_are_reported_bitwise_identical(self):
        arm = "Example-DirectGLES"
        for index in (1, 2, 3):
            self.repeat(arm, index)
        report = ca.summarize(self.root)
        self.assertEqual([row["repeat"] for row in report["rows"]], [1, 2, 3])
        self.assertTrue(all(row["identical_to_first"] for row in report["rows"]))
        self.assertTrue(all(row["ssim_vs_first"] == 1.0 for row in report["rows"]))
        self.assertEqual(report["arms"][0]["all_bitwise_identical"], True)
        self.assertEqual(report["arms"][0]["min_ssim_vs_golden"], 1.0)

    def test_a_diverging_repeat_is_not_hidden_by_an_equal_ssim_against_the_golden(self):
        """The whole point of the column: same score, different picture.

        Both repeats can score the same SSIM against the golden while differing from each
        other, and result.json alone can never say so.
        """
        arm = "Example-DirectGLES"
        self.repeat(arm, 1, rgba=solid(8, 4, 0), ssim=0.98)
        self.repeat(arm, 2, rgba=solid(8, 4, 255), ssim=0.98)
        report = ca.summarize(self.root)
        second = report["rows"][1]
        self.assertFalse(second["identical_to_first"])
        self.assertAlmostEqual(second["ssim_vs_first"], BLACK_VS_WHITE, places=15)
        self.assertEqual(second["mismatch_pixels_vs_first"], 32)
        self.assertFalse(report["arms"][0]["all_bitwise_identical"])
        self.assertAlmostEqual(report["arms"][0]["min_ssim_vs_first"], BLACK_VS_WHITE, places=15)

    def test_the_result_json_crop_is_the_window_used(self):
        arm = "Example-DirectGLES"
        left, right = bytearray(), bytearray()
        for _ in range(4):
            for x in range(8):
                value = 0 if x < 4 else 255
                left += bytes([value, value, value, 255])
                right += bytes([255 - value] * 3 + [255])
        self.repeat(arm, 1, rgba=bytes(left), crop=(0, 0, 4, 4))
        self.repeat(arm, 2, rgba=bytes(right), crop=(0, 0, 4, 4))
        report = ca.summarize(self.root)
        self.assertEqual(report["rows"][1]["crop"], {"x": 0, "y": 0, "width": 4, "height": 4})
        self.assertAlmostEqual(report["rows"][1]["ssim_vs_first"], BLACK_VS_WHITE, places=15)

    def test_a_missing_actual_or_result_is_an_error_row_not_a_silent_pass(self):
        arm = "Example-DirectGLES"
        self.repeat(arm, 1)
        self.repeat(arm, 2, write_actual=False)
        self.repeat(arm, 3, write_result=False)
        report = ca.summarize(self.root)
        self.assertEqual(report["rows"][1]["error"], "no *-actual.png")
        self.assertEqual(report["rows"][2]["error"], "no result.json")
        self.assertIsNone(report["rows"][2].get("ssim_vs_golden"))
        self.assertEqual(report["arms"][0]["errors"], 2)
        self.assertFalse(report["arms"][0]["all_bitwise_identical"])
        # The renderer must survive a row with no numbers at all.
        import io
        buffer = io.StringIO()
        ca.render_summary(report, buffer)
        self.assertIn("no *-actual.png", buffer.getvalue())

    def test_a_failed_repeat_is_carried_into_the_rollup(self):
        arm = "Example-DirectGLES"
        self.repeat(arm, 1, ssim=1.0)
        self.repeat(arm, 2, ssim=0.97, passed=False)
        report = ca.summarize(self.root)
        self.assertFalse(report["arms"][0]["passed_all"])
        self.assertEqual(report["arms"][0]["min_ssim_vs_golden"], 0.97)

    def test_self_test_of_the_transcribed_ssim_passes(self):
        self.assertEqual(ca.self_test(), 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
