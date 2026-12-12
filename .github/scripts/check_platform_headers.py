#!/usr/bin/env python3
"""Platform header hygiene gate (Phase 1.5, notes section 4 gates 1 and 2).

The engine and UI layers are portable: they may not include a platform header
and may not branch on a platform macro. Platform code lives in the platform
layer, which this gate exempts by path, never by pattern.

Guarded roots (the modules that must stay portable):

  engine/qcore-render   engine/qcore-vector   engine/qcore-text
  md_ui                 md_workspace

A guarded root that does not exist yet is reported and skipped: md_ui and
md_workspace are Phase 3 directories, and the gate starts covering them the day
they appear, without an edit here.

Rules:
  1. no #include of windows.h, d3d12.h or dxgi.h
  2. no #include / #import of Cocoa or Metal
  3. no _WIN32 anywhere, including comments

Modes:
  (default)      scan the tree, exit 1 on any finding
  --self-test    run the patterns over built-in samples; proves the gate can
                 still see a violation after someone edits it
Exit codes: 0 pass, 1 violation, 2 usage or IO error.
"""

import argparse
import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent

GUARDED_ROOTS = (
    "engine/qcore-render",
    "engine/qcore-vector",
    "engine/qcore-text",
    "md_ui",
    "md_workspace",
)

# Exempt paths, by path, each with the reason it is exempt. The platform layer
# is the only place a platform header belongs. An entry must sit inside a
# guarded root (otherwise it exempts nothing) and must carry a reason; both are
# checked below so the list cannot rot into decoration.
EXEMPT_PATHS = [
    # {
    #     "path": "engine/qcore-text/src/platform/",
    #     "reason": "...why this subtree is platform code...",
    # },
]

SOURCE_SUFFIXES = {
    ".h", ".hh", ".hpp", ".hxx", ".inl", ".ipp", ".inc",
    ".c", ".cc", ".cpp", ".cxx", ".m", ".mm",
}

# (label, compiled pattern, why it is refused)
RULES = [
    (
        "windows.h",
        re.compile(r'^\s*#\s*include\s*[<"](?:windows|Windows)\.h[>"]'),
        "windows.h belongs to the platform layer",
    ),
    (
        "d3d12.h",
        re.compile(r'^\s*#\s*include\s*[<"]d3d12\.h[>"]'),
        "d3d12.h belongs to the platform layer",
    ),
    (
        "dxgi.h",
        re.compile(r'^\s*#\s*include\s*[<"]dxgi\.h[>"]'),
        "dxgi.h belongs to the platform layer",
    ),
    (
        "Cocoa",
        re.compile(r'^\s*(?:#\s*include|#\s*import)\s*[<"](?:Cocoa/)?Cocoa\.h[>"]'),
        "Cocoa belongs to the macOS platform layer",
    ),
    (
        "Metal",
        re.compile(r'^\s*(?:#\s*include|#\s*import)\s*[<"]Metal(?:/Metal\.h)?[>"]'),
        "Metal belongs to the macOS platform layer",
    ),
    (
        "_WIN32",
        re.compile(r"\b_WIN32\b"),
        "no platform macro in a portable module; move the branch to the platform layer",
    ),
]

SELF_TEST_SAMPLES = [
    ("#include <windows.h>", "windows.h"),
    ('#include "windows.h"', "windows.h"),
    ("#  include <windows.h>", "windows.h"),
    ("#include <d3d12.h>", "d3d12.h"),
    ("#include <dxgi.h>", "dxgi.h"),
    ("#import <Cocoa/Cocoa.h>", "Cocoa"),
    ("#include <Cocoa/Cocoa.h>", "Cocoa"),
    ("#import <Metal/Metal.h>", "Metal"),
    ("#include <Metal/Metal.h>", "Metal"),
    ("#ifdef _WIN32", "_WIN32"),
    ("#if defined(_WIN32) && !defined(NDEBUG)", "_WIN32"),
    ("// TODO: this used to be behind _WIN32", "_WIN32"),
    ("#include <windowsx.h>", None),
    ("#include <d3d11.h>", None),
    ("#include <MetalKit/MetalKit.h>", None),
    ("#include <cstdint>", None),
    ("int _WIN64_only = 0;", None),
    ("const char* name = \"windows.h\";", None),
]


