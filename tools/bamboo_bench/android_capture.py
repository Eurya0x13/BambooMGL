#!/usr/bin/env python3
# BambooMGL - tools/bamboo_bench/android_capture.py
# Copyright (c) 2026 eurya0x13
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

"""Wrap BambooLauncher's system-EGL capture without changing the installed game."""

import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import subprocess
import sys


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def thermal(path):
    text = path.read_text()
    require(re.search(r"(?m)^\s*Thermal Status:\s*0\s*$", text), "thermal status missing or elevated")
    require("IsStatusOverride: true" not in text, "thermal override active")
    battery = path.with_name(path.name.replace("thermal-", "battery-"))
    if battery != path and battery.is_file():
        match = re.search(r"(?m)^\s*temperature:\s*(-?\d+)\s*$", battery.read_text())
        require(match, "missing battery service temperature")
        return int(match[1]) / 10
    text = text.split("Current temperatures from HAL:")[-1]
    match = re.search(r"Temperature\{mValue=([-\d.]+), mType=2, mName=[^,]+, mStatus=0\}", text)
    require(match, "need battery temperature with status zero")
    return float(match[1])


def power_source(folder):
    readings = []
    for phase in ("before", "after"):
        path = folder / f"battery-{phase}.txt"
        text = path.read_text()
        require("UPDATES STOPPED" not in text.upper(), "battery service simulation active")
        flags = dict(re.findall(r"(?m)^\s*(AC|USB|Wireless|Dock) powered: (true|false)", text))
        require("AC" in flags and "USB" in flags, "missing power source")
        readings.append(flags)
    require(readings[0] == readings[1], "power changed during sample")
    return readings[0]


def temperatures(folders):
    values = [thermal(folder / f"thermal-{phase}.txt")
              for folder in folders for phase in ("before", "after")]
    require(max(values) - min(values) <= 2, "battery spread exceeds 2 C")
    return values


def read(folder, name):
    return json.loads((folder / f"{name}.json").read_text())


def mapped(device, package):
    pid = device.pid(package + ":game")
    run = ("run-as", package)
    lines = device.shell(*run, "cat", f"/proc/{pid}/maps").splitlines()
    paths = {line.split(maxsplit=5)[-1] for line in lines if "/libMobileGL.so" in line}
    require(len(paths) == 1, "need one file-backed libMobileGL.so mapping")
    path = paths.pop()
    require(path.startswith("/") and path.endswith("/libMobileGL.so"), "invalid mapping")
    sha = device.shell(*run, "sha256sum", path).split()[0]
    return dict(pid=pid, path=path, sha256=sha)


def game_layer(layers, package):
    # The activity can keep its last overlay frame while the game surface continues swapping.
    surface = f"SurfaceView[{package}/dev.bamboo.game.GameActivity]"
    candidates = [line for line in layers.splitlines()
                  if re.fullmatch(re.escape(surface) + r"\(BLAST\)#\d+", line)]
    require(len(candidates) <= 1, "multiple game surfaces")
    return ["--layer", candidates[0]] if candidates else []


def render_thread(logs, pid):
    # The Android overlay also calls EGL. Use the thread reporting the game's presentation state.
    tids = set(re.findall(
        rf"(?m)^\S+\s+\S+\s+{pid}\s+(\d+)\s+I\s+BambooGame:\s+BAMBOO_PRESENT_STATE\b.*?\bbackend=system-egl\b",
        logs))
    require(len(tids) <= 1, "multiple game presentation threads")
    return ["--render-tid", tids.pop()] if tids else []


def collect():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("launcher", type=Path)
    parser.add_argument("folder", type=Path)
    for option in ("serial", "scenario", "options", "trace-processor"):
        parser.add_argument("--" + option, required=True)
    args = parser.parse_args()
    scripts = args.launcher.resolve() / "scripts/android"
    sys.path.insert(0, str(scripts))
    from android_frame_capture import BAMBOO, Device

    device = Device(args.serial)
    manifest = device.installed_build(BAMBOO)["frame_baseline"]
    require(manifest and manifest["baseline"] == "system-egl" and not manifest.get("frame_timeline"),
            "install a system-egl validation APK without frame timeline")
    before = mapped(device, BAMBOO)
    require(before["sha256"] == manifest["native_sha256"]["libMobileGL.so"], "wrong mapped library")
    fingerprint = device.shell("getprop", "ro.build.fingerprint")
    battery = device.shell("dumpsys", "battery")
    layer = game_layer(device.shell("dumpsys", "SurfaceFlinger", "--list"), BAMBOO)
    pid = before["pid"]
    logs = device.run("logcat", "-d", f"--pid={pid}", "-v", "threadtime", "-s", "BambooGame:I")
    thread = render_thread(logs.stdout, pid)
    capture = scripts / "android_frame_capture.py"
    subprocess.run([sys.executable, capture, args.folder, "--serial", args.serial,
                    "--scenario", args.scenario, "--options", args.options,
                    *layer, *thread, "--trace-processor", args.trace_processor, "--expect-baseline", "system-egl",
                    "--expect-backend", "system-egl", "--seconds", "15", "--warmup", "25"],
                   check=True)
    (args.folder / "battery-before.txt").write_text(battery)
    (args.folder / "battery-after.txt").write_text(device.shell("dumpsys", "battery"))
    require(before == mapped(device, BAMBOO), "process or library changed")
    evidence = dict(mapping=before, fingerprint=fingerprint, capture=digest(capture),
                    reporter=digest(scripts / "android_frame_report.py"))
    (args.folder / "evidence.json").write_text(json.dumps(evidence, indent=2))


