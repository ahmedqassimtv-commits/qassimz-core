#!/usr/bin/env python3
"""Linux clang-tidy gate for the non-Windows translation units.

The Windows compile_commands.json can never contain the sources
CMake gates behind $<$<NOT:$<BOOL:${WIN32}>>:...> (the POSIX/stub
implementations), so the six Windows tidy shards prove 102 of the
109 tracked C++ sources and the remaining 7 would escape analysis
silently. This gate closes that hole on the Linux runner:

  * the non-Windows set is derived from the CMake genex lines
    themselves (never a hand-kept list), so adding a new
    NOT-WIN32 source extends the gate automatically;
  * every member must be present in the Linux compilation
    database (a missing entry fails the gate);
  * clang-tidy (pinned LLVM, same .clang-tidy and
    WarningsAsErrors as the Windows shards) runs over each member;
    any warning or error fails the gate.

Together with the tracked-union guard in tidy_shard.ps1 (tracked
== Windows DB union non-Windows set, disjoint), the two gates
prove every tracked C++ source is tidy-analyzed exactly once:
102 on Windows shards + 7 here = 109.
"""

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

CPP_EXTENSIONS = {".c", ".cc", ".cpp", ".cxx"}
GENEX_RE = re.compile(r"\$<\$<NOT:\$<BOOL:\$\{WIN32\}>>:([^>]+)>")


def tracked_cpp_sources(root: Path) -> set[str]:
    out = subprocess.run(
        ["git", "ls-files", "-z", "--", "*.c", "*.cc", "*.cpp", "*.cxx"],
        cwd=root,
        capture_output=True,
        check=True,
    ).stdout
    return {p for p in out.decode("utf-8").split("\0") if p}


def nonwindows_sources(root: Path) -> set[str]:
    found: set[str] = set()
    for cmakelists in sorted(root.glob("engine/*/CMakeLists.txt")) + sorted(
        root.glob("apps/*/CMakeLists.txt")
    ):
        text = cmakelists.read_text(encoding="utf-8")
        base = cmakelists.parent.relative_to(root).as_posix()
        for match in GENEX_RE.finditer(text):
            rel = match.group(1).strip()
            if Path(rel).suffix.lower() in CPP_EXTENSIONS:
                found.add(f"{base}/{rel}")
    return found


def database_files(build_dir: Path, root: Path) -> dict[str, Path]:
    db_path = build_dir / "compile_commands.json"
    if not db_path.is_file():
        raise SystemExit(f"tidy_nonwindows: compile_commands.json not found at {db_path}")
    entries = json.loads(db_path.read_text(encoding="utf-8"))
    files: dict[str, Path] = {}
    for entry in entries:
        raw = entry.get("file", "")
        if Path(raw).suffix.lower() not in CPP_EXTENSIONS:
            continue
        full = Path(raw)
        if not full.is_absolute():
            full = Path(entry.get("directory", str(root))) / raw
        full = full.resolve()
        try:
            rel = full.relative_to(root.resolve()).as_posix()
        except ValueError:
            continue
        files[rel] = full
    return files


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--clang-tidy", required=True)
    args = parser.parse_args()

    root = Path.cwd()
    tracked = tracked_cpp_sources(root)
    nonwindows = nonwindows_sources(root)
    if not nonwindows:
        raise SystemExit("tidy_nonwindows: no NOT-WIN32 sources found in CMakeLists genex lines")
    stray = nonwindows - tracked
    if stray:
        raise SystemExit(
            "tidy_nonwindows: genex sources not tracked by git: " + ", ".join(sorted(stray))
        )

    db = database_files(args.build_dir, root)
    missing = sorted(nonwindows - set(db))
    if missing:
        raise SystemExit(
            "tidy_nonwindows: non-Windows TUs missing from the Linux database: "
            + ", ".join(missing)
        )

    failures = []
    for rel in sorted(nonwindows):
        proc = subprocess.run(
            [args.clang_tidy, "-p", str(args.build_dir), "--warnings-as-errors=*", str(db[rel])],
            capture_output=True,
            text=True,
        )
        output = proc.stdout + proc.stderr
        bad = proc.returncode != 0 or "warning:" in output or "error:" in output
        if bad:
            failures.append(rel)
            print(f"tidy_nonwindows: FAILED {rel}")
            print(output)
        else:
            print(f"tidy_nonwindows: OK {rel}")
    if failures:
        raise SystemExit(
            f"tidy_nonwindows: {len(failures)} of {len(nonwindows)} non-Windows TUs failed clang-tidy"
        )

    windows_side = len(tracked) - len(nonwindows)
    print(
        f"nonwindows tidy OK: {len(nonwindows)}/{len(nonwindows)} TUs analyzed; "
        f"tracked union {windows_side} (Windows shards) + {len(nonwindows)} (here) "
        f"= {len(tracked)}/{len(tracked)}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
