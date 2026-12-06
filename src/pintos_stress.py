#!/usr/bin/env python3
"""Stress-test Pintos; keep a compact log and the worst full grade report.

Usage: python3 pintos_stress.py PROJECT NUM_TIMES

Requires Python 3.9+. 
Only one instance per OS user may run at a time, even across different Pintos 
projects. Each invocation creates a timestamped log by default. Use --log to 
resume an existing log, which skips attempted seeds. Use a fresh log after 
code changes.
"""

import argparse
from datetime import datetime, timezone
import fcntl
import os
from pathlib import Path
import random
import re
import subprocess
import sys
import tempfile
import time

TOTAL = re.compile(
    r"^\s*Total\s*:?\s*(\d+(?:\.\d+)?)\s*%?\s*/\s*"
    r"(\d+(?:\.\d+)?)\s*%?", re.IGNORECASE
)
START = re.compile(r"^=== Run with Jitter (\d+) ===$", re.MULTILINE)
SCORE = re.compile(r"^Run with Jitter \d+: ([0-9.eE+-]+)$", re.MULTILINE)


def acquire_lock():
    """Hold an OS lock for the process lifetime; crashes release it too."""
    path = Path(tempfile.gettempdir()) / f"pintos-stress-{os.getuid()}.lock"
    lock = path.open("a+")
    try:
        fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        lock.close()
        raise RuntimeError("Another Pintos stress runner is already running") from None
    except OSError:
        lock.close()
        raise
    # Do not unlink this file: that can allow concurrent locks on different
    # inodes. Its existence does not mean another process is running.
    return lock


def positive_int(value):
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("must be a positive integer")
    return number


def read_score(path):
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        match = TOTAL.match(line)
        if match:
            earned, possible = map(float, match.groups())
            if possible <= 0:
                raise ValueError(f"Invalid grade denominator in {path}")
            return earned / possible
    raise ValueError(f"No 'Total earned/possible' line found in {path}")


def run_make(project, log, name, arguments):
    command = ["make", *arguments]
    result = subprocess.run(
        command, cwd=project, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT
    )
    if result.returncode:
        log.write(f"make {name} exit status: {result.returncode}\n")
        log.flush()
    return result.returncode


