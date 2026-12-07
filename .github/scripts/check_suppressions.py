#!/usr/bin/env python3
"""Suppression ratchet gate.

Scans tracked C++/CMake files for suppression directives and fails if
any new suppression appears or a per-pattern count rises above the
committed baseline in suppressions_baseline.json.

Only actual directives count:
  * NOLINT / NOLINTNEXTLINE / NOLINTBEGIN / NOLINTEND followed by '('
    inside a // comment (a prose mention of the word does not count);
  * #pragma warning(disable ...);
  * CA_SUPPRESS, GTEST_SKIP(, DISABLED_ test names and '#if 0' in code
    (mentions inside // comments do not count).

Baseline measured on main 3eec6af: 11 NOLINT directives, 3 pragma
warning(disable), 0 of the others. (The order that created this gate
stated 13 NOLINT; the tree contains 11 directives plus one prose
mention of the word in a comment, which is not a directive.)

Usage: check_suppressions.py [--update-baseline] [repo_root]
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import sys
from pathlib import Path

BASELINE_NAME = "suppressions_baseline.json"

SOURCE_SUFFIXES = {".cpp", ".hpp", ".h", ".cxx", ".cc", ".inl"}

# Patterns matched against the full line (directives live in comments).
COMMENT_PATTERNS = {
    "nolint": re.compile(r"//\s*NOLINT(NEXTLINE|BEGIN|END)?\s*\("),
    "nolint_bare": re.compile(
        r"//\s*NOLINT(NEXTLINE|BEGIN|END)?(?!\s*\()(?:\s|$)"),
    "pragma_warning_disable": re.compile(
        r"#\s*pragma\s+warning\s*\(\s*disable"),
}
# Patterns matched against code with // comments stripped.
CODE_PATTERNS = {
    "ca_suppress": re.compile(r"\bCA_SUPPRESS\b"),
    "gtest_skip": re.compile(r"\bGTEST_SKIP\s*\("),
    "disabled_test": re.compile(r"\bDISABLED_\w+"),
    "if_zero": re.compile(r"^\s*#\s*if\s+0\b"),
}
ALL_PATTERNS = {**COMMENT_PATTERNS, **CODE_PATTERNS}


def tracked_source_files(root: Path) -> list[Path]:
    out = subprocess.check_output(
        ["git", "-C", str(root), "ls-files"], text=True)
    files = []
    for name in out.splitlines():
        path = Path(name)
        if path.suffix in SOURCE_SUFFIXES or path.name == "CMakeLists.txt" \
                or path.suffix == ".cmake":
            files.append(path)
    return files


def strip_line_comment(line: str) -> str:
    idx = line.find("//")
    return line if idx < 0 else line[:idx]


def find_suppressions(root: Path) -> list[dict]:
    found = []
    for rel in tracked_source_files(root):
        text = (root / rel).read_text(errors="ignore")
        for lineno, line in enumerate(text.splitlines(), 1):
            for name, pattern in COMMENT_PATTERNS.items():
                if pattern.search(line):
                    found.append({"file": rel.as_posix(), "line": lineno,
                                  "pattern": name, "text": line.strip()})
            code = strip_line_comment(line)
            for name, pattern in CODE_PATTERNS.items():
                if pattern.search(code):
                    found.append({"file": rel.as_posix(), "line": lineno,
                                  "pattern": name, "text": line.strip()})
    return found


def load_baseline(path: Path) -> dict:
    return json.loads(path.read_text())


def write_baseline(path: Path, found: list[dict]) -> None:
    counts = {name: 0 for name in ALL_PATTERNS}
    allowed = []
    for item in found:
        counts[item["pattern"]] += 1
        allowed.append({"file": item["file"], "pattern": item["pattern"],
                        "text": item["text"]})
    allowed.sort(key=lambda e: (e["file"], e["pattern"], e["text"]))
    data = {
        "comment": "Suppression ratchet baseline measured on main 3eec6af: "
                   "11 NOLINT directives, 3 pragma warning(disable), 0 "
                   "others. Regenerate only when a suppression is removed "
                   "(never to admit a new one): "
                   "check_suppressions.py --update-baseline.",
        "counts": counts,
        "allowed": allowed,
    }
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2) + "\n")


def main(argv: list[str]) -> int:
    args = [a for a in argv[1:] if not a.startswith("--")]
    root = Path(args[0]).resolve() if args else Path.cwd()
    baseline_path = root / ".github" / "scripts" / BASELINE_NAME
    found = find_suppressions(root)
    counts = {name: 0 for name in ALL_PATTERNS}
    for item in found:
        counts[item["pattern"]] += 1
    measured_total = sum(counts.values())

    if "--update-baseline" in argv:
        if baseline_path.exists():
            current = load_baseline(baseline_path)
            current_counts = current.get("counts", {})
            current_total = sum(
                current_counts.get(name, 0) for name in ALL_PATTERNS)
            refused = False
            for name, new_count in counts.items():
                old_limit = current_counts.get(name, 0)
                if new_count > old_limit:
                    print(
                        f"::error::refusing --update-baseline: {name} would "
                        f"rise from {old_limit} to {new_count}; the "
                        f"suppression baseline is shrink-only (must be "
                        f"lowered, never raised)"
                    )
                    refused = True
            if measured_total > current_total:
                print(
                    f"::error::refusing --update-baseline: total suppressions "
                    f"would rise from {current_total} to {measured_total}; "
                    f"the suppression baseline is shrink-only"
                )
                refused = True
            if refused:
                return 1
        write_baseline(baseline_path, found)
        print(f"check_suppressions: baseline written to {baseline_path}")
        return 0

    if not baseline_path.exists():
        print(f"::error::suppression baseline missing: {baseline_path}")
        return 1
    baseline = load_baseline(baseline_path)
    baseline_counts = baseline.get("counts", {})
    baseline_total = sum(
        baseline_counts.get(name, 0) for name in ALL_PATTERNS)
    allowed_keys = {(e["file"], e["pattern"], e["text"])
                    for e in baseline.get("allowed", [])}
    failures = []
    for item in found:
        key = (item["file"], item["pattern"], item["text"])
        if key not in allowed_keys:
            failures.append(item)
            print(f"::error file={item['file']},line={item['line']}::"
                  f"new suppression ({item['pattern']}): {item['text']}")
    for name, count in counts.items():
        limit = baseline_counts.get(name, 0)
        if count > limit:
            print(f"::error::suppression count for {name} is {count}, "
                  f"above the baseline {limit}")
            failures.append({"file": "", "line": 0, "pattern": name,
                             "text": f"count {count} > baseline {limit}"})
        elif limit > count:
            print(f"::error::suppression baseline for {name} is {limit}, "
                  f"above measured count {count}; the baseline must be "
                  f"lowered (run check_suppressions.py --update-baseline), "
                  f"never raised")
            failures.append({"file": "", "line": 0, "pattern": name,
                             "text": f"baseline {limit} > measured {count}"})
    if measured_total > baseline_total:
        print(f"::error::total suppression count is {measured_total}, "
              f"above baseline total {baseline_total}")
        failures.append({"file": "", "line": 0, "pattern": "total",
                         "text": f"total {measured_total} > baseline {baseline_total}"})
    elif baseline_total > measured_total:
        print(f"::error::total suppression baseline is {baseline_total}, "
              f"above measured total {measured_total}; the baseline must be "
              f"lowered (run check_suppressions.py --update-baseline), "
              f"never raised")
        failures.append({"file": "", "line": 0, "pattern": "total",
                         "text": f"baseline total {baseline_total} > measured {measured_total}"})
    summary_path = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary_path:
        with open(summary_path, "a", encoding="utf-8") as fh:
            fh.write("## Suppression ratchet gate\n\n")
            fh.write("| Pattern | Measured | Baseline | Status |\n")
            fh.write("|---|---:|---:|---|\n")
            for name in ALL_PATTERNS:
                limit = baseline_counts.get(name, 0)
                status = "FAIL" if counts[name] != limit else "ok"
                fh.write(f"| {name} | {counts[name]} | {limit} | {status} |\n")
            if failures:
                fh.write("\nSuppression ratchet problems:\n\n")
                for item in failures:
                    fh.write(f"- {item['file']}:{item['line']} "
                             f"({item['pattern']}): {item['text']}\n")
    if failures:
        print(f"check_suppressions: FAIL ({len(failures)} problem(s))")
        return 1
    print("check_suppressions: OK " +
          ", ".join(f"{n}={c}" for n, c in counts.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
