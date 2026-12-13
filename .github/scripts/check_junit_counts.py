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


# Lines a test prints that are meant to justify a decision later. ctest runs
# with --output-on-failure, so a passing test's stdout is captured and dropped,
# and the JUnit report is not uploaded as an artifact - which leaves a
# measurement visible only in $GITHUB_STEP_SUMMARY, a page nobody reads when a
# budget is being re-derived. The gate therefore echoes these lines into the job
# log, passing or failing. Add a prefix here when a new instrument is added.
MEASUREMENT_PREFIXES = ("SPIKE-RESULT", "SPIKE-FAIL", "MEASURE ")


def echo_measurements(path: Path) -> None:
    """Echo a report's measurement lines into the job log, tagged by test."""
    try:
        root = ET.parse(path).getroot()
    except (OSError, ET.ParseError):
        return
    for case in root.iter("testcase"):
        captured = case.find("system-out")
        if captured is None or not captured.text:
            continue
        name = case.get("name") or "<unnamed>"
        for line in captured.text.splitlines():
            stripped = line.strip()
            if stripped.startswith(MEASUREMENT_PREFIXES):
                print(f"measurement {name}: {stripped}")


# The startup-hop probe writes its numbers to this file beside the JUnit report.
# It cannot rely on the report's own capture: the same lines printed from the
# shared gtest binary arrive cut at a per-testcase character budget, and from the
# standalone probe binary the JUnit carried one of them on one run and none on
# the next, with the test passing both times. A number that arrives sometimes is
# not an instrument, so the probe writes a file and the gate echoes it.
HOP_REPORT_NAME = "hop-probe.txt"


def echo_hop_report(junit_path: Path) -> None:
    """Echo a hop-probe report that sits beside the JUnit report, if any."""
    try:
        text = (junit_path.parent / HOP_REPORT_NAME).read_text(
            encoding="utf-8", errors="replace"
        )
    except OSError:
        return
    for line in text.splitlines():
        stripped = line.strip()
        if stripped:
            print(f"measurement hop-probe: {stripped}")


TEARDOWN_CLOSE_REPORT_NAME = "teardown-close.txt"


def echo_teardown_close_report(junit_path: Path) -> None:
    """Echo a teardown-close report that sits beside the JUnit report, if any.

    The webview close's own duration, written by the teardown test. A gtest
    property would be the natural carrier and ctest's --output-junit drops
    properties, so the test writes a file here instead - the same route as the
    hop probe's report. An absent file is not an error: the test only runs on
    the Windows legs, and a Linux leg has nothing to say.
    """
    try:
        text = (junit_path.parent / TEARDOWN_CLOSE_REPORT_NAME).read_text(
            encoding="utf-8", errors="replace"
        )
    except OSError:
        return
    for line in text.splitlines():
        stripped = line.strip()
        if stripped:
            print(f"measurement teardown-close: {stripped}")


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


def _git_show(ref: str, path: str) -> str | None:
    proc = subprocess.run(
        ["git", "show", f"{ref}:{path}"], capture_output=True, text=True
    )
    return proc.stdout if proc.returncode == 0 else None


def _git_deleted_paths(base_ref: str, head_ref: str) -> list[str]:
    # Tree-to-tree (two-dot), not merge-base: a branch cut before a test
    # file landed on the base does not "delete" it in a three-dot diff,
    # yet its tree lacks the file and a squash/rebase merge would drop
    # it. The gate cares about the head tree versus the base tree.
    proc = subprocess.run(
        ["git", "diff", "--name-only", "--diff-filter=D", "--no-renames",
         base_ref, head_ref],
        capture_output=True, text=True,
    )
    if proc.returncode != 0:
        # A diff that cannot run proves nothing about deletions; passing
        # here would be the exact failure this gate exists to prevent.
        raise RuntimeError(
            f"git diff {base_ref} {head_ref} failed "
            f"(exit {proc.returncode}): {proc.stderr.strip()}"
        )
    return [line.strip() for line in proc.stdout.splitlines() if line.strip()]


