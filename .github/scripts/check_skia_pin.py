#!/usr/bin/env python3
"""Skia pin gate (Phase 1.5, notes section 4 gate 6).

The Skia commit is written in two places: env SKIA_COMMIT in
.github/workflows/build-skia.yml (what gets built) and QASSIMZ_SKIA_COMMIT in
cmake/SkiaImported.cmake (what gets imported). This gate fails when they
disagree, when either is not a full commit hash, and when the checked-in GN
argument files drift from the pinned decision set.

What it checks:
  1. the two pins are identical full 40-character commit hashes
  2. .github/skia/args-release.gn and args-debug.gn exist and declare every
     mandated argument with its mandated value, including the codec set and the
     compiler define that has to ride in extra_cflags
  3. the two argument files differ only in is_debug, is_official_build and the
     C runtime flag each one passes
     (the release artifact is an official build; the debug artifact cannot be,
     because Skia asserts !(is_debug && is_official_build) - see the header of
     args-debug.gn)
  4. the workflow still builds and publishes both artifacts under the
     skia-pin-<commit> release tag

Exit codes: 0 pass, 1 violation, 2 usage or IO error.
"""

import argparse
import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent

WORKFLOW = Path(".github/workflows/build-skia.yml")
IMPORT_MODULE = Path("cmake/SkiaImported.cmake")
ARGS_FILES = {
    "release": Path(".github/skia/args-release.gn"),
    "debug": Path(".github/skia/args-debug.gn"),
}

COMMIT_RE = re.compile(r"^[0-9a-f]{40}$")

# The decision set from the stack notes (section 1.2), verbatim.
MANDATED_FROM_NOTES = {
    "skia_use_icu": "true",
    "skia_use_harfbuzz": "true",
    "skia_use_freetype": "true",
    "skia_use_system_icu": "true",
    "skia_use_system_harfbuzz": "true",
    "skia_use_system_freetype2": "true",
    "skia_use_system_libpng": "true",
    "skia_use_system_zlib": "true",
    "skia_use_system_expat": "true",
    "skia_use_dawn": "false",
    "skia_enable_skparagraph": "false",
    "skia_use_direct3d": "true",
    "skia_use_vulkan": "true",
    "skia_use_gl": "false",
}

# Pinned here rather than in the notes' argument list, because the notes' decision
# table says Ganesh and both GPU arguments are gated on it being on.
PINNED_EXTRA = {
    "skia_enable_ganesh": "true",
}

# The codec set. Nothing in this tree decodes through Skia: qcore-image has its own
# decoders and qcore-codec decodes through FFmpeg, and the only Skia consumer is
# tests/skia_link_smoke.cpp, which encodes a PNG so the system libpng and zlib are
# exercised through Skia. So every decoder is off, the encoders we do not use are
# off, and the PNG encoder is on. These are decisions, not defaults: at the pinned
# commit every one of them is true except skia_use_dng_sdk, which is derived from
# the jpeg flag and zlib (gn/skia.gni:185) and is stated so a later flip of the
# jpeg flag cannot bring the DNG SDK back silently.
PINNED_CODECS = {
    "skia_use_libjpeg_turbo_decode": "false",
    "skia_use_libjpeg_turbo_encode": "false",
    "skia_use_libpng_decode": "false",
    "skia_use_libpng_encode": "true",
    "skia_use_libwebp_decode": "false",
    "skia_use_libwebp_encode": "false",
    "skia_use_wuffs": "false",
    "skia_use_dng_sdk": "false",
}

# Compiler defines that are not GN arguments of their own, so they have to ride in
# extra_cflags. Without SK_FREETYPE_MINIMUM_RUNTIME_VERSION_IS_BUILD_VERSION, Skia's
# FreeType host falls back to a runtime-version flag whose DLOPEN bit makes it
# include <dlfcn.h>, which does not exist on Windows (C1083). This is the same
# define Skia's own bundled FreeType target publishes at
# third_party/freetype2/BUILD.gn:32, and at the pinned commit the flag it clears
# controls nothing else.
REQUIRED_CFLAG_DEFINES = (
    "SK_FREETYPE_MINIMUM_RUNTIME_VERSION_IS_BUILD_VERSION=1",
)

# is_debug and is_official_build are the only values that differ between the two
# artifacts.
PER_LEG = {
    "release": {"is_debug": "false", "is_official_build": "true"},
    "debug": {"is_debug": "true", "is_official_build": "false"},
}

# The C runtime each artifact is compiled against. Skia's gn passes no /M flag of
# its own (gn/toolchain/BUILD.gn only forwards {{cflags}}), so without these the
# artifacts inherit cl.exe's default, the static CRT, and then refuse to link
# against a /MD consumer with LNK2038 RuntimeLibrary. Per leg, because the debug
# artifact is consumed by a /MDd build.
PER_LEG_CRT = {
    "release": "/MD",
    "debug": "/MDd",
}

EXPECTED_ARTIFACTS = ("skia-win-x64-release", "skia-win-x64-debug")


def read(path):
    full = REPO_ROOT / path
    if not full.is_file():
        raise SystemExit(f"check_skia_pin: missing file: {path}")
    return full.read_text(encoding="utf-8")


