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
"""

import os
import sys
import xml.etree.ElementTree as ET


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
    print("skip gate: no disallowed GTEST_SKIP")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
