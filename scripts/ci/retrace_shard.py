#!/usr/bin/env python3
# MobileGL - scripts/ci/retrace_shard.py
# Copyright (c) 2025-2026 MobileGL-Dev
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

"""Replay the cases of one retrace shard, one after another, and give each its own verdict.

A shard is some of the cases of one (lane, transport, backend) cell, replayed by one CI job
(tools/trace_replay/trace_cases.py, shard_matrix). Each case runs through its own ctest entry
with the environment and the checks of its lane (case_plan), in a process group and a driver
cache directory of its own, so no case sees what another left behind. A failing case does not
stop the shard. The shard fails when a case failed, or when the verdicts it recorded are not
exactly the cases it was given.

For every case it prints a log group, appends a row to the step summary and records a verdict
in <result-dir>/results/shard-results.json; a failed case also gets an error annotation.
The replay output the lane uploads is moved to <result-dir>/results/<case>/, the JUnit files
are in <result-dir>/junit/, and the extracted trace is deleted.

Usage:
  retrace_shard.py run --profile retrace --backend DirectGLES [--lane L]
                       --build-dir DIR --result-dir DIR [--names-env VAR | --names JSON]
                       [--shard N/M]
  retrace_shard.py --self-test
"""
import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
from pathlib import Path

# GitHub shows about ten error annotations of a step. The first failures are annotated as they
# happen, so a shard killed later still shows them; the rest wait for the roll-up that names
# every failed case.
IMMEDIATE_ANNOTATIONS = 8


def test_regex(case, backend):
    return rf"^MobileGLTraceReplay\.{case}\.{backend}$"


def test_name(case, backend):
    return f"MobileGLTraceReplay.{case}.{backend}"


def case_plan(backend, case):
    return {"env": {}, "ctest": ["-V", "--no-tests=error", "-R", test_regex(case, backend)]}


def step_ignores_sigpipe():
    """Whether the process that started this script, the step's shell, ignores SIGPIPE."""
    try:
        with open(f"/proc/{os.getppid()}/status", encoding="ascii") as status:
            for line in status:
                if line.startswith("SigIgn:"):
                    return bool(int(line.split()[1], 16) & (1 << (signal.SIGPIPE - 1)))
    except (OSError, ValueError, IndexError):
        pass
    return False


def raise_core_limit():
    # What `ulimit -c unlimited` does; the runner's core handler honors each process's limit.
    import resource
    resource.setrlimit(resource.RLIMIT_CORE, (resource.RLIM_INFINITY, resource.RLIM_INFINITY))


