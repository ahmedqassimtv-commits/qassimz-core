#!/usr/bin/env python3
"""Unit tests for the base comparison in check_junit_counts.py (GATE-5).

The gate compares a run against the branch's own manifest, so a branch
that deletes tests and lowers the numbers used to pass. These tests pin
the base comparison: a lowered count, a removed suite, and a deleted
test source each fail unless the PR's added register text names the
removal.
"""
from __future__ import annotations

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))
import check_junit_counts  # noqa: E402

BASE = {
    "junit-linux-gcc-debug.xml": 1130,
    "junit-windows-msvc-debug.xml": 1579,
    "_portable_suites": ["Base", "CleanupHelper"],
}
HEAD_SAME = {
    "junit-linux-gcc-debug.xml": 1138,
    "junit-windows-msvc-debug.xml": 1588,
    "_portable_suites": ["Base", "CleanupHelper", "GpuDevice"],
}
EXPLAINED = (
    "| REG-999 | PR (`x`) | tests | removes "
    "engine/qcore-base/tests/test_scoped_temp_tree.cpp and the "
    "CleanupHelper suite because the helper moved; "
    "junit-linux-gcc-debug.xml drops accordingly |"
)


class CompareAgainstBaseTest(unittest.TestCase):
    def test_growth_passes(self) -> None:
        failures = check_junit_counts.compare_against_base(
            BASE, HEAD_SAME, [], ""
        )
        self.assertEqual(failures, [])

    def test_lowered_count_fails_and_names_both_numbers(self) -> None:
        head = dict(HEAD_SAME, **{"junit-linux-gcc-debug.xml": 1127})
        failures = check_junit_counts.compare_against_base(BASE, head, [], "")
        self.assertEqual(len(failures), 1)
        gate, target, base_state, branch_state = failures[0]
        self.assertEqual(gate, "base-count")
        self.assertEqual(target, "junit-linux-gcc-debug.xml")
        self.assertIn("1130", base_state)
        self.assertIn("1127", branch_state)

    def test_missing_manifest_entry_fails(self) -> None:
        head = {"_portable_suites": ["Base", "CleanupHelper"]}
        failures = check_junit_counts.compare_against_base(BASE, head, [], "")
        targets = [f[1] for f in failures]
        self.assertIn("junit-linux-gcc-debug.xml", targets)

    def test_removed_suite_fails(self) -> None:
        head = dict(HEAD_SAME, _portable_suites=["Base", "GpuDevice"])
        failures = check_junit_counts.compare_against_base(BASE, head, [], "")
        self.assertIn(("base-suite", "CleanupHelper"), [(f[0], f[1]) for f in failures])

    def test_deleted_test_source_fails_and_names_file(self) -> None:
        failures = check_junit_counts.compare_against_base(
            BASE,
            HEAD_SAME,
            ["engine/qcore-base/tests/test_scoped_temp_tree.cpp"],
            "",
        )
        self.assertEqual(len(failures), 1)
        self.assertEqual(failures[0][0], "base-test-file")
        self.assertEqual(
            failures[0][1], "engine/qcore-base/tests/test_scoped_temp_tree.cpp"
        )

    def test_deleted_non_test_file_passes(self) -> None:
        failures = check_junit_counts.compare_against_base(
            BASE, HEAD_SAME, ["docs/OLD_NOTES.md", "engine/qcore-base/src/x.cpp"], ""
        )
        self.assertEqual(failures, [])

    def test_explained_deletion_and_lowering_pass(self) -> None:
        head = {
            "junit-linux-gcc-debug.xml": 1127,
            "junit-windows-msvc-debug.xml": 1579,
            "_portable_suites": ["Base"],
        }
        failures = check_junit_counts.compare_against_base(
            BASE,
            head,
            ["engine/qcore-base/tests/test_scoped_temp_tree.cpp"],
            EXPLAINED,
        )
        self.assertEqual(failures, [])

    def test_name_without_removal_word_does_not_explain(self) -> None:
        failures = check_junit_counts.compare_against_base(
            BASE,
            HEAD_SAME,
            ["engine/qcore-base/tests/test_scoped_temp_tree.cpp"],
            "| REG-999 | touches test_scoped_temp_tree.cpp |",
        )
        self.assertEqual(len(failures), 1)

    def test_failed_diff_is_a_hard_failure_not_an_empty_list(self) -> None:
        # A git diff that cannot run (here: a ref that does not exist)
        # must fail the gate with the command's stderr, never read as
        # "no deleted files".
        with self.assertRaises(RuntimeError) as ctx:
            check_junit_counts._git_deleted_paths(
                "refs/heads/does-not-exist-xyz", "HEAD"
            )
        self.assertIn("git diff", str(ctx.exception))
        failures = check_junit_counts.check_against_base(
            "refs/heads/does-not-exist-xyz", "HEAD", HEAD_SAME
        )
        # The base manifest read fails first for a bogus ref, which is
        # also a hard failure; either way the gate must not pass.
        self.assertTrue(failures)

    def test_failed_diff_with_readable_base_manifest_fails(self) -> None:
        # Base manifest readable (HEAD) but the head ref bogus: the diff
        # failure must surface as a base-diff failure carrying stderr.
        failures = check_junit_counts.check_against_base(
            "HEAD", "refs/heads/does-not-exist-xyz", HEAD_SAME
        )
        self.assertEqual(len(failures), 1)
        self.assertEqual(failures[0][0], "base-diff")
        self.assertIn("failed", failures[0][3])

    def _make_repo(self) -> tuple[Path, str, str, str]:
        """A hermetic repo: base commit, a child, and a sibling branch.

        Returns (repo, base_sha, child_sha, sibling_sha). CI checkouts
        are shallow, so HEAD~1 does not exist there; these tests must
        not depend on the depth of the checkout running them.
        """
        import subprocess as _sp
        import tempfile as _tf

        repo = Path(_tf.mkdtemp(prefix="gate-test-"))
        self.addCleanup(lambda: __import__("shutil").rmtree(repo, ignore_errors=True))

        def git(*args: str) -> str:
            proc = _sp.run(
                ["git", "-C", str(repo), *args],
                capture_output=True, text=True, check=True,
            )
            return proc.stdout.strip()

        git("init", "-q", "-b", "main")
        git("config", "user.email", "gate-test@example.invalid")
        git("config", "user.name", "gate test")
        manifest = repo / ".github" / "scripts" / "expected_counts.json"
        manifest.parent.mkdir(parents=True)
        import json as _json

        manifest.write_text(_json.dumps(HEAD_SAME), encoding="utf-8")
        git("add", "-A")
        git("commit", "-qm", "base")
        base_sha = git("rev-parse", "HEAD")
        (repo / "child.txt").write_text("child", encoding="utf-8")
        git("add", "-A")
        git("commit", "-qm", "child")
        child_sha = git("rev-parse", "HEAD")
        git("checkout", "-qb", "sibling", base_sha)
        (repo / "sibling.txt").write_text("sibling", encoding="utf-8")
        git("add", "-A")
        git("commit", "-qm", "sibling")
        sibling_sha = git("rev-parse", "HEAD")
        return repo, base_sha, child_sha, sibling_sha

    def _in_repo(self, repo: Path):
        import contextlib
        import os

        @contextlib.contextmanager
        def _ctx():
            old = os.getcwd()
            os.chdir(repo)
            try:
                yield
            finally:
                os.chdir(old)

        return _ctx()

    def test_stale_branch_fails_only_on_staleness(self) -> None:
        # Head diverged from base (sibling of base's child): the gate
        # must report staleness alone, not lowered counts or deletions
        # the author never made.
        repo, _base, child_sha, sibling_sha = self._make_repo()
        with self._in_repo(repo):
            failures = check_junit_counts.check_against_base(
                child_sha, sibling_sha, HEAD_SAME
            )
        self.assertEqual(len(failures), 1)
        gate, _target, _base_state, branch_state = failures[0]
        self.assertEqual(gate, "base-stale")
        self.assertIn("commits behind base", branch_state)
        self.assertIn("rebase before merging", branch_state)
        self.assertIn("not deletions", branch_state)

    def test_rebased_branch_runs_comparisons_and_passes(self) -> None:
        # Base is an ancestor of head (the post-rebase shape): the
        # comparisons run, and an unchanged manifest passes them.
        repo, base_sha, child_sha, _sibling = self._make_repo()
        with self._in_repo(repo):
            failures = check_junit_counts.check_against_base(
                base_sha, child_sha, HEAD_SAME
            )
            self.assertEqual(failures, [])
            # Prove the comparisons ran rather than being skipped on the
            # way to that clean result: the same two refs with one count
            # lowered must fail as a base-count naming that report.
            lowered = dict(HEAD_SAME)
            report = "junit-linux-gcc-debug.xml"
            lowered[report] = HEAD_SAME[report] - 1
            failures = check_junit_counts.check_against_base(
                base_sha, child_sha, lowered
            )
        self.assertEqual(len(failures), 1)
        self.assertEqual(failures[0][0], "base-count")
        self.assertEqual(failures[0][1], report)

    def test_unrelated_history_says_why_it_could_not_compute(self) -> None:
        # Two roots with no common ancestor: git merge-base exits 1 and
        # prints nothing, which surfaced in CI as an unexplained gate
        # failure. The gate must name the reason.
        import subprocess as _sp

        repo, _base, _child, _sibling = self._make_repo()
        identity = [
            "-c", "user.name=gate test",
            "-c", "user.email=gate-test@example.invalid",
        ]
        _sp.run(
            ["git", "-C", str(repo), *identity, "checkout", "-q", "--orphan", "other"],
            capture_output=True, text=True, check=True,
        )
        (repo / "other.txt").write_text("other", encoding="utf-8")
        _sp.run(
            ["git", "-C", str(repo), *identity, "add", "-A"],
            capture_output=True, text=True, check=True,
        )
        _sp.run(
            ["git", "-C", str(repo), *identity, "commit", "-qm", "other root"],
            capture_output=True, text=True, check=True,
        )
        other_root = _sp.run(
            ["git", "-C", str(repo), "rev-parse", "HEAD"],
            capture_output=True, text=True, check=True,
        ).stdout.strip()
        with self._in_repo(repo):
            failures = check_junit_counts.check_against_base(
                other_root, _child, HEAD_SAME
            )
        self.assertEqual(len(failures), 1)
        self.assertEqual(failures[0][0], "base-diff")
        self.assertIn("no common ancestor", failures[0][3])