def parse_gn_args(text):
    args = {}
    for number, raw in enumerate(text.splitlines(), start=1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        if "=" not in line:
            print(f"  unparsable GN argument line: {raw!r}")
            continue
        key, value = line.split("=", 1)
        key = key.strip()
        value = value.strip()
        # `x += [ ... ]` appends to the list already assigned, so a later append
        # must not hide an earlier assignment: keep one entry per argument name.
        if key.endswith("+"):
            key = key[:-1].strip()
            args[key] = (args.get(key, "") + " " + value).strip()
            continue
        args[key] = value
    return args


def check_pins():
    problems = []
    workflow = read(WORKFLOW)
    module = read(IMPORT_MODULE)

    workflow_pin = None
    for line in workflow.splitlines():
        match = re.match(r"^\s*SKIA_COMMIT:\s*(\S+)\s*$", line)
        if match:
            workflow_pin = match.group(1).strip("'\"")
            break
    if workflow_pin is None:
        problems.append(f"{WORKFLOW}: no 'SKIA_COMMIT: <sha>' line under env")
        workflow_pin = "<absent>"

    module_pin = None
    match = re.search(
        r"set\(\s*QASSIMZ_SKIA_COMMIT\s+\"([0-9a-fA-F]+)\"", module)
    if match:
        module_pin = match.group(1)
    else:
        problems.append(f"{IMPORT_MODULE}: no set(QASSIMZ_SKIA_COMMIT \"<sha>\") line")
        module_pin = "<absent>"

    for label, value in (("workflow", workflow_pin), ("cmake", module_pin)):
        if value not in ("<absent>",) and not COMMIT_RE.match(value):
            problems.append(
                f"{label} pin {value!r} is not a full 40-character lowercase commit hash")

    if workflow_pin != module_pin:
        problems.append(
            "the pin disagrees between the workflow and the CMake import module:\n"
            f"    {WORKFLOW}: {workflow_pin}\n"
            f"    {IMPORT_MODULE}: {module_pin}\n"
            "    a bump changes both files in one commit")

    if workflow_pin not in ("<absent>",) and "skia-pin-" not in workflow:
        problems.append(f"{WORKFLOW}: no skia-pin-<commit> release tag")
    for artifact in EXPECTED_ARTIFACTS:
        if artifact not in workflow:
            problems.append(f"{WORKFLOW}: does not mention the {artifact} artifact")

    return problems, workflow_pin


def check_args():
    problems = []
    parsed = {}
    for leg, path in ARGS_FILES.items():
        if not (REPO_ROOT / path).is_file():
            problems.append(f"missing GN argument file: {path}")
            continue
        parsed[leg] = parse_gn_args(read(path))

    for leg, args in parsed.items():
        for key, expected in (list(MANDATED_FROM_NOTES.items()) +
                              list(PINNED_EXTRA.items()) +
                              list(PINNED_CODECS.items())):
            if key not in args:
                problems.append(f"{ARGS_FILES[leg]}: missing argument {key} = {expected}")
            elif args[key] != expected:
                problems.append(
                    f"{ARGS_FILES[leg]}: {key} = {args[key]}, the pinned value is {expected}")
        for key, expected in PER_LEG[leg].items():
            if args.get(key) != expected:
                problems.append(
                    f"{ARGS_FILES[leg]}: {key} = {args.get(key)}, expected {expected} "
                    f"for the {leg} artifact")
        cflags = args.get("extra_cflags", "")
        for define in REQUIRED_CFLAG_DEFINES:
            if f"-D{define}" not in cflags:
                problems.append(
                    f"{ARGS_FILES[leg]}: extra_cflags does not carry -D{define}; "
                    "without it Skia's FreeType host includes <dlfcn.h>, which does "
                    "not exist on Windows")
        flags = set(re.findall(r"/[A-Za-z0-9_-]+", cflags))
        wanted_crt = PER_LEG_CRT[leg]
        if wanted_crt not in flags:
            problems.append(
                f"{ARGS_FILES[leg]}: extra_cflags does not pass {wanted_crt}; without "
                "it the artifact inherits cl.exe's default static CRT and cannot link "
                "against a /MD consumer (LNK2038 RuntimeLibrary)")
        for other_crt in sorted(set(PER_LEG_CRT.values()) - {wanted_crt} & flags):
            problems.append(
                f"{ARGS_FILES[leg]}: extra_cflags passes {other_crt}, which is the "
                "other artifact's C runtime")

    if len(parsed) == 2:
        release, debug = parsed["release"], parsed["debug"]
        for key in sorted(set(release) | set(debug)):
            if key in PER_LEG["release"] or key in PER_LEG["debug"]:
                continue
            # extra_cflags carries the per-leg CRT flag (PER_LEG_CRT), so it is
            # expected to differ; every other argument must match.
            if key == "extra_cflags":
                continue
            if release.get(key) != debug.get(key):
                problems.append(
                    f"the two artifacts differ on {key} "
                    f"(release {release.get(key)!r}, debug {debug.get(key)!r}); only "
                    "is_debug and is_official_build may differ between them")

    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--quiet", action="store_true", help="print only failures")
    args = parser.parse_args()

    problems, pin = check_pins()
    problems += check_args()

    if problems:
        for problem in problems:
            print(f"check_skia_pin: {problem}")
        return 1
    if not args.quiet:
        print(
            "check_skia_pin: OK "
            f"(pin {pin} in both places; "
            f"{len(MANDATED_FROM_NOTES)} mandated GN arguments plus "
            f"{len(PINNED_EXTRA)} pinned extra and "
            f"{len(PINNED_CODECS)} pinned codec arguments in both argument files; "
            f"{len(REQUIRED_CFLAG_DEFINES)} required compiler define in extra_cflags; "
            f"CRT {PER_LEG_CRT['release']} on release and {PER_LEG_CRT['debug']} on debug; "
            "both artifacts published)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