def _added_register_text(base_ref: str, head_ref: str) -> str:
    """Register lines this PR adds (present at head, absent at base)."""
    head_text = _git_show(head_ref, "docs/ENGINE_CHANGE_REGISTER.md") or ""
    base_text = _git_show(base_ref, "docs/ENGINE_CHANGE_REGISTER.md") or ""
    base_lines = set(base_text.splitlines())
    return "\n".join(
        line for line in head_text.splitlines() if line not in base_lines
    )


def _explained(name: str, added_register_text: str) -> bool:
    """A removal is explained when the PR's added register text names it
    (report basename, suite name, or file path/basename) and states a
    removal (the word 'remov' in the same added text)."""
    if not added_register_text:
        return False
    lowered = added_register_text.lower()
    named = name.lower() in lowered or Path(name).name.lower() in lowered
    return named and "remov" in lowered


def _is_test_source(path: str) -> bool:
    parts = Path(path).parts
    name = Path(path).name
    if Path(path).suffix not in {".cpp", ".cc", ".cxx", ".hpp", ".h"}:
        return False
    return (
        "tests" in parts
        or name.startswith("test_")
        or name.endswith(("_test.cpp", "_test.cc", "_test.cxx"))
    )


def compare_against_base(
    base_manifest: dict,
    head_manifest: dict,
    deleted_paths: list[str],
    added_register_text: str,
) -> list[tuple[str, str, str, str]]:
    """Fail when the branch lowers a count or deletes a test source that
    the base has, unless the PR's register row names the removal.

    Each failure is (gate, target, base_state, branch_state) and the
    caller prints all four, so the message names the file or suite and
    both sides' numbers.
    """
    failures: list[tuple[str, str, str, str]] = []

    for report, base_total in sorted(base_manifest.items()):
        if not isinstance(base_total, int):
            continue
        head_total = head_manifest.get(report)
        if not isinstance(head_total, int):
            failures.append((
                "base-count", report, f"base {base_total}", "branch entry missing",
            ))
        elif head_total < base_total and not _explained(report, added_register_text):
            failures.append((
                "base-count", report,
                f"base {base_total}", f"branch {head_total}",
            ))

    base_suites = set(base_manifest.get("_portable_suites", []))
    for suites in base_manifest.get("_suites", {}).values():
        base_suites |= set(suites)
    head_suites = set(head_manifest.get("_portable_suites", []))
    for suites in head_manifest.get("_suites", {}).values():
        head_suites |= set(suites)
    for suite in sorted(base_suites - head_suites):
        if not _explained(suite, added_register_text):
            failures.append((
                "base-suite", suite, "present in base", "absent in branch",
            ))

    for path in sorted(deleted_paths):
        if _is_test_source(path) and not _explained(path, added_register_text):
            failures.append((
                "base-test-file", path, "present in base", "deleted in branch",
            ))
    return failures


def _is_shallow_repository() -> bool:
    proc = subprocess.run(
        ["git", "rev-parse", "--is-shallow-repository"],
        capture_output=True,
        text=True,
    )
    return proc.returncode == 0 and proc.stdout.strip() == "true"


def _why_it_failed(
    args: list[str], proc: "subprocess.CompletedProcess[str]"
) -> str:
    """Explain a git failure instead of reporting empty stderr.

    A shallow clone cannot answer a merge base, because there is no
    ancestry to walk, and git says so only by exiting 1 with nothing on
    stderr - which reads as an unexplained gate failure. Two unrelated
    roots fail the same way. Both are named here.
    """
    command = " ".join(args)
    detail = proc.stderr.strip()
    if _is_shallow_repository():
        return (
            f"cannot compute a merge base in a shallow clone: {command} "
            f"failed (exit {proc.returncode}): {detail or 'no stderr'}"
        )
    if not detail and "merge-base" in args:
        return (
            f"no common ancestor between {args[2]} and {args[3]}: "
            f"{command} failed (exit {proc.returncode}) with no stderr"
        )
    return f"{command} failed (exit {proc.returncode}): {detail}"