class HopReportEchoTest(unittest.TestCase):
    """The probe's report file beside the JUnit is echoed into the log.

    The probe writes its hop numbers to a file because neither capture path is
    dependable: cut at a per-testcase budget inside the shared gtest binary, and
    present or absent run to run from the standalone binary. Planted here so the
    echo cannot silently stop working - which is what the first version of the
    stdout echo did.
    """

    def _run(self, files: dict[str, str]) -> str:
        with tempfile.TemporaryDirectory() as tmp:
            junit = Path(tmp) / "junit-x.xml"
            junit.write_text(
                '<testsuite name="s" tests="1"><testcase name="t" classname="t"/>'
                "</testsuite>",
                encoding="utf-8",
            )
            for name, text in files.items():
                (Path(tmp) / name).write_text(text, encoding="utf-8")
            buffer = io.StringIO()
            with contextlib.redirect_stdout(buffer):
                check_junit_counts.echo_hop_report(junit)
            return buffer.getvalue()

    def test_report_beside_the_junit_is_echoed(self) -> None:
        out = self._run({
            "hop-probe.txt": "MEASURE hop environment created elapsed_ms=0 step_ms=0\n"
            "MEASURE hop-summary last=navigation completed elapsed_ms=812 state=2 hops=6\n",
        })
        self.assertIn("measurement hop-probe: MEASURE hop environment created", out)
        self.assertIn("elapsed_ms=812", out)

    def test_missing_report_prints_nothing(self) -> None:
        self.assertEqual(self._run({}), "")



