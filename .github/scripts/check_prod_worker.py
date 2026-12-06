#!/usr/bin/env python3
"""D-04 gate: no known demo strings in the shipped worker.

Scans one exe (the production qassimz-ipc-worker.exe) as bytes
and fails if any known demo/test string is present in ASCII
or UTF-16LE form: the demo.* handler names and the
QASSIMZ_WORKER_TEST_MODE / QASSIMZ_WORKER_DRAIN_DELAY_MS
fault-mode variables. The test worker
(qassimz-ipc-worker-test.exe) is expected to contain all of
these; this script checks the shipped exe only.

What this proves is exactly the scan: no known demo strings
in ASCII or UTF-16LE. A renamed or split string would not be
caught; the D-04 production/test split (separate object
library, no QASSIMZ_TESTING in the shipped build) is the
structural guarantee, and this scan is its tripwire.

Exit codes mirror check_gtest_skips.py: 0 = clean, 1 = known
demo string found, 2 = usage / unreadable input.
"""

import sys

PATTERNS = [
    b"demo.",
    b"demo.echo",
    b"demo.delay",
    b"demo.shutdown",
    b"demo.envcheck",
    b"demo.spawn",
    b"QASSIMZ_WORKER_TEST_MODE",
    b"QASSIMZ_WORKER_DRAIN_DELAY_MS",
]


def find_hits(data: bytes) -> list[tuple[str, str, int]]:
    """(pattern, encoding, offset) for every known demo string
    present in ASCII or UTF-16LE form."""
    hits = []
    for pattern in PATTERNS:
        name = pattern.decode("ascii")
        offset = data.find(pattern)
        if offset != -1:
            hits.append((name, "ASCII", offset))
        utf16 = name.encode("utf-16-le")
        offset = data.find(utf16)
        if offset != -1:
            hits.append((name, "UTF-16LE", offset))
    return hits


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print("usage: check_prod_worker.py <exe-path>", file=sys.stderr)
        return 2
    exe_path = argv[1]
    try:
        with open(exe_path, "rb") as handle:
            data = handle.read()
    except OSError as error:
        print(f"check_prod_worker: cannot read {exe_path}: {error}",
              file=sys.stderr)
        return 2

    hits = find_hits(data)
    if hits:
        for name, encoding, offset in hits:
            print(f"check_prod_worker: {exe_path}: known demo string "
                  f"{name!r} ({encoding}) at byte offset {offset}")
        return 1

    print(f"check_prod_worker: {exe_path}: clean "
          f"({len(PATTERNS)} patterns checked in ASCII and UTF-16LE)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