def summarize_tests(project, log):
    build = project / "build"
    failed = []
    unknown = []
    results = sorted(path for path in build.rglob("*.result") if path.is_file())
    for path in results:
        lines = path.read_text(encoding="utf-8", errors="replace").strip().splitlines()
        verdict = lines[0].strip() if lines else ""
        name = path.relative_to(build).with_suffix("").as_posix()
        if re.match(r"^FAIL\b", verdict):
            failed.append(name)
        elif verdict != "PASS":
            unknown.append(name)
    if not results:
        log.write("Test results unavailable: no .result files found\n")
    else:
        log.write(f"Failed tests ({len(failed)}):\n" if failed else "Failed tests: none recorded\n")
        for name in failed:
            log.write(f"  {name}\n")
        if unknown:
            log.write("Unrecognized or incomplete test results:\n")
            for name in unknown:
                log.write(f"  {name}\n")
        print(f"  Failed tests: {len(failed)}" +
              (f"; incomplete/unrecognized: {len(unknown)}" if unknown else ""), flush=True)
    log.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("num_times", type=positive_int)
    parser.add_argument("--jobs", type=positive_int, default=8)
    parser.add_argument("--max-seed", type=positive_int, default=1000)
    parser.add_argument("--log", type=Path, help="Optional custom log file")
    args = parser.parse_args()
    project = args.project.expanduser().resolve()
    if not (project / "Makefile").is_file():
        parser.error(f"No Makefile in {project}")
    timestamp = datetime.now().astimezone().strftime("%Y-%m-%d_%H-%M-%S_%f")
    log_path = (args.log.expanduser().resolve() if args.log else
                project.parent / f"{project.name}_stress_{timestamp}.log")
    grade_path = project.parent / "grade"
    if log_path == grade_path:
        parser.error("The log cannot use the reserved grade file path")
    if log_path == project or project in log_path.parents:
        parser.error("Keep the log outside the project so make clean cannot delete it")

    existing = log_path.read_text(encoding="utf-8", errors="replace") if log_path.exists() else ""
    project_header = f"Pintos project: {project}\n"
    if existing and not existing.startswith(project_header):
        parser.error("Log belongs to another project or is not a log from this script")
    seen = {int(seed) for seed in START.findall(existing)}
    remaining = list(set(range(1, args.max_seed + 1)) - seen)
    if args.num_times > len(remaining):
        parser.error(f"Only {len(remaining)} unused seeds remain; request fewer runs, "
                     "increase --max-seed, or rename the old log")
    random.shuffle(remaining)
    worst = min((float(score) for score in SCORE.findall(existing)), default=float("inf"))
    # A fresh timestamped log starts a fresh campaign. When --log resumes the
    # same campaign, retain its saved worst grade if available.
    saved_worst = float("inf")
    campaign_line = f"Stress log: {log_path}"
    if grade_path.is_file():
        previous_grade = grade_path.read_text(encoding="utf-8", errors="replace")
        if campaign_line in previous_grade.splitlines():
            saved_worst = read_score(grade_path)
    had_error = False
    print(f"Log: {log_path}", flush=True)

    with log_path.open("a", encoding="utf-8") as log:
        if not existing:
            log.write(project_header)
        for index, seed in enumerate(remaining[:args.num_times], 1):
            started = time.monotonic()
            # Reserve the seed before running, including interrupted attempts.
            log.write(f"\n=== Run with Jitter {seed} ===\n")
            log.write(f"Started: {datetime.now(timezone.utc).isoformat()}\n")
            log.flush()
            print(f"Run {index}/{args.num_times}: jitter {seed}", flush=True)
            stop = False
            interrupted = False
            stage = "clean"
            try:
                for stage, arguments in (
                    ("clean", ["clean"]),
                    ("build", [f"-j{args.jobs}"]),
                    ("grade", ["grade", "SIMULATOR=--bochs", f"PINTOSOPTS=-j {seed}"]),
                ):
                    if stage == "grade":
                        (project / "build" / "grade").unlink(missing_ok=True)
                    code = run_make(project, log, stage, arguments)
                    if code and stage != "grade":
                        raise RuntimeError(f"make {stage} failed (exit status: {code})")
                score = read_score(project / "build" / "grade")
                if score < saved_worst:
                    report = (project / "build" / "grade").read_text(
                        encoding="utf-8", errors="replace"
                    )
                    temporary = grade_path.with_name("grade.tmp")
                    temporary.write_text(
                        f"Jitter Value: {seed}\n{campaign_line}\n" + report,
                        encoding="utf-8"
                    )
                    temporary.replace(grade_path)
                    saved_worst = score
                log.write(f"\nRun with Jitter {seed}: {score}\n")
                log.write(f"Score: {score:.2%}\n")
                worst = min(worst, score)
                print(f"  Score: {score:.2%}; exit status: {code}", flush=True)
                # Some grading Makefiles return nonzero for failed tests.
                # Keep the score and failed-test names; expose the return code.
                had_error |= code != 0
            except KeyboardInterrupt:
                log.write("\nStatus: interrupted\n")
                interrupted = True
            except (OSError, ValueError, RuntimeError) as exc:
                log.write(f"\nStatus: error: {exc}\n")
                print(f"  Error: {exc}", file=sys.stderr, flush=True)
                had_error = True
                stop = stage != "grade"
            finally:
                try:
                    if stage == "grade":
                        summarize_tests(project, log)
                except OSError as exc:
                    log.write(f"\nCould not read test results: {exc}\n")
                    print(f"Could not read test results: {exc}", file=sys.stderr)
                    had_error = True
                    stop = True
                log.write(f"\nElapsed: {time.monotonic() - started:.2f} seconds\n")
                log.write(f"=== End jitter {seed} ===\n")
                log.flush()
            if interrupted:
                print(f"Interrupted. Available summary saved in {log_path}")
                return 130
            if stop:
                print(f"Stopped. Inspect {log_path}", file=sys.stderr)
                return 1
    print(f"Finished. Log: {log_path}")
    if worst != float("inf"):
        print(f"Worst observed score: {worst:.2%}")
        print(f"Worst full grade report: {grade_path}")
    return 1 if had_error else 0


if __name__ == "__main__":
    try:
        with acquire_lock():
            sys.exit(main())
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        sys.exit(1)