def _git_merge_base(base_ref: str, head_ref: str) -> tuple[str, str, int]:
    """Return (base_sha, merge_base_sha, commits_behind).

    Raises RuntimeError with stderr when git cannot answer, so a broken
    git invocation fails the gate instead of reading as "up to date".
    """
    def _run(args: list[str]) -> str:
        proc = subprocess.run(args, capture_output=True, text=True)
        if proc.returncode != 0:
            raise RuntimeError(_why_it_failed(args, proc))
        return proc.stdout.strip()

    base_sha = _run(["git", "rev-parse", f"{base_ref}^{{commit}}"])
    merge_base = _run(["git", "merge-base", base_ref, head_ref])
    behind = int(_run(["git", "rev-list", "--count", f"{merge_base}..{base_sha}"]))
    return base_sha, merge_base, behind


def check_against_base(
    base_ref: str, head_ref: str, head_manifest: dict
) -> list[tuple[str, str, str, str]]:
    try:
        base_sha, merge_base, behind = _git_merge_base(base_ref, head_ref)
    except RuntimeError as exc:
        return [("base-diff", f"{base_ref}..{head_ref}", "git succeeds", str(exc))]
    if merge_base != base_sha:
        # The branch is behind the base. Files the base gained after the
        # branch point are absent from the head tree without having been
        # deleted by anyone, and counts the base raised since then read
        # as "lowered" against a manifest the author never touched.
        # Report staleness alone; the count and deletion comparisons run
        # only once the base is an ancestor, where they can be right.
        return [(
            "base-stale",
            head_ref,
            f"base {base_sha}",
            f"{behind} commits behind base {base_sha}; rebase before "
            "merging — files added on the base after the branch point "
            "are not deletions",
        )]
    base_text = _git_show(base_ref, ".github/scripts/expected_counts.json")
    if base_text is None:
        return [(
            "base-manifest", base_ref,
            "base expected_counts.json readable", "git show failed",
        )]
    try:
        base_manifest = json.loads(base_text)
    except json.JSONDecodeError as exc:
        return [("base-manifest", base_ref, "valid JSON", str(exc))]
    try:
        deleted_paths = _git_deleted_paths(base_ref, head_ref)
    except RuntimeError as exc:
        return [("base-diff", f"{base_ref}..{head_ref}", "git diff succeeds", str(exc))]
    return compare_against_base(
        base_manifest,
        head_manifest,
        deleted_paths,
        _added_register_text(base_ref, head_ref),
    )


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
    parser.add_argument(
        "--base-ref",
        default=os.environ.get("COUNT_GATE_BASE_REF", ""),
        help="Git ref of the base branch. When set, the branch's manifest "
        "and test sources are compared against the base: a lowered count, "
        "a removed suite, or a deleted test source fails unless the PR's "
        "register row names the removal.",
    )
    parser.add_argument(
        "--head-ref",
        default="HEAD",
        help="Git ref of the branch head (default HEAD).",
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

    if args.base_ref:
        for gate, target, base_state, branch_state in check_against_base(
            args.base_ref, args.head_ref, manifest
        ):
            print(
                f"::error::check_junit_counts: {gate} failed for {target} "
                f"(base: {base_state}; branch: {branch_state})",
                file=sys.stderr,
            )
            failures.append((gate, target, base_state, branch_state))
        report_lines.append(
            f"base comparison against `{args.base_ref}`: "
            f"{'failed' if failures else 'OK'}"
        )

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

        # The measurement reaches the log before the count comparison, so a
        # report whose counts fail still carries the numbers it measured.
        echo_measurements(report)
        echo_hop_report(report)
        echo_teardown_close_report(report)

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
