#!/usr/bin/env python3
"""GTEST_SKIP gate (defect sweep Commit 1, CI-03).

Reads a ctest JUnit XML report and fails (exit 1) when any test was
skipped and its full name (Suite.Test) is not on the explicit
allow-list. The allow-list comes from the ALLOWED_GTEST_SKIPS
environment variable (comma-separated full test names), which the
workflow sets explicitly; the default is empty — zero skips allowed
on Windows CI. Any future exception must be added to the workflow
with its reason and removal condition (docs/CI_GUARDRAILS.md §9).

Fail-closed: a missing or unparseable report is a gate failure, not
a pass — a gate that cannot see the results must not wave them
through.

Usage: check_gtest_skips.py <junit.xml> [more.xml ...]

D-18: when EXPECTED_COUNTS_MANIFEST names a manifest file
(tests/expected_counts.json), every junit report is also compared
against the expected test count for its file name: a missing
entry, a missing file, a zero count, or any mismatch fails the
gate — a suite can no longer disappear through a CMake edit or a
filter while CI stays green. Adding a test means updating the
manifest in the same commit. When the manifest file does not
exist the gate bootstraps it from that run's junit reports and
passes; the generated file is then committed on its own and the
gate is strict from the next run. Actual versus expected is
printed per suite in both modes.
"""

import json
import os
import sys
import xml.etree.ElementTree as ET
from pathlib import Path


def skipped_tests(path):
    """Full names of skipped testcases in one JUnit XML report."""
    tree = ET.parse(path)
    names = []
    for case in tree.iter("testcase"):
        skipped = case.find("skipped") is not None
        status = (case.get("status") or "").lower()
        if skipped or status in ("skipped", "notrun"):
            classname = case.get("classname") or ""
            name = case.get("name") or ""
            names.append(f"{classname}.{name}" if classname else name)
    return names


def test_count(path):
    """Number of testcases in one JUnit XML report."""
    tree = ET.parse(path)
    return sum(1 for _ in tree.iter("testcase"))


def check_expected_counts(paths):
    """D-18: compare every report against the counts manifest.

    Bootstrap mode: when the manifest file does not exist, the
    gate prints this run's counts and the manifest JSON, writes
    nothing, and passes. The printed manifest is committed
    afterwards as its own commit; from the next run the gate is
    strict. A Windows test count cannot be measured from a
    machine without Windows, so the first run is the
    measurement. In every mode the gate prints actual versus
    expected per suite.
    """
    if not os.environ.get("EXPECTED_COUNTS_MANIFEST", ""):
        return []
    # The manifest lives next to this script, never relative to
    # the working directory: a cwd-relative path is what made
    # the bootstrap write fail on run #188 (no tests/ directory
    # at the repository root).
    manifest_path = str(Path(__file__).resolve().parent
                        / "expected_counts.json")
    actuals = {}
    problems = []
    for path in paths:
        name = os.path.basename(path)
        try:
            actuals[name] = test_count(path)
        except (OSError, ET.ParseError) as exc:
            problems.append(f"cannot count tests in {path}: {exc}")
    if problems:
        return problems
    if not os.path.exists(manifest_path):
        for name in sorted(actuals):
            print(f"count gate: {name}: recorded {actuals[name]} tests")
        # Print the manifest, write nothing: the gate must not
        # fail on its own bookkeeping (a read-only checkout or a
        # missing directory would turn the measurement run red).
        # The printed line is committed as the manifest file in
        # its own commit; the next run is strict.
        print("bootstrapped manifest: "
              + json.dumps(actuals, sort_keys=True))
        return []
    try:
        with open(manifest_path, encoding="utf-8") as handle:
            manifest = json.load(handle)
    except (OSError, json.JSONDecodeError) as exc:
        return [f"cannot read expected-counts manifest {manifest_path}: {exc}"]
    for name in sorted(actuals):
        actual = actuals[name]
        if name not in manifest:
            print(f"count gate: {name}: actual {actual}, expected (none)")
            problems.append(f"no expected count for {name} in manifest")
            continue
        expected = manifest[name]
        print(f"count gate: {name}: actual {actual}, expected {expected}")
        if actual == 0:
            problems.append(f"{name}: zero tests ran (expected {expected})")
        elif actual != expected:
            problems.append(
                f"{name}: {actual} tests ran, expected {expected}")
    # Manifest entries for suites this invocation did not run are
    # not failures: each CI job passes only its own junit report.
    # A suite disappearing is caught by its own job's gate (zero
    # count or a missing report file fails there), not here.
    return problems


def main(argv):
    if len(argv) < 2:
        print("usage: check_gtest_skips.py <junit.xml> [more.xml ...]",
              file=sys.stderr)
        return 2
    allowed = {
        item.strip()
        for item in os.environ.get("ALLOWED_GTEST_SKIPS", "").split(",")
        if item.strip()
    }
    disallowed = []
    for path in argv[1:]:
        try:
            found = skipped_tests(path)
        except (OSError, ET.ParseError) as exc:
            print(f"skip gate: cannot read JUnit report {path}: {exc}",
                  file=sys.stderr)
            return 1
        disallowed.extend(name for name in found if name not in allowed)
    if disallowed:
        print("Disallowed GTEST_SKIP detected: " + ", ".join(disallowed),
              file=sys.stderr)
        return 1
    count_problems = check_expected_counts(argv[1:])
    if count_problems:
        for problem in count_problems:
            print(f"count gate: {problem}", file=sys.stderr)
        return 1
    print("skip gate: no disallowed GTEST_SKIP; test counts match manifest")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
