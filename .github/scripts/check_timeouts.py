#!/usr/bin/env python3
"""D-17 gate: no unbounded waits in CI.

Modes:
  ctest <build_dir>   run `ctest --show-only=json-v1` in the build
                      dir and fail when any test lacks a TIMEOUT
                      property (or has a non-positive one).
  ci <ci.yml>         fail when any job in the workflow lacks
                      timeout-minutes.

Stdlib only. Exit 0 = clean, 1 = violation, 2 = usage/IO error.
"""

import json
import re
import subprocess
import sys


def check_ctest(build_dir):
    proc = subprocess.run(
        ["ctest", "--test-dir", build_dir, "--show-only=json-v1"],
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        print(f"check_timeouts: ctest failed in {build_dir}: {proc.stderr.strip()}")
        return 2
    try:
        data = json.loads(proc.stdout)
    except json.JSONDecodeError as exc:
        print(f"check_timeouts: ctest JSON unparsable: {exc}")
        return 2
    tests = data.get("tests", [])
    if not tests:
        print("check_timeouts: zero tests discovered")
        return 1
    missing = []
    for test in tests:
        props = {p.get("name"): p.get("value") for p in test.get("properties", [])}
        timeout = props.get("TIMEOUT")
        if timeout is None or float(timeout) <= 0:
            missing.append(test.get("name", "<unnamed>"))
    if missing:
        for name in missing:
            print(f"check_timeouts: test without TIMEOUT: {name}")
        return 1
    print(f"check_timeouts: all {len(tests)} tests carry TIMEOUT")
    return 0


def check_ci(path):
    try:
        text = open(path, encoding="utf-8").read()
    except OSError as exc:
        print(f"check_timeouts: cannot read {path}: {exc}")
        return 2
    jobs_section = text.split("\njobs:", 1)
    if len(jobs_section) != 2:
        print("check_timeouts: no jobs: section found")
        return 2
    body = jobs_section[1]
    job_pattern = re.compile(r"^  ([A-Za-z0-9_-]+):\s*$", re.MULTILINE)
    starts = [(m.group(1), m.start()) for m in job_pattern.finditer(body)]
    if not starts:
        print("check_timeouts: no jobs found")
        return 2
    # Job-level keys sit at exactly four spaces of indentation
    # (job names at two, step keys deeper). A step-level
    # timeout-minutes must not satisfy the job-level gate: the
    # job's wall-clock cap is what D-17 protects.
    job_timeout = re.compile(
        r"^    timeout-minutes:\s*[1-9][0-9]*\s*(?:#.*)?$", re.MULTILINE)
    missing = []
    for index, (name, start) in enumerate(starts):
        end = starts[index + 1][1] if index + 1 < len(starts) else len(body)
        if not job_timeout.search(body[start:end]):
            missing.append(name)
    if missing:
        for name in missing:
            print(f"check_timeouts: job without timeout-minutes: {name}")
        return 1
    print(f"check_timeouts: all {len(starts)} jobs carry timeout-minutes")
    return 0


def check_non_required(path):
    """GATE-6: enforce that tidy-next.yml stays non-required and warn-only.

    Fails if:
      - the workflow triggers on pull_request, pull_request_target, or push,
      - any job lacks job-level `continue-on-error: true`.
    """
    try:
        text = open(path, encoding="utf-8").read()
    except OSError as exc:
        print(f"::error::check_timeouts: cannot read {path}: {exc}")
        return 2
    on_section = text.split("\njobs:", 1)[0]
    forbidden_triggers = re.findall(
        r"^\s*(pull_request|pull_request_target|push)\s*:", on_section, re.MULTILINE
    )
    if forbidden_triggers:
        triggers = ", ".join(sorted(set(forbidden_triggers)))
        print(
            f"::error file={path}::check_timeouts: non-required workflow "
            f"{path} must not trigger on {triggers}"
        )
        return 1
    jobs_section = text.split("\njobs:", 1)
    if len(jobs_section) != 2:
        print(f"::error file={path}::check_timeouts: no jobs: section in {path}")
        return 2
    body = jobs_section[1]
    job_pattern = re.compile(r"^  ([A-Za-z0-9_-]+):\s*$", re.MULTILINE)
    starts = [(m.group(1), m.start()) for m in job_pattern.finditer(body)]
    if not starts:
        print(f"::error file={path}::check_timeouts: no jobs found in {path}")
        return 2
    job_coe = re.compile(
        r"^    continue-on-error:\s*true\s*(?:#.*)?$", re.MULTILINE
    )
    missing = []
    for index, (name, start) in enumerate(starts):
        end = starts[index + 1][1] if index + 1 < len(starts) else len(body)
        if not job_coe.search(body[start:end]):
            missing.append(name)
    if missing:
        for name in missing:
            print(
                f"::error file={path}::check_timeouts: non-required job '{name}' "
                f"in {path} must set continue-on-error: true"
            )
        return 1
    print(
        f"check_timeouts: {path} verified non-required "
        f"({len(starts)} job(s), continue-on-error: true, no PR/push triggers)"
    )
    return 0


def main(argv):
    if len(argv) != 3 or argv[1] not in ("ctest", "ci", "non-required"):
        print(
            "usage: check_timeouts.py <ctest|ci|non-required> <path>",
            file=sys.stderr,
        )
        return 2
    if argv[1] == "ctest":
        return check_ctest(argv[2])
    if argv[1] == "non-required":
        return check_non_required(argv[2])
    return check_ci(argv[2])


if __name__ == "__main__":
    sys.exit(main(sys.argv))
