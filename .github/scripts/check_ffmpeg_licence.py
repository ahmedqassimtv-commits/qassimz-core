#!/usr/bin/env python3
""".github/scripts/check_ffmpeg_licence.py — the FFmpeg licence gate.

What it protects: the engine links FFmpeg under the LGPL. That holds only while
the build asks for LGPL-compatible components, no GPL-family component reaches
the engine's link line, and the link stays dynamic. The owner decided it on
2026-12-12 (`docs/adr/ADR-001-codec-boundary.md`, superseding entry), and the
decision is one word away from being undone: the vcpkg port has a `gpl`
feature, and `all-gpl` / `all-nonfree` are worse.

Three checks, in the order they can catch a mistake:

  1. `vcpkg.json`. The `ffmpeg` entry may only ask for features on the
     allowlist below. `gpl`, `all-gpl`, `nonfree`, `all-nonfree` and the `all`
     meta-feature are refused by name, and so is any feature that is not on the
     list: the allowlist *is* the licence review, so adding a feature means
     editing this file deliberately rather than drifting in.

  2. the resolved plan. With the ports tree checked out, every requested
     feature must exist in the port at the pinned baseline, and no port in the
     resolved dependency closure may declare a GPL-family licence. LGPL is not
     GPL — `mp3lame` is `LGPL-2.0-only` and is allowed — which is why the match
     is "GPL not preceded by L" rather than a substring test.

  3. the configure line. `--enable-gpl` and `--enable-nonfree` fail the gate
     wherever they appear: in a vcpkg build log (`--buildtrees`), or in any
     build input in the tree (CMake, workflows, scripts, triplets). The port
     adds `--enable-gpl` only for the `gpl` feature
     (`ports/ffmpeg/portfile.cmake`, "if(\"gpl\" IN_LIST FEATURES)"), so check
     1 covers the same ground from the other end; this one catches a
     hand-written configure call that bypasses the port.

`--self-test` plants one violation per rule and proves each one fires.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent

# The feature set the owner approved on 2026-12-12: the six module features,
# the Windows hardware-acceleration features, and the LGPL/permissive codecs.
# `AAC`, `ProRes` and the Windows acceleration backends (d3d11va, d3d12va,
# dxva2, mediafoundation) need no feature at all; they are in the port's
# Windows build unconditionally.
ALLOWED_FEATURES = frozenset(
    {
        "avcodec",
        "avformat",
        "avfilter",
        "swscale",
        "swresample",
        "avdevice",
        "nvcodec",
        "amf",
        "qsv",
        "dav1d",
        "svt-av1",
        "openh264",
        "vpx",
        "opus",
        "mp3lame",
        "vorbis",
        "webp",
    }
)

# Refused by name so the message can say which one was found rather than
# "not on the allowlist".
DENIED_FEATURES = {
    "gpl": "the GPL feature is what the 2026-12-11 decision asked for and the "
    "2026-12-12 decision removed; it adds --enable-gpl to the configure line",
    "all-gpl": "every GPL component the port offers, in one word",
    "nonfree": "adds --enable-nonfree: the build becomes unredistributable",
    "all-nonfree": "every nonfree component the port offers, in one word",
    "all": "the LGPL meta-feature: it is LGPL today, but it is a moving target "
    "and pulls components nobody chose",
}

# A GPL-family licence. "LGPL" must not match, and neither must a
# "BSD-3-Clause AND LGPL-2.1" style expression; "AGPL" must.
GPL_LICENCE = re.compile(r"(?<!L)GPL", re.IGNORECASE)
NONFREE_LICENCE = re.compile(r"nonfree|unredistributable", re.IGNORECASE)

CONFIGURE_FLAGS = ("--enable-gpl", "--enable-nonfree")

# Build inputs, not documentation: the ADR and LICENCE-NOTES quote these flags
# on purpose, and a gate that fails on its own documentation is a gate nobody
# keeps.
SCAN_ROOTS = ("CMakeLists.txt", "cmake", "triplets", ".github/workflows", ".github/scripts")
SCAN_SUFFIXES = {".cmake", ".txt", ".py", ".ps1", ".sh", ".yml", ".yaml", ".json", ".bat"}


class Failure(Exception):
    pass


def ffmpeg_entry(manifest: dict) -> dict:
    for dep in manifest.get("dependencies", []):
        if isinstance(dep, str) and dep == "ffmpeg":
            return {"name": "ffmpeg", "features": [], "default-features": True}
        if isinstance(dep, dict) and dep.get("name") == "ffmpeg":
            return dep
    raise Failure(
        "vcpkg.json has no ffmpeg dependency. This gate exists to keep the "
        "engine's FFmpeg LGPL-only; if FFmpeg is being removed, remove this "
        "gate in the same change instead of leaving it silently vacuous."
    )


def check_manifest(root: Path, manifest: dict) -> tuple[list[str], list[str]]:
    entry = ffmpeg_entry(manifest)
    features = entry.get("features", [])
    notes: list[str] = []
    problems: list[str] = []

    for name in features:
        if name in DENIED_FEATURES:
            problems.append(f"vcpkg.json asks for the '{name}' feature: {DENIED_FEATURES[name]}")
        elif name not in ALLOWED_FEATURES:
            problems.append(
                f"vcpkg.json asks for the '{name}' feature, which is not on the "
                "licence allowlist in .github/scripts/check_ffmpeg_licence.py. "
                "Add it there only with a licence review of what it pulls in."
            )
    if entry.get("default-features", True) is not False:
        problems.append(
            "the ffmpeg entry leaves default-features on, so the port's own "
            "default set is added to the list above and this gate can no longer "
            "say what the resolved feature set is. Set \"default-features\": false "
            "and list every feature the build needs."
        )
    if not features:
        problems.append("the ffmpeg entry asks for no features at all")
    missing = ALLOWED_FEATURES.difference(features)
    if missing:
        notes.append(
            "features the owner approved that this manifest does not ask for "
            "(allowed, but say so in the PR if it was deliberate): "
            + ", ".join(sorted(missing))
        )
    notes.append("requested features: " + ", ".join(features))
    return problems, notes


def load_port_manifest(ports_root: Path, name: str) -> dict | None:
    candidate = ports_root / name / "vcpkg.json"
    if not candidate.is_file():
        return None
    return json.loads(candidate.read_text(encoding="utf-8"))


def check_resolved_plan(root: Path, manifest: dict) -> tuple[list[str], list[str]]:
    ports_root = root / "third_party" / "vcpkg" / "ports"
    if not ports_root.is_dir():
        return [], [
            "resolved-plan check skipped: third_party/vcpkg is not checked out, "
            "so the port's own feature and dependency graph cannot be read"
        ]

    entry = ffmpeg_entry(manifest)
    requested = list(entry.get("features", []))
    problems: list[str] = []
    notes: list[str] = []

    port = load_port_manifest(ports_root, "ffmpeg")
    if port is None:
        return [], ["resolved-plan check skipped: ports/ffmpeg/vcpkg.json is missing"]

    known = port.get("features", {})
    unknown = [f for f in requested if f not in known]
    if unknown:
        problems.append(
            "the ffmpeg port at the pinned baseline has no feature named "
            + ", ".join(unknown)
        )

    # The closure: base dependencies plus the dependencies of every requested
    # feature, transitively.
    seen: set[str] = set()
    queue: list[tuple[str, list[str]]] = [("ffmpeg", requested)]
    licences: dict[str, str] = {}
    while queue:
        name, features = queue.pop()
        if name in seen:
            continue
        seen.add(name)
        if name == "ffmpeg":
            node = port
        else:
            node = load_port_manifest(ports_root, name)
            if node is None:
                notes.append(f"no manifest found for '{name}' in the ports tree")
                continue
        deps = list(node.get("dependencies", []))
        if name == "ffmpeg":
            for feature in features:
                deps.extend(known.get(feature, {}).get("dependencies", []))
        for dep in deps:
            dep_name = dep if isinstance(dep, str) else dep.get("name", "")
            if dep_name and dep_name != "ffmpeg" and dep_name not in seen:
                queue.append((dep_name, []))
        licence = node.get("license")
        if name != "ffmpeg":
            licences[name] = licence if isinstance(licence, str) else ""

    for name, licence in sorted(licences.items()):
        if GPL_LICENCE.search(licence) or NONFREE_LICENCE.search(licence):
            problems.append(
                f"the resolved dependency '{name}' declares the licence "
                f"'{licence}', which is GPL-family or nonfree; the engine's "
                "FFmpeg may not link it"
            )
    notes.append(
        f"resolved closure: {len(licences)} ports, none GPL-family"
        if not problems
        else f"resolved closure: {len(licences)} ports"
    )
    return problems, notes


def check_configure_lines(root: Path, buildtrees: Path | None) -> tuple[list[str], list[str]]:
    problems: list[str] = []
    notes: list[str] = []
    scanned = 0

    for entry in SCAN_ROOTS:
        start = root / entry
        if not start.exists():
            continue
        candidates = [start] if start.is_file() else sorted(start.rglob("*"))
        for path in candidates:
            if not path.is_file() or path.suffix.lower() not in SCAN_SUFFIXES:
                continue
            if path.name == Path(__file__).name:
                continue
            try:
                text = path.read_text(encoding="utf-8", errors="replace")
            except OSError:
                continue
            scanned += 1
            for flag in CONFIGURE_FLAGS:
                if flag in text:
                    problems.append(
                        f"{path.relative_to(root)} contains '{flag}'. The "
                        "engine's FFmpeg is LGPL: no GPL or nonfree component "
                        "may reach its configure line, whether through the "
                        "vcpkg port or through a configure call written here."
                    )
    notes.append(f"build inputs scanned for configure flags: {scanned}")

    if buildtrees is not None:
        logs = [p for p in buildtrees.rglob("*.log") if "ffmpeg" in str(p).lower()]
        if not logs:
            notes.append(
                f"no FFmpeg configure log under {buildtrees}: the generated "
                "configure line could not be read here, so this run proves the "
                "feature set and not the flag list. The codec test's "
                "avutil_license() assertion is the end-to-end check."
            )
        for log in logs:
            text = log.read_text(encoding="utf-8", errors="replace")
            for flag in CONFIGURE_FLAGS:
                if flag in text:
                    problems.append(
                        f"{log} contains '{flag}' in the FFmpeg configure line"
                    )
        notes.append(f"FFmpeg build logs scanned: {len(logs)}")
    return problems, notes


def run(root: Path, buildtrees: Path | None) -> int:
    manifest = json.loads((root / "vcpkg.json").read_text(encoding="utf-8"))
    problems: list[str] = []
    notes: list[str] = []

    p, n = check_manifest(root, manifest)
    problems += p
    notes += n
    p, n = check_resolved_plan(root, manifest)
    problems += p
    notes += n
    p, n = check_configure_lines(root, buildtrees)
    problems += p
    notes += n

    for note in notes:
        print(f"note: {note}")
    if problems:
        print("", file=sys.stderr)
        for problem in problems:
            print(f"FFmpeg licence gate: {problem}", file=sys.stderr)
        print("", file=sys.stderr)
        print(
            "The engine links FFmpeg under the LGPL, which is what lets the "
            "engine stay closed source (docs/adr/ADR-001-codec-boundary.md). "
            "A GPL-family component in the link changes the licence of the "
            "whole binary, so this fails the build rather than warning.",
            file=sys.stderr,
        )
        return 1
    print("FFmpeg licence gate OK")
    return 0


def self_test() -> int:
    """One case per rule, each one expected to fail, and a clean case that passes."""
    base = {
        "builtin-baseline": "ba33ef1a2fb3c6519e819cd767bb8fd1677f1323",
        "dependencies": [{"name": "ffmpeg", "default-features": False, "features": sorted(ALLOWED_FEATURES)}],
        "name": "qassimz-core",
        "version": "0.0.0",
    }
    cases = []

    def case(name: str, manifest: dict, expected: bool, extra: dict | None = None):
        cases.append((name, manifest, expected, extra or {}))

    clean = json.loads(json.dumps(base))
    case("clean manifest", clean, True)

    gpl = json.loads(json.dumps(base))
    gpl["dependencies"][0]["features"].append("gpl")
    case("gpl feature", gpl, False)

    meta = json.loads(json.dumps(base))
    meta["dependencies"][0]["features"].append("all")
    case("all meta-feature", meta, False)

    unknown = json.loads(json.dumps(base))
    unknown["dependencies"][0]["features"].append("x264")
    case("unknown feature", unknown, False)

    defaults = json.loads(json.dumps(base))
    del defaults["dependencies"][0]["default-features"]
    case("default-features left on", defaults, False)

    no_ffmpeg = json.loads(json.dumps(base))
    no_ffmpeg["dependencies"] = ["zlib"]
    case("ffmpeg removed", no_ffmpeg, False)

    failures = 0
    for name, manifest, should_pass, extra in cases:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "vcpkg.json").write_text(json.dumps(manifest), encoding="utf-8")
            if extra.get("ports"):
                ports = root / "third_party" / "vcpkg" / "ports"
                for port_name, port in extra["ports"].items():
                    (ports / port_name).mkdir(parents=True, exist_ok=True)
                    (ports / port_name / "vcpkg.json").write_text(json.dumps(port), encoding="utf-8")
            if extra.get("flag_file"):
                target = root / extra["flag_file"]
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(extra["flag_text"], encoding="utf-8")
            with tempfile.TemporaryDirectory() as out:
                out_path = Path(out)
                saved = sys.stdout, sys.stderr
                sys.stdout = open(out_path / "out.txt", "w", encoding="utf-8")
                sys.stderr = open(out_path / "err.txt", "w", encoding="utf-8")
                try:
                    try:
                        code = run(root, None)
                    except Failure:
                        code = 1
                finally:
                    sys.stdout.close()
                    sys.stderr.close()
                    sys.stdout, sys.stderr = saved
            passed = code == 0
            ok = passed == should_pass
            print(f"self-test {'ok  ' if ok else 'FAIL'} {name}: exit {code}")
            if not ok:
                failures += 1
                print((out_path / "err.txt").read_text(encoding="utf-8"))
                print((out_path / "out.txt").read_text(encoding="utf-8"))

    # The ports-tree case needs a real ports tree, so it is built by hand.
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        manifest = json.loads(json.dumps(base))
        (root / "vcpkg.json").write_text(json.dumps(manifest), encoding="utf-8")
        ports = root / "third_party" / "vcpkg" / "ports"
        (ports / "ffmpeg").mkdir(parents=True)
        (ports / "ffmpeg" / "vcpkg.json").write_text(
            json.dumps(
                {
                    "name": "ffmpeg",
                    "version": "9.1",
                    "dependencies": [],
                    "features": {
                        f: {"description": "", "dependencies": ["libmp3lame"]}
                        for f in ALLOWED_FEATURES
                    },
                }
            ),
            encoding="utf-8",
        )
        (ports / "libmp3lame").mkdir()
        (ports / "libmp3lame" / "vcpkg.json").write_text(
            json.dumps({"name": "libmp3lame", "version": "3.100", "license": "LGPL-2.0-only"}),
            encoding="utf-8",
        )
        problems, _ = check_resolved_plan(root, manifest)
        ok = problems == []
        print(f"self-test {'ok  ' if ok else 'FAIL'} LGPL dependency is not flagged: {problems}")
        failures += 0 if ok else 1

        (ports / "libmp3lame" / "vcpkg.json").write_text(
            json.dumps({"name": "libmp3lame", "version": "3.100", "license": "GPL-2.0-or-later"}),
            encoding="utf-8",
        )
        problems, _ = check_resolved_plan(root, manifest)
        ok = len(problems) == 1
        print(f"self-test {'ok  ' if ok else 'FAIL'} GPL dependency is flagged: {problems}")
        failures += 0 if ok else 1

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "cmake").mkdir()
        (root / "cmake" / "ffmpeg.cmake").write_text(
            "set(FFMPEG_OPTIONS --disable-static --enable-shared --enable-gpl)\n", encoding="utf-8"
        )
        problems, _ = check_configure_lines(root, None)
        ok = len(problems) == 1
        print(f"self-test {'ok  ' if ok else 'FAIL'} --enable-gpl in a build input: {problems}")
        failures += 0 if ok else 1

        (root / "cmake" / "ffmpeg.cmake").write_text(
            "set(FFMPEG_OPTIONS --disable-static --enable-shared)\n", encoding="utf-8"
        )
        problems, _ = check_configure_lines(root, None)
        ok = problems == []
        print(f"self-test {'ok  ' if ok else 'FAIL'} clean configure line passes: {problems}")
        failures += 0 if ok else 1

    print(f"self-test: {failures} failure(s)")
    return 1 if failures else 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="FFmpeg licence gate")
    parser.add_argument("--root", type=Path, default=REPO_ROOT, help="repository root")
    parser.add_argument(
        "--buildtrees",
        type=Path,
        default=None,
        help="a directory holding vcpkg build logs; the FFmpeg configure line is read from them when found",
    )
    parser.add_argument("--self-test", action="store_true", help="prove each rule fires")
    args = parser.parse_args(argv)
    if args.self_test:
        return self_test()
    try:
        return run(args.root, args.buildtrees)
    except Failure as failure:
        print(f"FFmpeg licence gate: {failure}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
