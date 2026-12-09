#!/usr/bin/env python3
"""Decode MSVC export-name scopes to recover internal module/namespace structure."""
import csv
import json
import os
import re
import sys
from collections import Counter, defaultdict

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
D = os.path.join(ROOT, "_RE_Analysis", "data")
ART = os.path.join(ROOT, "_RE_Analysis", "artifacts")
os.makedirs(ART, exist_ok=True)

recs = [json.loads(l) for l in open(os.path.join(D, "pe_scan.jsonl"), encoding="utf-8")]

KIND = [("??_7", "vftable"), ("??_8", "vbtable"), ("??0", "ctor"), ("??1", "dtor"),
        ("??2", "new"), ("??3", "delete"), ("??4", "assign"), ("??$", "template"),
        ("??_G", "scalar_dtor"), ("??_E", "vector_dtor"), ("?", "function")]


def kind(n):
    for p, k in KIND:
        if n.startswith(p):
            return k
    return "data"


def scopes(name):
    """Return (kind, symbol, [enclosing scopes]) for an MSVC-mangled name."""
    k = kind(name)
    s = name
    for p in ("??_7", "??_8", "??_G", "??_E", "??0", "??1", "??2", "??3", "??4", "??$", "?", "?_"):
        if s.startswith(p):
            s = s[len(p):]
            break
    if s.startswith("?"):
        s = s[1:]
    parts = s.split("@")
    sym = parts[0] if parts else ""
    out = []
    for p in parts[1:]:
        if not p:
            break
        if "$" in p or p.startswith("?") or len(p) > 40:
            continue
        out.append(p)
    return k, sym, out


rows = []
ns_counter = Counter()
class_counter = Counter()
per_module = {}
for r in recs:
    ex = r.get("exports") or []
    if not ex:
        continue
    mod = os.path.basename(r["path"])
    kinds = Counter()
    scopeset = Counter()
    for e in ex:
        k, sym, sc = scopes(e)
        kinds[k] += 1
        for x in sc:
            scopeset[x] += 1
            ns_counter[x] += 1
        if sc:
            class_counter[sc[0]] += 1
    per_module[mod] = {"path": r["path"], "exports": len(ex), "kinds": dict(kinds),
                       "top_scopes": scopeset.most_common(15)}
    rows.append({"module": mod, "exports": len(ex),
                 "ctypes": kinds.get("ctor", 0), "vftables": kinds.get("vftable", 0),
                 "templates": kinds.get("template", 0),
                 "top_scopes": ",".join(f"{k}({v})" for k, v in scopeset.most_common(6))})

rows.sort(key=lambda x: -x["exports"])
with open(os.path.join(ART, "exports_by_module.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
    w.writeheader()
    w.writerows(rows)

json.dump({"modules": per_module,
           "top_scopes": ns_counter.most_common(80),
           "top_classes": class_counter.most_common(80)},
          open(os.path.join(ART, "exports_scopes.json"), "w", encoding="utf-8"),
          indent=1, ensure_ascii=False)

print("modules with exports:", len(rows))
print("top scopes:", ns_counter.most_common(25))
print("top classes:", class_counter.most_common(15))
