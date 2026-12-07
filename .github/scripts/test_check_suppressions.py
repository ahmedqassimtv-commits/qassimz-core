#!/usr/bin/env python3
"""Unit tests for check_suppressions.py (GATE-1)."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))
import check_suppressions  # noqa: E402


class CheckSuppressionsTest(unittest.TestCase):
    def _init_repo(self, root: Path, sources: dict[str, str]) -> None:
        subprocess.check_call(
            ["git", "init", "-q"], cwd=root, stdout=subprocess.DEVNULL
        )
        subprocess.check_call(
            ["git", "config", "user.email", "test@example.com"], cwd=root
        )
        subprocess.check_call(
            ["git", "config", "user.name", "Test"], cwd=root
        )
        for rel, content in sources.items():
            path = root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")
        subprocess.check_call(["git", "add", "."], cwd=root)

    def _write_zero_baseline(self, root: Path) -> None:
        baseline = root / ".github" / "scripts" / "suppressions_baseline.json"
        baseline.parent.mkdir(parents=True, exist_ok=True)
        baseline.write_text(
            json.dumps(
                {
                    "counts": {name: 0 for name in check_suppressions.ALL_PATTERNS},
                    "allowed": [],
                }
            ),
            encoding="utf-8",
        )

    def test_new_bare_nolint_fails_gate(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._init_repo(root, {"src/foo.cpp": "int x = 1;  // NOLINT\n"})
            self._write_zero_baseline(root)
            rc = check_suppressions.main(["check_suppressions.py", str(root)])
            self.assertEqual(rc, 1)

    def test_new_bare_nolintnextline_fails_gate(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._init_repo(
                root,
                {"src/bar.cpp": "// NOLINTNEXTLINE\nint y = 2;\n"},
            )
            self._write_zero_baseline(root)
            rc = check_suppressions.main(["check_suppressions.py", str(root)])
            self.assertEqual(rc, 1)

    def test_clean_file_passes_gate(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._init_repo(root, {"src/clean.cpp": "int z = 3;\n"})
            self._write_zero_baseline(root)
            rc = check_suppressions.main(["check_suppressions.py", str(root)])
            self.assertEqual(rc, 0)

    def test_update_baseline_refuses_rising_count(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._init_repo(
                root,
                {"src/foo.cpp": "int x = 1;  // NOLINT(bugprone-foo)\n"},
            )
            self._write_zero_baseline(root)
            baseline_file = (
                root / ".github" / "scripts" / "suppressions_baseline.json"
            )
            before = baseline_file.read_text(encoding="utf-8")
            rc = check_suppressions.main(
                ["check_suppressions.py", "--update-baseline", str(root)]
            )
            self.assertEqual(rc, 1)
            self.assertEqual(baseline_file.read_text(encoding="utf-8"), before)

    def test_update_baseline_allows_falling_count_and_gate_refuses_stale_high(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._init_repo(
                root,
                {"src/foo.cpp": "int x = 1;  // NOLINT(bugprone-foo)\n"},
            )
            rc = check_suppressions.main(
                ["check_suppressions.py", "--update-baseline", str(root)]
            )
            self.assertEqual(rc, 0)
            # Remove the suppression: gate must refuse stale higher baseline.
            (root / "src/foo.cpp").write_text("int x = 1;\n", encoding="utf-8")
            rc_stale = check_suppressions.main(
                ["check_suppressions.py", str(root)]
            )
            self.assertEqual(rc_stale, 1)
            # Lowering via --update-baseline succeeds and gate then passes.
            rc_lower = check_suppressions.main(
                ["check_suppressions.py", "--update-baseline", str(root)]
            )
            self.assertEqual(rc_lower, 0)
            rc_ok = check_suppressions.main(
                ["check_suppressions.py", str(root)]
            )
            self.assertEqual(rc_ok, 0)

    def test_update_baseline_allows_unchanged_count(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._init_repo(
                root,
                {"src/foo.cpp": "int x = 1;  // NOLINT(bugprone-foo)\n"},
            )
            rc_init = check_suppressions.main(
                ["check_suppressions.py", "--update-baseline", str(root)]
            )
            self.assertEqual(rc_init, 0)
            rc_same = check_suppressions.main(
                ["check_suppressions.py", "--update-baseline", str(root)]
            )
            self.assertEqual(rc_same, 0)
            rc_check = check_suppressions.main(
                ["check_suppressions.py", str(root)]
            )
            self.assertEqual(rc_check, 0)


if __name__ == "__main__":
    unittest.main()
