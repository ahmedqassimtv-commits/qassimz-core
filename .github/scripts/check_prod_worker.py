#!/usr/bin/env python3
"""D-04 gate: the shipped worker carries no test surface.

Scans one exe (the production qassimz-ipc-worker.exe) as bytes
and fails if any test-surface string is present: the demo.*
handler names and the QASSIMZ_WORKER_TEST_MODE /
QASSIMZ_WORKER_DRAIN_DELAY_MS fault-mode variables. The test
worker (qassimz-ipc-worker-test.exe) is expected to contain all
of these; this script checks the shipped exe only.

Exit codes mirror check_gtest_skips.py: 0 = clean, 1 = test
surface found, 2 = usage / unreadable input.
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

    hits = []
    for pattern in PATTERNS:
        offset = data.find(pattern)
        if offset != -1:
            hits.append((pattern.decode("ascii"), offset))

    if hits:
        for name, offset in hits:
            print(f"check_prod_worker: {exe_path}: test surface "
                  f"{name!r} at byte offset {offset}")
        return 1

    print(f"check_prod_worker: {exe_path}: clean "
          f"({len(PATTERNS)} patterns checked)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
