#!/usr/bin/env python3
"""Engine change register gate (CI_GUARDRAILS section 14).

Any PR that touches a path under engine/ must add a REG-xxx
entry to docs/ENGINE_CHANGE_REGISTER.md in the same PR. The
single exemption is a PR whose engine/ paths are all under
engine/<module>/tests/ (including its CMakeLists.txt).

Modes:
  --wiring-check          verify ci.yml cannot swallow engine/
                          and the gate workflow exists
  --base <ref> --head <ref>
                          check the diff between two refs
Exit codes: 0 pass, 1 fail, 2 usage.
"""

import argparse
import re
import subprocess
import sys
from pathlib import Path

# Exemption: engine/<module>/tests/... — see CI_GUARDRAILS section 14.
TESTS_EXEMPTION = re.compile(r"^engine/[^/]+/tests/")
REGISTER_PATH = "docs/ENGINE_CHANGE_REGISTER.md"
WORKFLOW_PATH = Path(".github/workflows/engine-register.yml")
CI_PATH = Path(".github/workflows/ci.yml")


def wiring_check() -> int:
    if not WORKFLOW_PATH.is_file():
        print(f"engine-register wiring: {WORKFLOW_PATH} is missing")
        return 1
    if not CI_PATH.is_file():
        print(f"engine-register wiring: {CI_PATH} is missing")
        return 1
    in_paths_ignore = False
    for line in CI_PATH.read_text(encoding="utf-8").splitlines():
        stripped = line.strip()
        if stripped.startswith("paths-ignore:"):
            in_paths_ignore = True
            continue
        if in_paths_ignore:
            if stripped.startswith("- "):
                pattern = stripped[2:].strip().strip("'\"")
                if pattern in ("engine/**", "**", "engine/", "engine"):
                    print(
                        "engine-register wiring: ci.yml paths-ignore "
                        f"swallows engine/: {line.strip()}"
                    )
                    return 1
                continue
            if stripped and not line.startswith(" "):
                in_paths_ignore = False
    print("engine-register wiring: OK")
    return 0


def changed_paths(base: str, head: str) -> list:
    out = subprocess.run(
        ["git", "diff", "--name-only", "--no-renames", f"{base}...{head}"],
        check=True,
        capture_output=True,
        text=True,
    )
    return [line for line in out.stdout.splitlines() if line]


def gate(base: str, head: str) -> int:
    paths = changed_paths(base, head)
    engine_paths = [p for p in paths if p.startswith("engine/")]
    register_touched = REGISTER_PATH in paths
    if not engine_paths:
        print("engine-register: OK (engine files: 0, register touched: no)")
        return 0
    offending = [p for p in engine_paths if not TESTS_EXEMPTION.match(p)]
    if not offending:
        print(
            f"engine-register: OK (engine files: {len(engine_paths)}, "
            f"register touched: {'yes' if register_touched else 'no'})"
        )
        return 0
    if register_touched:
        print(
            f"engine-register: OK (engine files: {len(engine_paths)}, "
            "register touched: yes)"
        )
        return 0
    for path in offending:
        print(path)
    print(
        "add a REG-xxx entry to docs/ENGINE_CHANGE_REGISTER.md in this PR "
        "(see CI_GUARDRAILS section 14)"
    )
    return 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wiring-check", action="store_true")
    parser.add_argument("--base")
    parser.add_argument("--head", default="HEAD")
    args = parser.parse_args()
    if args.wiring_check:
        return wiring_check()
    if not args.base:
        parser.print_usage(sys.stderr)
        return 2
    return gate(args.base, args.head)


if __name__ == "__main__":
    sys.exit(main())
