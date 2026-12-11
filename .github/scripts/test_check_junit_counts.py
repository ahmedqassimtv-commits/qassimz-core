#!/usr/bin/env python3
"""Unit tests for the base comparison in check_junit_counts.py (GATE-5).

The gate compares a run against the branch's own manifest, so a branch
that deletes tests and lowers the numbers used to pass. These tests pin
the base comparison: a lowered count, a removed suite, and a deleted
test source each fail unless the PR's added register text names the
removal.
"""
from __future__ import annotations

import json
import os
import subprocess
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

def _run_git(repo: Path, *args: str) -> str:
    """Run git in `repo`, with the identity supplied on the command line.

    The identity is passed as -c flags and the global and system config
    files are disabled, so the test does not depend on a developer's
    ~/.gitconfig or on a CI runner having one at all.
    """
    env = dict(os.environ)
    env["GIT_CONFIG_GLOBAL"] = os.devnull
    env["GIT_CONFIG_SYSTEM"] = os.devnull
    env["GIT_TERMINAL_PROMPT"] = "0"
    proc = subprocess.run(
        [
            "git",
            "-c", "user.name=GATE-5 tests",
            "-c", "user.email=gate5@tests.invalid",
            "-c", "commit.gpgsign=false",
            *args,
        ],
        cwd=str(repo),
        env=env,
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        raise AssertionError(
            f"git {' '.join(args)} failed in {repo} "
            f"(exit {proc.returncode}): {proc.stderr.strip()} {proc.stdout.strip()}"
        )
    return proc.stdout


class HistoryShapeTest(unittest.TestCase):
    """The stale and rebased shapes, against a repository this test owns.

    These two cases used to run the comparison against the checkout the
    tests happened to be in, which made them depend on that checkout's
    history: CI checks out at depth 1, so HEAD~1 did not exist and the
    step failed on every job that ran it. They now build their own repo.
    """

    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.repo = Path(self._tmp.name)
        self._cwd = os.getcwd()
        self.addCleanup(os.chdir, self._cwd)
        self.manifest = json.loads(
            (SCRIPT_DIR / "expected_counts.json").read_text(encoding="utf-8")
        )
        _run_git(self.repo, "-c", "init.defaultBranch=main", "init", "-q")
        self.base = self._commit("base")
        self.head = self._commit("branch work")
        os.chdir(self.repo)

    def _commit(self, message: str) -> str:
        manifest_path = self.repo / ".github" / "scripts" / "expected_counts.json"
        manifest_path.parent.mkdir(parents=True, exist_ok=True)
        manifest_path.write_text(json.dumps(self.manifest), encoding="utf-8")
        # Each commit needs its own change, or the second one is empty.
        (self.repo / f"commit-{message.replace(' ', '-')}.txt").write_text(
            message + "\n", encoding="utf-8"
        )
        _run_git(self.repo, "add", "-A")
        _run_git(self.repo, "commit", "-q", "-m", message)
        return _run_git(self.repo, "rev-parse", "HEAD").strip()

    def test_stale_branch_fails_only_on_staleness(self) -> None:
        # Head one commit behind base: the gate must report staleness
        # alone, not lowered counts or deletions the author never made.
        failures = check_junit_counts.check_against_base(
            self.head, self.base, self.manifest
        )
        self.assertEqual(len(failures), 1)
        gate, _target, base_state, branch_state = failures[0]
        self.assertEqual(gate, "base-stale")
        self.assertIn("commits behind base", branch_state)
        self.assertIn("rebase before merging", branch_state)
        self.assertIn("not deletions", branch_state)

    def test_rebased_branch_runs_comparisons_and_passes(self) -> None:
        # Base is an ancestor of head (the post-rebase shape): the
        # comparisons run, and an unchanged manifest passes them.
        failures = check_junit_counts.check_against_base(
            self.base, self.head, self.manifest
        )
        self.assertEqual(failures, [])
        # Prove the comparisons ran rather than being skipped on the way
        # to that clean result: the same two refs, with one count
        # lowered, must fail as a base-count.
        lowered = dict(self.manifest)
        report = next(
            key for key, value in self.manifest.items() if isinstance(value, int)
        )
        lowered[report] = self.manifest[report] - 1
        failures = check_junit_counts.check_against_base(
            self.base, self.head, lowered
        )
        self.assertEqual(len(failures), 1)
        self.assertEqual(failures[0][0], "base-count")
        self.assertEqual(failures[0][1], report)


if __name__ == "__main__":
    unittest.main()