def exempt_prefixes():
    prefixes = []
    for entry in EXEMPT_PATHS:
        path = entry.get("path", "")
        reason = entry.get("reason", "")
        if not path or not reason:
            raise SystemExit(
                "check_platform_headers: every EXEMPT_PATHS entry needs a path "
                f"and a reason; got {entry!r}"
            )
        if not any(path.startswith(root + "/") for root in GUARDED_ROOTS):
            raise SystemExit(
                f"check_platform_headers: exempt path {path!r} is not inside a "
                "guarded root, so it exempts nothing"
            )
        prefixes.append(path)
    return tuple(prefixes)


def iter_sources(root):
    for path in sorted(root.rglob("*")):
        if not path.is_file():
            continue
        if path.suffix.lower() not in SOURCE_SUFFIXES:
            continue
        yield path


def scan_line(line):
    for label, pattern, _why in RULES:
        if pattern.search(line):
            return label
    return None


def scan_tree(repo_root):
    exempt = exempt_prefixes()
    findings = []
    scanned = 0
    missing = []
    for root_name in GUARDED_ROOTS:
        root = repo_root / root_name
        if not root.is_dir():
            missing.append(root_name)
            continue
        for path in iter_sources(root):
            rel = path.relative_to(repo_root).as_posix()
            if exempt and rel.startswith(exempt):
                continue
            try:
                text = path.read_text(encoding="utf-8", errors="replace")
            except OSError as exc:
                raise SystemExit(f"check_platform_headers: cannot read {rel}: {exc}")
            scanned += 1
            for number, line in enumerate(text.splitlines(), start=1):
                label = scan_line(line)
                if label is not None:
                    findings.append((rel, number, label))
    return findings, scanned, missing


def self_test():
    failures = 0
    for sample, expected in SELF_TEST_SAMPLES:
        got = scan_line(sample)
        if got != expected:
            failures += 1
            print(
                f"check_platform_headers --self-test: {sample!r} matched "
                f"{got!r}, expected {expected!r}"
            )
    if failures:
        print(f"check_platform_headers --self-test: {failures} failure(s)")
        return 1
    print(
        "check_platform_headers --self-test: OK "
        f"({len(SELF_TEST_SAMPLES)} samples, {len(RULES)} rules)"
    )
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument(
        "--repo-root",
        default=str(REPO_ROOT),
        help="repository root to scan (default: the tree this script lives in)",
    )
    args = parser.parse_args()

    if args.self_test:
        return self_test()

    repo_root = Path(args.repo_root).resolve()
    if not repo_root.is_dir():
        print(f"check_platform_headers: not a directory: {repo_root}")
        return 2

    findings, scanned, missing = scan_tree(repo_root)
    for root_name in missing:
        print(f"check_platform_headers: guarded root not present yet: {root_name}")
    if not scanned:
        print(
            "check_platform_headers: no guarded root exists, so the gate proved "
            "nothing; that is a wiring failure, not a pass"
        )
        return 1
    for rel, number, label in findings:
        why = next(w for lbl, _p, w in RULES if lbl == label)
        print(f"{rel}:{number}: {label}: {why}")
    if findings:
        print(
            f"check_platform_headers: {len(findings)} finding(s) in "
            f"{scanned} file(s). Platform code belongs in the platform layer; "
            "see docs/build/configuration-matrix.md."
        )
        return 1
    print(
        "check_platform_headers: OK "
        f"({scanned} file(s) across {len(GUARDED_ROOTS) - len(missing)} guarded "
        "root(s), 0 findings)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