class TeardownCloseReportEchoTest(unittest.TestCase):
    """The webview close's own duration reaches the log.

    ctest's --output-junit drops gtest properties, so the number cannot travel
    as a RecordProperty: measured on a two-test binary, the gtest XML carries
    <properties> and the junit ctest writes has none. The test writes a file
    beside the JUnit instead, and this echo is what puts it in the job log.
    Planted so the echo cannot silently stop working.
    """

    def _run(self, files: dict[str, str]) -> str:
        with tempfile.TemporaryDirectory() as tmp:
            junit = Path(tmp) / "junit-x.xml"
            junit.write_text(
                '<testsuite name="s" tests="1"><testcase name="t" classname="t"/>'
                "</testsuite>",
                encoding="utf-8",
            )
            for name, text in files.items():
                (Path(tmp) / name).write_text(text, encoding="utf-8")
            buffer = io.StringIO()
            with contextlib.redirect_stdout(buffer):
                check_junit_counts.echo_teardown_close_report(junit)
            return buffer.getvalue()

    def test_close_report_beside_the_junit_is_echoed(self) -> None:
        out = self._run({
            "teardown-close.txt": "MEASURE teardown-close step=webview_close "
            "elapsed_ms=1234\n",
        })
        self.assertIn("measurement teardown-close: MEASURE teardown-close", out)
        self.assertIn("elapsed_ms=1234", out)
        self.assertIn("step=webview_close", out)

    def test_missing_close_report_prints_nothing(self) -> None:
        self.assertEqual(self._run({}), "")


