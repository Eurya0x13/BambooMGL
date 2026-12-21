#!/usr/bin/env python3
# BambooMGL - tools/bamboo_bench/baseline.py
# Copyright (c) 2026 eurya0x13
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

"""Compare Minecraft render FPS from paired BambooLauncher sessions."""

import argparse
import json
import math
from pathlib import Path
import re
from statistics import median
import sys

import android_capture as capture


SLOTS = [f"{i:02}-{side}" for i, side in enumerate("ABBAABBA", 1)]


def summarize(samples):
    if len(samples) not in (4, 8):
        raise ValueError("need one or two complete ABBA blocks")
    identity, reference, first = samples[0]
    candidate = samples[1][1]
    slots = SLOTS[:len(samples)]
    for slot, (context, sha, metrics) in zip(slots, samples):
        if context != identity or metrics.keys() != first.keys():
            raise ValueError(f"{slot}: conditions or metric set changed")
        if not re.fullmatch("[a-f0-9]{64}", sha) or sha != (reference if slot.endswith("A") else candidate):
            raise ValueError(f"{slot}: unexpected library")
        if any(type(x) not in (float, int) or not math.isfinite(x) or x <= 0 for x in metrics.values()):
            raise ValueError(f"{slot}: invalid sample")
    report = dict(comparison="A/A" if reference == candidate else "A/B",
                  conditions=identity, reference=reference, candidate=candidate,
                  slots=slots, metrics={})
    for key in first:
        values = [sample[2][key] for sample in samples]
        a = [x for slot, x in zip(slots, values) if slot.endswith("A")]
        b = [x for slot, x in zip(slots, values) if slot.endswith("B")]
        # Reverse BA pairs so every change measures the candidate relative to the reference.
        changes = [100 * (y / x - 1) for x, y in zip(a, b)]
        report["metrics"][key] = dict(a_median=median(a), b_median=median(b),
                                      samples=values, paired_pct=changes, median_pct=median(changes))
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=["report"])
    parser.add_argument("root", type=Path)
    parser.add_argument("--launcher", type=Path, required=True)
    args = parser.parse_args()
    folders = [args.root / slot for slot in SLOTS]
    if not any(folder.exists() for folder in folders[4:]):
        folders = folders[:4]
    samples = capture.read_series(args.launcher, folders)
    for folder, (identity, _, _) in zip(folders, samples):
        identity["power"] = capture.power_source(folder)
    result = summarize(samples)
    result["battery_c"] = capture.temperatures(folders)
    with (args.root / "report.json").open("x") as stream:
        stream.write(json.dumps(result, indent=2, allow_nan=False) + "\n")
    fps = result["metrics"]["render_fps"]
    print(f"Minecraft {result['comparison']} render FPS  {fps['a_median']:.2f} -> "
          f"{fps['b_median']:.2f}  paired change {fps['median_pct']:+.2f}%")
    for key in ("rendered_frames", "low_1pct_fps", "display_fps", "present_p95_ms", "present_p99_ms"):
        row = result["metrics"][key]
        print(f"{key:20} {row['a_median']:9.2f} -> {row['b_median']:9.2f}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, TypeError, KeyError, IndexError, AttributeError, ImportError) as error:
        print(f"invalid Minecraft capture: {error}", file=sys.stderr)
        sys.exit(2)