def sample(folder, presentation_window):
    audit = read(folder, "capture")
    scene = read(folder, "scenario")
    proof = read(folder, "evidence")
    rates, = read(folder, "rates")
    for field, marker in (
        ("present_state", "BAMBOO_PRESENT_STATE"),
        ("display_mode", "BAMBOO_DISPLAY_MODE"),
    ):
        require(isinstance(audit.get(field), str) and audit[field].strip(),
                f"{folder}: missing {marker} in BambooGame logs")
    manifest = audit["build"]["frame_baseline"]
    native = manifest["native_sha256"].copy()
    sha = native.pop("libMobileGL.so")
    require(native.get("libbamboo_launcher.so") and proof["mapping"]["sha256"] == sha
            and proof["mapping"]["path"].endswith("/libMobileGL.so"), "native identity mismatch")
    require(manifest["baseline"] == audit["expected_backend"]
            == audit["observed_backend_by_swap_trace"] == "system-egl"
            and not any(manifest.get(k) for k in ("frame_timeline", "performance_tuner", "fence_trace"))
            and rates["egl_swaps_in_swappy"] == 0 and rates["egl_swap_calls"] >= 101
            and re.search(r"\bbackend=system-egl\b", audit["present_state"]),
            "unexpected swap route, instrumentation or insufficient swaps")
    require(audit["trace_data_loss"] == audit["fallback_messages"] == [], "trace loss or fallback")
    require(proof["mapping"]["pid"] == rates["pid"] == int((folder / "pid.txt").read_text())
            and audit["surfaceflinger_layer"] == rates["buffer_queue"]["surfaceflinger_layer"]
            == (folder / "layer.txt").read_text().strip(), "process or layer mismatch")

    stamps, period, recorded = presentation_window(folder)
    elapsed = (stamps[-1] - stamps[0]) / 1e9
    require(not recorded.get("frame_timeline") and audit["warmup_seconds"] == 25
            and audit["requested_seconds"] == 15 and abs(elapsed - 15) <= 0.15
            and rates["window_monotonic_ns"] == [stamps[0], stamps[-1]]
            and len(stamps) - 1 == rates["present_intervals"] >= 100
            and math.isclose(rates["display_fps"], (len(stamps) - 1) / elapsed),
            "invalid presentation window")
    for key in ("world_archive_sha256", "stack_sha256"):
        require(re.fullmatch("[0-9a-f]{64}", scene[key]), f"invalid {key}")
    for key in ("workload", "player_position", "camera", "game_version"):
        require(scene[key], f"missing {key}")
    options = audit["options"]
    size = re.search(r"\bsize=(\d+)x(\d+)", audit["display_mode"])
    require(scene["profile"] == "release" and scene["cache"] == "warm"
            and scene["renderer"] == "DirectGLES" and proof["fingerprint"]
            and abs(scene["panel_hz"] - 1e9 / period) < .1
            and abs(audit["surfaceflinger_refresh_hz"] - 1e9 / period) < .1
            and size and list(map(int, size.groups())) == scene["resolution"]
            and options["enableVsync"] == str(scene["vsync"]).lower()
            and int(options["maxFps"]) == scene["target_fps"], "scene mismatch")
    identity = dict(scene=scene, options=options, device=audit["device"], package=audit["package"],
                    serial=audit.get("ro_serialno_sha256") or audit["serial"],
                    fingerprint=proof["fingerprint"], native=native, capture=proof["capture"],
                    reporter=proof["reporter"])
    intervals = sorted((b - a) / 1e6 for a, b in zip(stamps, stamps[1:]))
    metrics = dict(render_fps=rates["average_fps"], rendered_frames=rates["egl_swap_calls"],
                   low_1pct_fps=rates["one_percent_low_fps"], display_fps=rates["display_fps"],
                   present_p95_ms=intervals[math.ceil(.95 * len(intervals)) - 1],
                   present_p99_ms=intervals[math.ceil(.99 * len(intervals)) - 1])
    return identity, sha, metrics


def read_series(launcher, folders):
    scripts = launcher.resolve() / "scripts/android"
    sys.path.insert(0, str(scripts))
    from android_frame_report import presentation_window

    samples = []
    previous = 0
    for folder in folders:
        record = sample(folder, presentation_window)
        require(record[0]["reporter"] == digest(scripts / "android_frame_report.py"),
                "reporter changed")
        samples.append(record)
        rates, = read(folder, "rates")
        start, end = rates["window_boot_ns"]
        require(previous < start < end, "duplicate, overlapping or unordered runs")
        previous = end
    return samples


if __name__ == "__main__":
    try:
        collect()
    except (ValueError, KeyError, OSError, ImportError, subprocess.SubprocessError) as error:
        sys.exit(f"capture failed: {error}")