class EchoMeasurementsTest(unittest.TestCase):
    """A measurement a test prints must reach the job log, not just a page.

    ctest --output-on-failure hides a passing test's stdout and the JUnit report
    is not uploaded, so the echo is the only thing that carries a number like
    nav_ms into the log. Planted here because the gate that would have hidden it
    is the same gate.
    """

    def _echo(self, system_out: str) -> str:
        report = (
            '<?xml version="1.0" encoding="UTF-8"?>\n'
            '<testsuite name="s" tests="1" failures="0">\n'
            '<testcase name="spike-dcomp-webview" classname="spike" time="4.9">\n'
            f"<system-out>{system_out}</system-out>\n"
            "</testcase>\n</testsuite>\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "junit.xml"
            path.write_text(report, encoding="utf-8")
            buffer = io.StringIO()
            with contextlib.redirect_stdout(buffer):
                check_junit_counts.echo_measurements(path)
            return buffer.getvalue()

    def test_measurement_line_is_echoed_with_its_test_name(self) -> None:
        out = self._echo(
            "SPIKE-RESULT navigation=1 nav_ms=612.0 nav_budget_ms=30000 "
            "frames=240\n"
        )
        self.assertIn("measurement spike-dcomp-webview: SPIKE-RESULT", out)
        self.assertIn("nav_ms=612.0", out)

    def test_failure_line_is_echoed_too(self) -> None:
        out = self._echo("SPIKE-FAIL navigation did not complete within 30s\n")
        self.assertIn("measurement spike-dcomp-webview: SPIKE-FAIL", out)

    def test_ordinary_output_is_not_echoed(self) -> None:
        out = self._echo("Running 41 tests\nall good\n")
        self.assertEqual(out, "")

    def test_missing_system_out_prints_nothing(self) -> None:
        report = (
            '<testsuite name="s" tests="1"><testcase name="t" classname="t"/>'
            "</testsuite>"
        )
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "junit.xml"
            path.write_text(report, encoding="utf-8")
            buffer = io.StringIO()
            with contextlib.redirect_stdout(buffer):
                check_junit_counts.echo_measurements(path)
            self.assertEqual(buffer.getvalue(), "")


if __name__ == "__main__":
    unittest.main()
