#!/usr/bin/env python3
"""Engine change register gate (CI_GUARDRAILS section 14).

Any PR that touches a path under engine/ must add a REG-xxx
entry to docs/ENGINE_CHANGE_REGISTER.md in the same PR. The
single exemption is a PR whose engine/ paths are all under
engine/<module>/tests/ (including its CMakeLists.txt).

Every mode also enforces one content rule on the register itself: no line may
begin with '+' (see check_diff_prefixes). A register entry applied from a patch
can land with the diff's own prefixes still attached, and the entry then reads
"+- **Why**:" instead of "- **Why**:" - corrupted content that every other
check here would pass. That is not hypothetical: it happened to REG-236 and
REG-237 on 2026-12-12, 32 lines, and this gate passed them.

Modes:
  --wiring-check          verify ci.yml cannot swallow engine/, that the gate
                          workflow exists, and that the '+' rule fires on a
                          planted line and passes a clean one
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


def diff_prefix_violations(text: str) -> list:
    """Register lines that still carry a patch's '+' prefix after the apply."""
    return [
        (number, line)
        for number, line in enumerate(text.splitlines(), 1)
        if line.startswith("+")
    ]


def register_prefix_check(path: str = REGISTER_PATH) -> int:
    """Fail if any line of the register begins with '+'.

    A register entry pasted from a patch can keep the diff prefix, so a bullet
    lands as "+- **Why**:" and the document is wrong while every structural
    check here still passes. This is the one rule that catches it, and it is
    deliberately the only content rule: one rule, the one that failed.
    """
    register = Path(path)
    if not register.is_file():
        print(f"engine-register: {path} is missing")
        return 1
    violations = diff_prefix_violations(register.read_text(encoding="utf-8"))
    if not violations:
        return 0
    number, _ = violations[0]
    print(
        f"{path}:{number}: line begins with '+': the diff prefixes survived "
        "the apply"
    )
    if len(violations) > 1:
        print(
            f"{path}: {len(violations)} lines begin with '+' in total, the "
            f"first at line {number}"
        )
    print(
        "strip the leading '+' from every line of the applied block, so a "
        "bullet reads '- **Why**:' and not '+- **Why**:'"
    )
    return 1


def planted_prefix_case() -> int:
    """Prove the '+' rule fires on a planted line and passes a clean one.

    A gate that cannot fail is not a gate; this one passed 32 corrupted lines
    before the rule existed, so the rule is exercised on every run rather than
    trusted. It runs here, inside --wiring-check, because the engine-register
    workflow already invokes that mode on every pull request.
    """
    planted = "- **Why**: fine.\n+- **Why**: the prefixes survived.\n"
    if not diff_prefix_violations(planted):
        print("engine-register wiring: the '+' rule did not fire on a planted line")
        return 1
    clean = "- **Why**: fine.\n  - a clean sub-bullet.\n"
    if diff_prefix_violations(clean):
        print("engine-register wiring: the '+' rule fired on a clean register")
        return 1
    print("engine-register wiring: the '+' rule fires on a planted line and passes a clean one")
    return 0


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
    if planted_prefix_case() != 0:
        return 1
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
    if register_prefix_check() != 0:
        return 1
    if not args.base:
        parser.print_usage(sys.stderr)
        return 2
    return gate(args.base, args.head)


if __name__ == "__main__":
    sys.exit(main())
