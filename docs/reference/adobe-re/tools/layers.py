#!/usr/bin/env python3
"""Derive module layering + centrality from the internal import graph."""
import json
import os
import sys
from collections import defaultdict, deque, Counter

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
D = os.path.join(ROOT, "_RE_Analysis", "data")
recs = [json.loads(l) for l in open(os.path.join(D, "pe_scan.jsonl"), encoding="utf-8")]

names = {os.path.basename(r["path"]).lower(): r for r in recs}
g = defaultdict(set)
rev = defaultdict(set)
for r in recs:
    src = os.path.basename(r["path"]).lower()
    for dll in set((r.get("imports") or {})) | set((r.get("delay_imports") or {})):
        d = dll.lower()
        if d != src and d in names:
            g[src].add(d)
            rev[d].add(src)

start = "adobe premiere pro.exe"
depth = {start: 0}
q = deque([start])
while q:
    n = q.popleft()
    for m in g.get(n, ()):
        if m not in depth:
            depth[m] = depth[n] + 1
            q.append(m)

levels = defaultdict(list)
for n, d in depth.items():
    levels[d].append(n)

# count how many binaries each module is used by (centrality)
cent = sorted(((len(rev[n]), n) for n in rev), reverse=True)

out = {
    "reachable_modules": len(depth),
    "unreachable_internal": len(set(names) - set(depth)),
    "levels": {str(k): sorted(v) for k, v in sorted(levels.items())},
    "level_sizes": {str(k): len(v) for k, v in sorted(levels.items())},
    "central_modules": [{"module": n, "used_by": c} for c, n in cent[:60]],
}
json.dump(out, open(os.path.join(D, "layers.json"), "w"), indent=1)

print("reachable", len(depth), "unreachable", out["unreachable_internal"])
print("level sizes", out["level_sizes"])
for c, n in cent[:25]:
    print(f"{c:5d}  {n}")
