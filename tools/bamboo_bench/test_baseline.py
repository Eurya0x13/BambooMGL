#!/usr/bin/env python3
# BambooMGL - tools/bamboo_bench/test_baseline.py
# Copyright (c) 2026 eurya0x13
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import android_capture as android
import baseline


A = "a" * 64
B = "b" * 64


class BaselineTest(unittest.TestCase):
    def test_render_thread(self):
        line = "12-21 00:17:55.006 13346 13400 I BambooGame: BAMBOO_PRESENT_STATE generation=1 backend=system-egl"
        self.assertEqual(android.render_thread(line, 123), [])
        self.assertEqual(android.render_thread(line, 13346), ["--render-tid", "13400"])
        with self.assertRaises(ValueError):
            android.render_thread(line + "\n" + line.replace("13400", "13500"), 13346)

    def test_surface_view(self):
        activity = "example/dev.bamboo.game.GameActivity"
        surface = f"SurfaceView[{activity}](BLAST)#17"
        layers = f"{activity}#15\nSurfaceView[{activity}]#16"
        self.assertEqual(android.game_layer(layers, "example"), [])
        self.assertEqual(android.game_layer(layers + "\n" + surface, "example"), ["--layer", surface])
        with self.assertRaises(ValueError):
            android.game_layer(surface + "\n" + surface + "1", "example")

    def test_render_fps_pairs(self):
        runs = [({"scene": 1}, sha, dict(render_fps=fps, display_fps=60))
                for sha, fps in [(A, 100), (B, 110), (B, 132), (A, 120)]]
        result = baseline.summarize(runs)
        self.assertAlmostEqual(result["metrics"]["render_fps"]["median_pct"], 10)
        self.assertEqual(result["metrics"]["display_fps"]["median_pct"], 0)
        with self.assertRaises(ValueError):
            baseline.summarize(runs[:3])
        with self.assertRaises(ValueError):
            baseline.summarize(runs[:3] + [runs[1]])
        runs[1][0]["scene"] = 2
        with self.assertRaises(ValueError):
            baseline.summarize(runs)

    def test_mapping(self):
        class Device:
            def pid(self, name):
                return 123

            def shell(self, *args):
                if "cat" in args:
                    return "1-2 r-xp 0 0 1 /lib/libMobileGL.so" + self.extra
                return A + "  /lib/libMobileGL.so"

        device = Device()
        device.extra = ""
        self.assertEqual(android.mapped(device, "example")["sha256"], A)
        for extra in (" (deleted)", "\n3-4 r-xp 0 0 1 /other/libMobileGL.so"):
            device.extra = extra
            with self.assertRaises(ValueError):
                android.mapped(device, "example")

    def test_battery_service_and_spread(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for phase in ("before", "after"):
                (folder / f"thermal-{phase}.txt").write_text("Thermal Status: 0")
                (folder / f"battery-{phase}.txt").write_text("  temperature: 164")
            self.assertEqual(android.temperatures([folder]), [16.4, 16.4])
            (folder / "battery-after.txt").write_text("  temperature: 190")
            with self.assertRaises(ValueError):
                android.temperatures([folder])

    def test_temperature(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "thermal"
            record = "Thermal Status: 0\nTemperature{mValue=31.2, mType=2, mName=BATTERY, mStatus=0}"
            path.write_text(record)
            self.assertEqual(android.thermal(path), 31.2)
            path.write_text(record.replace("Status: 0", "Status: 1"))
            with self.assertRaises(ValueError):
                android.thermal(path)


def fixture(folder, start):
    folder.mkdir()
    stamps = [start + i * 20_000_000 for i in range(751)]
    window = [stamps[0], stamps[-1]]
    scene = dict(workload="static", profile="release", renderer="DirectGLES", cache="warm",
                 world_archive_sha256=A, stack_sha256=B, game_version="example",
                 player_position=[0, 64, 0], camera=[0, 0], resolution=[1920, 1080],
                 vsync=False, target_fps=120, panel_hz=100)
    manifest = dict(baseline="system-egl", native_sha256={"libMobileGL.so": A,
                                                        "libbamboo_launcher.so": B})
    capture = dict(build=dict(frame_baseline=manifest), expected_backend="system-egl",
                   observed_backend_by_swap_trace="system-egl", trace_data_loss=[],
                   fallback_messages=[], surfaceflinger_layer="layer", warmup_seconds=25,
                   requested_seconds=15, surfaceflinger_refresh_hz=100, device={"model": "test"},
                   package="bamboo", serial="test", options=dict(maxFps="120", enableVsync="false"),
                   present_state="backend=system-egl", display_mode="size=1920x1080")
    evidence = dict(mapping=dict(sha256=A, pid=123, path="/lib/libMobileGL.so"),
                    fingerprint="os", capture=B, reporter=A)
    rates = dict(egl_swaps_in_swappy=0, egl_swap_calls=751, pid=123, window_monotonic_ns=window,
                 buffer_queue=dict(surfaceflinger_layer="layer"), present_intervals=750,
                 average_fps=50, submit_fps=50, display_fps=50, one_percent_low_fps=49,
                 window_boot_ns=window)
    for name, obj in dict(scenario=scene, capture=capture, evidence=evidence, rates=[rates],
                          presentation=dict(window_monotonic_ns=window)).items():
        (folder / f"{name}.json").write_text(json.dumps(obj))
    (folder / "layer.txt").write_text("layer")
    (folder / "pid.txt").write_text("123")
    return stamps, 10_000_000, {}


class CaptureTest(unittest.TestCase):
    def test_launcher_input(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "01-A"
            window = fixture(folder, 1)
            sample = android.sample(folder, lambda _: window)
            self.assertEqual(sample[2]["present_p99_ms"], 20)
            audit = android.read(folder, "capture")
            for field, marker in (
                ("present_state", "BAMBOO_PRESENT_STATE"),
                ("display_mode", "BAMBOO_DISPLAY_MODE"),
            ):
                (folder / "capture.json").write_text(json.dumps({**audit, field: None}))
                with self.assertRaisesRegex(ValueError, marker):
                    android.sample(folder, lambda _: window)
            for field, value in (("trace_data_loss", ["lost"]), ("warmup_seconds", 0),
                                 ("observed_backend_by_swap_trace", "mixed")):
                (folder / "capture.json").write_text(json.dumps({**audit, field: value}))
                with self.assertRaises(ValueError):
                    android.sample(folder, lambda _: window)
            audit["build"]["frame_baseline"]["frame_timeline"] = True
            (folder / "capture.json").write_text(json.dumps(audit))
            with self.assertRaises(ValueError):
                android.sample(folder, lambda _: window)

    def test_launcher_replay(self):
        launcher = Path(__file__).resolve().parents[3] / "BambooLauncher"
        reporter = launcher / "scripts/android/android_frame_report.py"
        if not reporter.is_file():
            self.skipTest("requires the BambooLauncher checkout")
        with tempfile.TemporaryDirectory() as tmp:
            folders = [Path(tmp) / slot for slot in baseline.SLOTS]
            for i, folder in enumerate(folders):
                stamps, period, _ = fixture(folder, 1 + i * 20_000_000_000)
                evidence = android.read(folder, "evidence")
                evidence["reporter"] = android.digest(reporter)
                (folder / "evidence.json").write_text(json.dumps(evidence))
                history = f"SNAPSHOT 0\n{period}\n0 {stamps[0]} 0\n"
                for index, start in enumerate(range(0, len(stamps) - 1, 100), 1):
                    history += f"SNAPSHOT {index}\n{period}\n"
                    history += "".join(f"0 {t} 0\n" for t in stamps[start:start + 101])
                (folder / "surface-latency.txt").write_text(history)
                for phase in ("before", "after"):
                    (folder / f"battery-{phase}.txt").write_text(
                        "AC powered: true\nUSB powered: false\ntemperature: 320")
                    (folder / f"thermal-{phase}.txt").write_text(
                        "Thermal Status: 0\nTemperature{mValue=32, mType=2, mName=BATTERY, mStatus=0}")
            cmd = [sys.executable, "-B", baseline.__file__, "report", tmp, "--launcher", launcher]
            result = subprocess.run(cmd, capture_output=True, text=True, check=True)
            self.assertIn("Minecraft A/A render FPS", result.stdout)
            self.assertEqual(android.read(Path(tmp), "report")["metrics"]["rendered_frames"]["a_median"], 751)
            samples = android.read_series(launcher, folders)
            self.assertEqual(baseline.summarize(samples)["comparison"], "A/A")
            with self.assertRaisesRegex(ValueError, "unordered"):
                android.read_series(launcher, folders[::-1])