class Shard:
    def __init__(self, args, names, base_env):
        self.args = args
        self.names = names
        self.base_env = dict(base_env)
        self.build_dir = Path(args.build_dir).resolve()
        self.result_dir = Path(args.result_dir).resolve()
        self.results_root = self.result_dir / "results"
        self.junit_dir = self.result_dir / "junit"
        self.log_dir = self.result_dir / "logs"
        self.cache_root = self.result_dir / "driver-cache"
        self.records = []
        self.failures = 0
        self.child = None
        self.lane = args.lane or "-"
        self.transport = args.transport or "-"
        self.where = f"{self.lane} / {self.transport} / {args.backend}"

    # --- output -------------------------------------------------------------------------------

    def say(self, text=""):
        print(text, flush=True)

    def summary(self, text):
        path = os.environ.get("GITHUB_STEP_SUMMARY")
        if path:
            with open(path, "a", encoding="utf-8") as file:
                file.write(text + "\n")

    def annotate(self, title, message):
        escaped = message.replace("%", "%25").replace("\r", "").replace("\n", "%0A")
        # A property value also escapes the two characters that delimit properties.
        title = title.replace("%", "%25").replace(":", "%3A").replace(",", "%2C")
        self.say(f"::error title={title}::{escaped}")

    def write_results(self):
        self.results_root.mkdir(parents=True, exist_ok=True)
        payload = {"profile": self.args.profile, "lane": self.args.lane, "transport": self.args.transport,
                   "backend": self.args.backend, "shard": self.args.shard, "cases": self.names,
                   "results": self.records}
        target = self.results_root / "shard-results.json"
        scratch = target.with_suffix(".tmp")
        scratch.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        scratch.replace(target)

    def record(self, name, status, seconds, reasons, *, ssim="", cores=()):
        """One verdict: "passed", "failed", or "skipped" for a control whose case already failed."""
        entry = {"case": name, "status": status, "seconds": round(seconds, 1), "ssim": ssim,
                 "reasons": list(reasons), "cores": list(cores), "annotated": False}
        if status == "failed":
            self.failures += 1
            entry["annotated"] = self.failures <= IMMEDIATE_ANNOTATIONS
        self.records.append(entry)
        self.write_results()
        note = "; ".join(reasons)
        if cores:
            note = (note + "; " if note else "") + "core: " + ", ".join(cores)
        shown = "**failed**" if status == "failed" else status
        self.summary(f"| {name} | {shown} | {seconds:.0f} | {ssim} | {note.replace('|', '/')[:300]} |")
        if entry["annotated"]:
            self.annotate(f"retrace failed: {self.where} / {name}", note or "failed")

    # --- one process ----------------------------------------------------------------------------

    def run_ctest(self, plan, *, junit=None, transcript=None, core_limit=True, cache_home=None):
        env = dict(self.base_env)
        env.update(plan["env"])
        if cache_home is not None:
            env["XDG_CACHE_HOME"] = str(cache_home)
        command = [self.args.ctest, *plan["ctest"]]
        if junit is not None:
            command += ["--output-junit", str(junit)]
        self.say("+ " + " ".join(f"{key}={value!r}" for key, value in sorted(plan["env"].items())))
        self.say("+ " + " ".join(command))
        options = {"cwd": self.build_dir, "env": env, "start_new_session": True}
        if core_limit:
            options["preexec_fn"] = raise_core_limit
        # Python ignores SIGPIPE itself and by default hands a child the default action. The
        # replay gets what a step's own child would get instead, so a write to a closed pipe
        # or socket ends the same way as when the step ran ctest directly.
        options["restore_signals"] = not step_ignores_sigpipe()
        sys.stdout.flush()
        if transcript is None:
            self.child = subprocess.Popen(command, **options)
            status = self.child.wait()
        else:
            # The transcript is both shown and kept, as `2>&1 | tee` would.
            self.child = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **options)
            with open(transcript, "wb") as file:
                for chunk in iter(lambda: self.child.stdout.read1(65536), b""):
                    file.write(chunk)
                    sys.stdout.buffer.write(chunk)
                    sys.stdout.buffer.flush()
            status = self.child.wait()
        self.reap()
        return status

    def reap(self, grace=5.0):
        """End whatever the finished replay left running, so it cannot run under the next case.

        A spawned server exits by itself when its client is gone, so the group gets a moment
        first. True when something had to be killed.
        """
        child, self.child = self.child, None
        if child is None:
            return False
        deadline = time.monotonic() + grace
        try:
            while True:
                os.killpg(child.pid, 0)
                if time.monotonic() >= deadline:
                    break
                time.sleep(0.25)
            os.killpg(child.pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            return False
        self.say(f"killed the processes ctest (pid {child.pid}) left running")
        return True

    # --- one case -------------------------------------------------------------------------------

    def fresh_cache_home(self):
        """An empty driver cache directory, as on a runner that has replayed nothing yet.

        The software drivers keep compiled shaders on disk under the user cache directory. Each
        case gets a new one, so a case never starts from shaders another case compiled. On a
        hosted runner the default location is emptied as well, in case a process ignores the
        redirect; a self-hosted machine's own cache is left alone.
        """
        self.cache_root.mkdir(parents=True, exist_ok=True)
        cache_home = Path(tempfile.mkdtemp(prefix="case-", dir=self.cache_root))
        if self.base_env.get("RUNNER_ENVIRONMENT") != "self-hosted":
            default_home = Path(self.base_env.get("HOME", "/nonexistent")) / ".cache"
            for stale in default_home.glob("mesa_shader_cache*"):
                self.say(f"removing {stale} left by an earlier process")
                shutil.rmtree(stale, ignore_errors=True)
        return cache_home

    def drop_cache_home(self, cache_home):
        entries = sum(1 for path in cache_home.rglob("*") if path.is_file())
        self.say(f"driver cache: {entries} file(s) written under {cache_home}, removed")
        shutil.rmtree(cache_home, ignore_errors=True)

    def junit_problem(self, junit, name):
        """Why this JUnit file does not show exactly the one entry that was asked for, or ''."""
        if not junit.is_file():
            return f"ctest wrote no {junit.name}"
        try:
            entries = [case.get("name") for case in ET.parse(junit).getroot().iter("testcase")]
        except ET.ParseError as error:
            return f"{junit.name} does not parse: {error}"
        if entries != [name]:
            return f"ctest ran {entries or 'no entry'} where exactly {name} was asked for"
        return ""

    def collect(self, case):
        """Move what the lane uploads into the result directory and delete the extracted trace."""
        source = self.build_dir / case
        target = self.results_root / case
        shutil.rmtree(source / self.args.backend / "input", ignore_errors=True)
        for relative in ("actual-images", f"{self.args.backend}/output"):
            if (source / relative).is_dir():
                (target / relative).parent.mkdir(parents=True, exist_ok=True)
                shutil.rmtree(target / relative, ignore_errors=True)
                shutil.move(str(source / relative), str(target / relative))
        shutil.rmtree(source, ignore_errors=True)

    def ssim_of(self, case):
        try:
            result = json.loads((self.build_dir / case / self.args.backend / "output" / "result.json")
                                .read_text(errors="replace"))
        except (OSError, ValueError):
            return ""
        value = result.get("ssim")
        return "" if value is None else str(value)

    def run_case(self, case):
        plan = case_plan(self.args.backend, case)
        self.say(f"::group::{case} ({self.where})")
        started = time.monotonic()
        cores_before = set(Path("/tmp").glob("core.*"))
        junit = self.junit_dir / f"{case}.xml"
        reasons = []
        cache_home = self.fresh_cache_home()
        try:
            try:
                status = self.run_ctest(plan, junit=junit, cache_home=cache_home)
            except (OSError, subprocess.SubprocessError) as error:
                # The case still gets its verdict, and the cases after it still run.
                self.child = None
                status = None
                reasons.append(f"ctest could not be run: {error}")
            if status is not None and status > 0:
                reasons.append(f"ctest exit {status}")
            elif status is not None and status < 0:
                reasons.append(f"ctest ended by signal {-status}")
            problem = self.junit_problem(junit, test_name(case, self.args.backend))
            if problem:
                reasons.append(problem)
        finally:
            self.drop_cache_home(cache_home)
        ssim = self.ssim_of(case)
        self.collect(case)
        cores = sorted(path.name for path in set(Path("/tmp").glob("core.*")) - cores_before)
        seconds = time.monotonic() - started
        self.say(f"{case}: {'passed' if not reasons else 'FAILED: ' + '; '.join(reasons)} in {seconds:.0f} s")
        self.say("::endgroup::")
        self.record(case, "failed" if reasons else "passed", seconds, reasons, ssim=ssim, cores=cores)
        return not reasons

    # --- the shard --------------------------------------------------------------------------------

    def run(self):
        for directory in (self.results_root, self.junit_dir, self.log_dir):
            directory.mkdir(parents=True, exist_ok=True)
        expected = self.names
        self.say(f"retrace shard {self.args.shard or ''} ({self.where}): {len(self.names)} case(s), "
                 f"{len(expected)} verdict(s) owed")
        self.summary(f"### retrace shard {self.args.shard or ''} ({self.where})\n\n"
                     "| case | result | seconds | SSIM | note |\n|---|---|---|---|---|")
        self.write_results()
        for case in self.names:
            self.run_case(case)
        return self.finish(expected)

    def finish(self, expected):
        problems = verdict_problems(expected, self.records)
        # Counted again from what ctest wrote, apart from the loop's own bookkeeping.
        ran = sum(1 for case in self.names
                  if not self.junit_problem(self.junit_dir / f"{case}.xml", test_name(case, self.args.backend)))
        passed_cases = sum(1 for entry in self.records
                           if entry["status"] == "passed" and entry["case"] in self.names)
        if ran < passed_cases:
            problems.append(f"{passed_cases} case(s) recorded as passed but only {ran} JUnit file(s) "
                            f"show their entry ran")
        failed = [entry for entry in self.records if entry["status"] == "failed"]
        if failed:
            names = ", ".join(entry["case"] for entry in failed)
            self.annotate(f"retrace shard {self.args.shard or ''}: {len(failed)} of {len(expected)} failed",
                          f"{self.where}: {names}")
            for entry in failed:
                if not entry["annotated"]:
                    self.annotate(f"retrace failed: {self.where} / {entry['case']}",
                                  "; ".join(entry["reasons"]) or "failed")
        for problem in problems:
            self.annotate(f"retrace shard {self.args.shard or ''}: verdicts do not match the cases", problem)
        passed = sum(1 for entry in self.records if entry["status"] == "passed")
        closing = f"{passed} passed, {len(failed)} failed, {len(expected)} owed"
        if problems:
            closing += "; " + "; ".join(problems)
        self.summary(f"\n{closing}\n")
        self.say(f"retrace shard ({self.where}): {closing}")
        return 1 if failed or problems else 0


def verdict_problems(expected, records):
    """Why the recorded verdicts are not exactly the ones owed; empty when they are."""
    recorded = [entry["case"] for entry in records]
    problems = []
    if len(recorded) != len(expected):
        problems.append(f"{len(recorded)} verdict(s) recorded for {len(expected)} owed")
    if recorded != expected:
        missing = [name for name in expected if name not in recorded]
        extra = [name for name in recorded if name not in expected]
        if missing:
            problems.append("no verdict for " + ", ".join(missing))
        if extra:
            problems.append("verdict for a case that was not assigned: " + ", ".join(extra))
        if not missing and not extra and len(recorded) == len(expected):
            problems.append("verdicts are out of order or repeated")
    return problems


def run(args):
    if args.names is not None:
        names = json.loads(args.names)
    else:
        names = json.loads(os.environ.get(args.names_env) or "null")
    if not isinstance(names, list) or not names or not all(isinstance(name, str) and name for name in names):
        print(f"::error::retrace shard: no case list (looked in --names and ${args.names_env})")
        return 2
    if len(set(names)) != len(names):
        print(f"::error::retrace shard: the case list repeats a case: {names}")
        return 2
    shard = Shard(args, names, os.environ)

    def stop(signum, _frame):
        shard.reap(grace=0)
        shard.say(f"retrace shard: stopped by signal {signum} after {len(shard.records)} verdict(s)")
        sys.exit(128 + signum)

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    return shard.run()


def self_test():
    expected = "^MobileGLTraceReplay\\.example\\.DirectGLES$"
    assert case_plan("DirectGLES", "example") == {
        "env": {}, "ctest": ["-V", "--no-tests=error", "-R", expected]
    }
    assert not verdict_problems(["example"], [{"case": "example"}])
    assert verdict_problems(["example"], [{"case": "another"}])
    print("retrace_shard: GLES case plan and verdict checks passed")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", nargs="?", choices=("run",))
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--profile", choices=("retrace",))
    parser.add_argument("--backend", choices=("DirectGLES",))
    parser.add_argument("--transport", choices=("monolith",), default="monolith")
    parser.add_argument("--lane", default="")
    parser.add_argument("--shard", default="", help="N/M, for the report only")
    parser.add_argument("--build-dir", help="the directory ctest runs in")
    parser.add_argument("--result-dir", help="where verdicts, replay output and JUnit files go")
    parser.add_argument("--names", help="the cases, as a JSON list")
    parser.add_argument("--names-env", default="SHARD_NAMES", help="the variable holding the JSON list")
    parser.add_argument("--ctest", default="ctest")
    args = parser.parse_args(argv)
    if args.self_test:
        return self_test()
    if args.command != "run" or not (args.profile and args.backend and args.build_dir and args.result_dir):
        parser.error("run needs --profile, --backend, --build-dir and --result-dir")
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
