#!/usr/bin/env python3
"""Error-code block gate.

Audit finding: the error-code space was not a partition. The WebView2 host
codes used 1001 and 1002 and the activation codes 1003-1010, all inside the
range `qcore::ipc::errors` had already claimed, so two modules answered to
the same number and a log line could not say which module produced it.

docs/ENGINE_API.md section 2 declares one block per module. This gate reads
the manifest below and the headers it names, and fails when:

  1. two modules declare overlapping blocks (checked before any header is
     read, so a bad manifest is reported on its own terms);
  2. a module's header declares an error code outside its own block;
  3. two modules claim the same number;
  4. one module claims the same number twice.

A constant counts as an error code when it is declared in one of the
manifest headers as `inline constexpr int NAME = NUMBER;` with NUMBER >= 1000.
That is a type-and-magnitude rule, not a name rule, and the reason is in the
tree rather than in taste: IPC, security, storage, image, doc and host name
their codes k<Module><What>, but interchange and colour declare theirs
unprefixed inside `qcore::interchange::errors` / `qcore::color::errors`
(kMalformedContainer, kLimitExceeded, kInternal), so no single name prefix
spans the tree. The non-error constants that share those headers (schema
versions, byte limits, timeouts) are declared as plain small ints,
`std::size_t` or `std::chrono::*`, so the rule skips them without an
allowlist that would go stale.

Adding an error code therefore needs no change here: it inherits its module's
block and is range-checked immediately. Adding a module needs one manifest
entry, which is the point at which a human decides where the new block lives.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

# module -> (block start, block end, headers that declare its error codes)
# Keep this in step with the table in docs/ENGINE_API.md section 2.
MANIFEST: dict[str, tuple[int, int, tuple[str, ...]]] = {
    "ipc": (1001, 1099, ("engine/qcore-ipc/include/qcore/ipc/protocol.hpp",)),
    "security": (2001, 2099, ("engine/qcore-security/include/qcore/security/errors.hpp",)),
    "storage": (3000, 3099, ("engine/qcore-storage/include/qcore/storage/errors.hpp",)),
    "image": (4000, 4099, ("engine/qcore-image/include/qcore/image/errors.hpp",)),
    # The image module owns a second block for document and format codecs; the
    # table in ENGINE_API lists it as its own row, so it is its own entry here.
    "image-format": (
        6001,
        6099,
        ("engine/qcore-image/include/qcore/image/format_errors.hpp",),
    ),
    "interchange": (5001, 5099, ("engine/qcore-interchange/include/qcore/interchange/errors.hpp",)),
    "color": (7001, 7099, ("engine/qcore-color/include/qcore/color/errors.hpp",)),
    "doc": (8000, 8099, ("engine/qcore-doc/include/qcore/doc/errors.hpp",)),
    "fonts": (
        11001,
        11099,
        ("engine/qcore-fonts/include/qcore/fonts/errors.hpp",),
    ),
    "audio": (
        12001,
        12099,
        ("engine/qcore-audio/include/qcore/audio/errors.hpp",),
    ),
    "text": (
        13001,
        13099,
        ("engine/qcore-text/include/qcore/text/errors.hpp",),
    ),
    "video": (
        14001,
        14099,
        ("engine/qcore-video/include/qcore/video/errors.hpp",),
    ),
    "host": (
        9001,
        9099,
        (
            "engine/qcore-host/include/qcore/host/webview.hpp",
            "engine/qcore-host/include/qcore/host/activation.hpp",
        ),
    ),
    "plugin": (
        10001,
        10099,
        (
            "engine/qcore-plugin/include/qcore/plugin/errors.hpp",
            "engine/qcore-plugin/include/qcore/plugin/aex/errors.hpp",
        ),
    ),
}

# The common codes are a block of their own and no module may claim them.
COMMON = (0, 5)

CONST_RE = re.compile(r"inline\s+constexpr\s+int\s+(\w+)\s*=\s*(\d+)\s*;")
MIN_ERROR_CODE = 1000


def fail(message: str) -> None:
    print("error-code block gate: FAIL")
    print(message)
    raise SystemExit(1)


def check_blocks_disjoint() -> None:
    items = sorted(MANIFEST.items(), key=lambda kv: kv[1][0])
    for index, (name, (start, end, _headers)) in enumerate(items):
        if start > end:
            fail(f"{name}: block {start}-{end} is empty or inverted")
        if start <= COMMON[1] and end >= COMMON[0]:
            fail(
                f"{name}: block {start}-{end} overlaps the common codes "
                f"{COMMON[0]}-{COMMON[1]}"
            )
        for other_name, (other_start, other_end, _other_headers) in items[index + 1 :]:
            if start <= other_end and other_start <= end:
                fail(
                    f"blocks overlap: {name} {start}-{end} and "
                    f"{other_name} {other_start}-{other_end}"
                )


def collect() -> list[tuple[str, str, str, int]]:
    """Return (module, header, name, value) for every error-code constant."""
    found: list[tuple[str, str, str, int]] = []
    for module, (_start, _end, headers) in MANIFEST.items():
        for header in headers:
            path = REPO_ROOT / header
            if not path.is_file():
                fail(f"{module}: manifest names {header}, which does not exist")
            text = path.read_text(encoding="utf-8")
            constants = CONST_RE.findall(text)
            if not constants:
                fail(
                    f"{module}: {header} declares no `inline constexpr int` "
                    "constant, so the manifest entry cannot be checked"
                )
            for name, value in constants:
                if int(value) >= MIN_ERROR_CODE:
                    found.append((module, header, name, int(value)))
    return found


def check_ranges(found: list[tuple[str, str, str, int]]) -> None:
    for module, header, name, value in found:
        start, end, _headers = MANIFEST[module]
        if not start <= value <= end:
            fail(
                f"{module}: {name} = {value} in {header} is outside the "
                f"module's block {start}-{end}"
            )


def check_unique(found: list[tuple[str, str, str, int]]) -> None:
    owners: dict[int, tuple[str, str]] = {}
    per_module: dict[tuple[str, int], str] = {}
    for module, _header, name, value in found:
        previous = owners.get(value)
        if previous is not None and previous[0] != module:
            fail(
                f"{value} is claimed by two modules: {previous[0]} ({previous[1]}) "
                f"and {module} ({name})"
            )
        owners[value] = (module, name)
        key = (module, value)
        if key in per_module:
            fail(
                f"{module} claims {value} twice: {per_module[key]} and {name}"
            )
        per_module[key] = name


def main() -> int:
    check_blocks_disjoint()
    found = collect()
    check_ranges(found)
    check_unique(found)

    per_module: dict[str, int] = {}
    for module, _header, _name, _value in found:
        per_module[module] = per_module.get(module, 0) + 1
    print("error-code block gate: OK")
    for module, (start, end, _headers) in sorted(
        MANIFEST.items(), key=lambda kv: kv[1][0]
    ):
        print(f"  {module:<12} block {start}-{end}  codes {per_module.get(module, 0)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
