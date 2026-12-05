#!/usr/bin/env python3
"""D-16: keep the built UI directory identical to the UI source.

Modes:
  sync <src_dir> <dst_dir>   copy changed files, delete stale ones
  check <src_dir> <dst_dir>  fail (exit 1) on any hash difference,
                             missing file, or extra file

Stdlib only. Relative paths are compared with forward slashes.
"""

import hashlib
import os
import shutil
import sys


def tree_hashes(root):
    hashes = {}
    for dirpath, _dirnames, filenames in os.walk(root):
        for name in filenames:
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, root).replace(os.sep, "/")
            digest = hashlib.sha256()
            with open(full, "rb") as handle:
                for chunk in iter(lambda: handle.read(65536), b""):
                    digest.update(chunk)
            hashes[rel] = digest.hexdigest()
    return hashes


def sync(src, dst):
    src_hashes = tree_hashes(src)
    dst_hashes = tree_hashes(dst) if os.path.isdir(dst) else {}
    for rel, digest in src_hashes.items():
        if dst_hashes.get(rel) != digest:
            target = os.path.join(dst, rel.replace("/", os.sep))
            os.makedirs(os.path.dirname(target), exist_ok=True)
            shutil.copyfile(os.path.join(src, rel.replace("/", os.sep)), target)
    for rel in dst_hashes:
        if rel not in src_hashes:
            os.remove(os.path.join(dst, rel.replace("/", os.sep)))
    return 0


def check(src, dst):
    if not os.path.isdir(dst):
        print(f"ui check: output directory missing: {dst}")
        return 1
    src_hashes = tree_hashes(src)
    dst_hashes = tree_hashes(dst)
    problems = []
    for rel, digest in src_hashes.items():
        if rel not in dst_hashes:
            problems.append(f"missing in output: {rel}")
        elif dst_hashes[rel] != digest:
            problems.append(f"hash differs: {rel}")
    for rel in dst_hashes:
        if rel not in src_hashes:
            problems.append(f"extra in output: {rel}")
    if problems:
        for problem in problems:
            print(f"ui check: {problem}")
        return 1
    print(f"ui check: {len(src_hashes)} files identical")
    return 0


def main(argv):
    if len(argv) != 4 or argv[1] not in ("sync", "check"):
        print("usage: sync_ui.py <sync|check> <src_dir> <dst_dir>", file=sys.stderr)
        return 2
    if argv[1] == "sync":
        return sync(argv[2], argv[3])
    return check(argv[2], argv[3])


if __name__ == "__main__":
    sys.exit(main(sys.argv))
