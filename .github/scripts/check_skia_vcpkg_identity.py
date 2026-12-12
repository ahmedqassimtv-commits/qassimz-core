#!/usr/bin/env python3
"""Prove that the libraries Skia is built against are the libraries the engine links.

Skia is compiled outside the root manifest, from its own subset manifest at
.github/skia/vcpkg.json, so that a Skia build does not drag WebView2, FFmpeg,
OpenColorIO, gtest, libsodium and sqlite3 through the compiler. That split is
only safe while the two manifests resolve the same ports to the same versions,
and nothing about a subset manifest enforces that on its own: a submodule bump
can move the ports tree away from the baseline, a new override in the root can
fail to be copied, and some other port in the full graph can impose a version
constraint on one of the six that the subset never sees.

So this script checks three things and fails the job on any of them:

  1. both manifests carry the same builtin-baseline string and the same
     overrides, byte for byte after JSON parsing;
  2. third_party/vcpkg is checked out at exactly that baseline commit, which is
     what makes the baseline mean anything for the subset;
  3. `vcpkg install --dry-run` plans the six ports identically in both manifests
     - same version, same feature set, same triplet.

Nothing is built, so the whole check costs seconds.

The dry-run plan is the source of the versions. If vcpkg ever stops printing
versions in that plan this script fails loudly instead of passing quietly, and
the replacement is to diff `vcpkg list --x-json` between two real installs.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import subprocess
import sys

# The ports Skia's GN arguments are configured to use from the system. Kept in
# the order of .github/skia/vcpkg.json so the output reads the same way.
PORTS = ["expat", "freetype", "harfbuzz", "icu", "libpng", "zlib"]

# A plan line looks like "    harfbuzz[core,glib]:x64-windows@10.1.0".
#
# Two details of that format are load-bearing and must not be tightened away:
#
#   * vcpkg prefixes a port that it installs only as a dependency of another
#     port with "* ", so the star is part of the line, not noise. A pattern
#     that allowed only whitespace before the name silently dropped exactly
#     those lines, which made a port that is transitive in the root manifest
#     (expat, libpng) look absent from the root plan while it was present in
#     the Skia plan - a false failure that blamed the manifests for a parser
#     that was too strict.
#   * anything may follow the version, so the version is matched as the first
#     token after "@" and the rest of the line is left alone.
PLAN_LINE = re.compile(
    r"^\s*\*?\s*(?P<name>[A-Za-z0-9_.-]+)(?:\[(?P<features>[^\]]*)\])?"
    r":(?P<triplet>[A-Za-z0-9_-]+)@(?P<version>\S+)"
)


def load_manifest(path: pathlib.Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def overrides_of(manifest: dict) -> list:
    return manifest.get("overrides", [])


def plan(vcpkg: pathlib.Path, manifest_dir: pathlib.Path, install_root: pathlib.Path) -> tuple:
    """Run `vcpkg install --dry-run`.

    Returns ({port: "name[features]:triplet@version"}, [raw plan lines mentioning
    any of the six]). The raw lines are printed by main() so a disagreement can
    be read against what vcpkg actually said, rather than against a table that
    already lost the evidence.
    """
    command = [
        str(vcpkg),
        "install",
        "--dry-run",
        "--triplet",
        "x64-windows",
        "--x-install-root",
        str(install_root),
    ]
    completed = subprocess.run(
        command,
        cwd=str(manifest_dir),
        capture_output=True,
        text=True,
    )
    output = completed.stdout + completed.stderr
    if completed.returncode != 0:
        print(output)
        raise SystemExit(
            f"vcpkg install --dry-run failed in {manifest_dir} with exit code "
            f"{completed.returncode}; the plans cannot be compared"
        )
    resolved = {}
    raw = []
    for line in output.splitlines():
        if any(re.search(r"(^|[^A-Za-z0-9_.-])" + re.escape(port) + r"([^A-Za-z0-9_.-]|$)", line) for port in PORTS):
            raw.append(line.rstrip())
        match = PLAN_LINE.match(line)
        if not match:
            continue
        name = match.group("name")
        if name not in PORTS:
            continue
        features = (match.group("features") or "").strip()
        features = ",".join(sorted(part.strip() for part in features.split(",") if part.strip()))
        entry = f"{name}[{features}]:{match.group('triplet')}@{match.group('version')}"
        resolved[name] = entry
    return resolved, raw


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root-manifest", default="vcpkg.json")
    parser.add_argument("--skia-manifest", default=".github/skia/vcpkg.json")
    parser.add_argument("--vcpkg-submodule", default="third_party/vcpkg")
    parser.add_argument("--vcpkg", default=None, help="path to the vcpkg executable")
    parser.add_argument("--install-root", default="third_party/vcpkg/installed")
    args = parser.parse_args()

    root_manifest_path = pathlib.Path(args.root_manifest).resolve()
    skia_manifest_path = pathlib.Path(args.skia_manifest).resolve()
    submodule = pathlib.Path(args.vcpkg_submodule).resolve()
    install_root = pathlib.Path(args.install_root).resolve()

    failures = []

    root_manifest = load_manifest(root_manifest_path)
    skia_manifest = load_manifest(skia_manifest_path)

    # 1. baseline and overrides must match exactly.
    root_baseline = root_manifest.get("builtin-baseline")
    skia_baseline = skia_manifest.get("builtin-baseline")
    if not root_baseline or root_baseline != skia_baseline:
        failures.append(
            f"builtin-baseline differs: root {root_baseline!r} vs "
            f".github/skia {skia_baseline!r}"
        )
    if overrides_of(root_manifest) != overrides_of(skia_manifest):
        failures.append(
            "overrides differ: root "
            f"{json.dumps(overrides_of(root_manifest), sort_keys=True)} vs "
            f".github/skia {json.dumps(overrides_of(skia_manifest), sort_keys=True)}"
        )

    declared = sorted(
        dependency if isinstance(dependency, str) else dependency.get("name", "")
        for dependency in skia_manifest.get("dependencies", [])
    )
    if declared != sorted(PORTS):
        failures.append(f".github/skia/vcpkg.json must declare exactly {PORTS}, got {declared}")

    # 2. the ports tree has to be at the baseline, or the baseline is decoration.
    head = subprocess.run(
        ["git", "-C", str(submodule), "rev-parse", "HEAD"],
        capture_output=True,
        text=True,
    )
    submodule_commit = head.stdout.strip()
    if head.returncode != 0:
        failures.append(f"cannot read the vcpkg submodule commit: {head.stderr.strip()}")
    elif submodule_commit != root_baseline:
        failures.append(
            f"third_party/vcpkg is at {submodule_commit} but builtin-baseline is "
            f"{root_baseline}; the subset manifest would resolve a different ports tree"
        )

    # 3. the two plans must agree on all six ports.
    # Absolute: the plan runs with the working directory set to each manifest, so a
    # relative executable path would break on the second call.
    vcpkg = pathlib.Path(args.vcpkg).resolve() if args.vcpkg else submodule / "vcpkg"
    if not vcpkg.exists():
        candidates = [submodule / "vcpkg.exe", submodule / "vcpkg"]
        vcpkg = next((candidate for candidate in candidates if candidate.exists()), vcpkg)
    root_plan, root_raw = plan(vcpkg, root_manifest_path.parent, install_root)
    skia_plan, skia_raw = plan(vcpkg, skia_manifest_path.parent, install_root)

    print("engine manifest plan lines for the six ports:")
    for line in root_raw:
        print(f"  {line}")
    print("skia manifest plan lines for the six ports:")
    for line in skia_raw:
        print(f"  {line}")
    print()
    print("port       engine manifest                          skia manifest")
    for port in PORTS:
        engine_entry = root_plan.get(port, "<missing from the plan>")
        skia_entry = skia_plan.get(port, "<missing from the plan>")
        marker = "ok  " if engine_entry == skia_entry and port in root_plan else "DIFF"
        print(f"{marker} {port:<10} {engine_entry:<40} {skia_entry}")
        if port not in root_plan or port not in skia_plan:
            failures.append(
                f"{port} is missing from a plan (engine: {engine_entry}, skia: {skia_entry}); "
                "the dry-run plan carried no version for it"
            )
        elif engine_entry != skia_entry:
            failures.append(f"{port} resolves differently: engine {engine_entry} vs skia {skia_entry}")

    if failures:
        print()
        for failure in failures:
            print(f"FAIL {failure}")
        print()
        print(
            "The Skia artifacts would be built against different libraries than the "
            "engine links. Fix the manifests before publishing an artifact."
        )
        return 1

    print()
    print(f"all {len(PORTS)} ports resolve identically at baseline {root_baseline}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
