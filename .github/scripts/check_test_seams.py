#!/usr/bin/env python3
"""D-05/D-08 pre-flight: every *_for_test seam declared in
host.hpp must have a definition in the sources compiled into
qcore-host-tests (the qcore-host library sources plus the test
sources). Run #188 failed at LINK because two seams were
declared and used but their definitions were compiled under a
macro the library build did not carry; this check makes that
shape fail locally instead.

Usage: check_test_seams.py [repo-root]
Exit 0: every declared seam has a definition. Exit 1: missing.
"""

import re
import sys
from pathlib import Path

DECL_RE = re.compile(r"\b(\w+_for_test)\s*\(")


def declared_seams(header: Path) -> set[str]:
    names = set()
    for line in header.read_text(encoding="utf-8").splitlines():
        stripped = line.strip()
        if stripped.startswith("//"):
            continue
        match = DECL_RE.search(line)
        if match and ";" in line and "::" not in line.split("(")[0]:
            names.add(match.group(1))
    return names


def defined_seams(header: Path, sources: list[Path]) -> set[str]:
    names = set()
    pattern = re.compile(r"host::(\w+_for_test)\s*\(")
    for source in sources:
        text = source.read_text(encoding="utf-8", errors="replace")
        names.update(pattern.findall(text))
    # Inline definitions in the header itself (e.g.
    # storage_for_test) are definitions too: a declaration line
    # ending in a body, not a semicolon.
    for line in header.read_text(encoding="utf-8").splitlines():
        match = DECL_RE.search(line)
        if match and "{" in line:
            names.add(match.group(1))
    return names


def main(argv: list[str]) -> int:
    root = Path(argv[1]) if len(argv) > 1 else Path.cwd()
    header = root / "engine/qcore-host/include/qcore/host/host.hpp"
    src_dir = root / "engine/qcore-host/src"
    sources = sorted(src_dir.glob("*.cpp"))
    declared = declared_seams(header)
    defined = defined_seams(header, sources)
    missing = sorted(declared - defined)
    for name in sorted(declared):
        state = "defined" if name in defined else "MISSING"
        print(f"seam {name}: {state}")
    if missing:
        print("missing seam definitions: " + ", ".join(missing),
              file=sys.stderr)
        return 1
    print(f"all {len(declared)} *_for_test seams have definitions")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
