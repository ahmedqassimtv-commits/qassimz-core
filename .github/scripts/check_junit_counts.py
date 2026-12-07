#!/usr/bin/env python3
"""GATE-5: per-suite and non-empty binary JUnit count gate.

Checks every JUnit XML report against the counts manifest
(EXPECTED_COUNTS_MANIFEST, default .github/scripts/expected_counts.json):
  1. Total test count must match manifest[<basename>] and be > 0.
  2. Every <testsuite> element must have tests > 0, and every discovered
     test binary (when --build-dir is provided) must have > 0 executed
     tests in the JUnit XML.
  3. Every suite recorded in the manifest ("_portable_suites" and any
     per-report "_suites"[<basename>]) must still be present with >= 1
     executed test (prevents "delete 1 test + add 1 test" or silent
     suite disappearance).
  4. Emits GitHub Actions ::error:: annotations naming the exact failing
     gate, suite, binary, or test, and appends a Markdown table to
     $GITHUB_STEP_SUMMARY.

Stdlib only. Exit 0 = pass, 1 = gate failure, 2 = usage error.
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import xml.etree.ElementTree as ET
from collections import Counter
from pathlib import Path


def parse_junit(path: Path) -> tuple[int, Counter[str], list[str], list[str]]:
    """Return (total, suite_counts, empty_xml_suites, failed_tests)."""
    tree = ET.parse(path)
    root = tree.getroot()

    empty_xml_suites: list[str] = []
    suite_elements = list(root.iter("testsuite"))
    if root.tag == "testsuite" and root not in suite_elements:
        suite_elements.insert(0, root)
    for elem in suite_elements:
        tests_attr = elem.get("tests")
        if tests_attr is not None:
            try:
                if int(tests_attr) == 0:
                    empty_xml_suites.append(elem.get("name") or "<unnamed>")
            except ValueError:
                pass

    suite_counts: Counter[str] = Counter()
    failed_tests: list[str] = []
    total = 0
    for case in root.iter("testcase"):
        total += 1
        raw_name = case.get("name") or ""
        classname = case.get("classname") or ""
        full_name = raw_name if "." in raw_name else (
            f"{classname}.{raw_name}" if classname else raw_name
        )
        suite = full_name.split(".", 1)[0] if "." in full_name else (
            classname or raw_name or "<unnamed>"
        )
        suite_counts[suite] += 1
        if case.find("failure") is not None or case.find("error") is not None:
            failed_tests.append(full_name or "<unnamed>")
    return total, suite_counts, empty_xml_suites, failed_tests


def check_ctest_binaries(
    build_dir: Path, executed_tests: set[str]
) -> list[tuple[str, str, str, str]]:
    """Verify every CTest-registered test binary ran >= 1 test."""
    rows: list[tuple[str, str, str, str]] = []
    proc = subprocess.run(
        ["ctest", "--test-dir", str(build_dir), "--show-only=json-v1"],
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        rows.append((
            "binary-non-empty",
            str(build_dir),
            "ctest json-v1",
            f"ctest failed: {proc.stderr.strip()}",
        ))
        return rows
    try:
        data = json.loads(proc.stdout)
    except json.JSONDecodeError as exc:
        rows.append((
            "binary-non-empty",
            str(build_dir),
            "valid ctest json",
            f"parse error: {exc}",
        ))
        return rows

    by_binary: dict[str, list[str]] = {}
    for test in data.get("tests", []):
        name = test.get("name") or ""
        cmd = test.get("command") or []
        binary = os.path.basename(cmd[0]) if cmd else "<unknown-binary>"
        by_binary.setdefault(binary, []).append(name)

    if not by_binary:
        rows.append(("binary-non-empty", str(build_dir), ">= 1 binary", "0 binaries"))
        return rows

    for binary, test_names in sorted(by_binary.items()):
        ran = sum(1 for t in test_names if t in executed_tests)
        if ran == 0:
            rows.append((
                "binary-non-empty",
                binary,
                f">= 1 of {len(test_names)}",
                "0 executed",
            ))
    return rows


def collect_executed_test_names(path: Path) -> set[str]:
    tree = ET.parse(path)
    names: set[str] = set()
    for case in tree.iter("testcase"):
        raw_name = case.get("name") or ""
        if raw_name:
            names.add(raw_name)
    return names


def write_step_summary(
    report_lines: list[str], failures: list[tuple[str, str, str, str]]
) -> None:
    summary_path = os.environ.get("GITHUB_STEP_SUMMARY", "")
    if not summary_path:
        return
    out: list[str] = ["## JUnit Count & Suite Gate (GATE-5)", ""]
    for line in report_lines:
        out.append(f"- {line}")
    if failures:
        out.append("")
        out.append("| Gate | Target | Expected | Actual | Status |")
        out.append("|---|---|---|---|---|")
        for gate, target, expected, actual in failures:
            out.append(f"| `{gate}` | `{target}` | {expected} | {actual} | FAIL |")
    out.append("")
    try:
        with open(summary_path, "a", encoding="utf-8") as handle:
            handle.write("\n".join(out) + "\n")
    except OSError:
        pass


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        description="Per-suite and non-empty binary JUnit count gate (GATE-5)."
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        default=None,
        help="Optional CMake build directory to verify every CTest binary ran >= 1 test.",
    )
    parser.add_argument("reports", nargs="+", type=Path, help="JUnit XML report path(s).")
    args = parser.parse_args(argv[1:])

    manifest_env = os.environ.get(
        "EXPECTED_COUNTS_MANIFEST", ".github/scripts/expected_counts.json"
    )
    repo_root = Path(__file__).resolve().parents[2]
    manifest_path = repo_root / manifest_env

    failures: list[tuple[str, str, str, str]] = []
    report_lines: list[str] = []

    if not manifest_path.exists():
        msg = f"expected-counts manifest not found: {manifest_path}"
        print(f"::error::check_junit_counts: {msg}", file=sys.stderr)
        failures.append(("manifest", str(manifest_path), "exists", "missing"))
        write_step_summary(report_lines, failures)
        return 1

    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        msg = f"cannot parse manifest {manifest_path}: {exc}"
        print(f"::error::check_junit_counts: {msg}", file=sys.stderr)
        failures.append(("manifest", str(manifest_path), "valid JSON", str(exc)))
        write_step_summary(report_lines, failures)
        return 1

    portable_suites: list[str] = list(manifest.get("_portable_suites", []))
    per_report_suites: dict[str, list[str]] = dict(manifest.get("_suites", {}))

    for report in args.reports:
        name = report.name
        if not report.exists():
            msg = f"JUnit report missing: {report}"
            print(f"::error::check_junit_counts: {msg}", file=sys.stderr)
            failures.append(("junit-exists", name, "present", "missing"))
            continue
        try:
            total, suite_counts, empty_xml_suites, failed_tests = parse_junit(report)
        except (OSError, ET.ParseError) as exc:
            msg = f"cannot parse JUnit report {report}: {exc}"
            print(f"::error::check_junit_counts: {msg}", file=sys.stderr)
            failures.append(("junit-parse", name, "valid XML", str(exc)))
            continue

        expected_total = manifest.get(name)
        if not isinstance(expected_total, int):
            msg = f"no integer expected count for {name} in {manifest_env}"
            print(f"::error::check_junit_counts: {msg}", file=sys.stderr)
            failures.append(("total-count", name, "manifest entry", "missing"))
        else:
            print(f"count gate: {name}: actual {total}, expected {expected_total}")
            if total == 0:
                print(
                    f"::error::check_junit_counts: {name} ran 0 tests (expected {expected_total})",
                    file=sys.stderr,
                )
                failures.append(("total-count", name, str(expected_total), "0"))
            elif total != expected_total:
                print(
                    f"::error::check_junit_counts: {name} ran {total} tests, expected {expected_total}",
                    file=sys.stderr,
                )
                failures.append(("total-count", name, str(expected_total), str(total)))

        for empty_suite in empty_xml_suites:
            print(
                f"::error::check_junit_counts: {name} testsuite '{empty_suite}' reported 0 tests",
                file=sys.stderr,
            )
            failures.append(("suite-non-empty", f"{name}:{empty_suite}", ">= 1", "0"))

        for failed in failed_tests:
            print(
                f"::error::check_junit_counts: failing test in {name}: {failed}",
                file=sys.stderr,
            )
            failures.append(("test-pass", f"{name}:{failed}", "pass", "failed"))

        required_suites = sorted(
            set(portable_suites) | set(per_report_suites.get(name, []))
        )
        for req_suite in required_suites:
            if suite_counts.get(req_suite, 0) == 0:
                print(
                    f"::error::check_junit_counts: suite '{req_suite}' disappeared from {name}",
                    file=sys.stderr,
                )
                failures.append(("suite-present", f"{name}:{req_suite}", ">= 1 test", "0 (missing)"))

        if args.build_dir is not None:
            executed = collect_executed_test_names(report)
            bin_failures = check_ctest_binaries(args.build_dir, executed)
            for gate, target, exp, act in bin_failures:
                print(
                    f"::error::check_junit_counts: {gate} failed for {target} (expected {exp}, actual {act})",
                    file=sys.stderr,
                )
                failures.append((gate, target, exp, act))

        report_lines.append(
            f"`{name}`: {total} tests across {len(suite_counts)} suites "
            f"(expected total: {expected_total})"
        )

    write_step_summary(report_lines, failures)
    if failures:
        return 1
    print(
        f"junit count gate: OK ({len(args.reports)} report(s), all totals, suites, and binaries verified)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
