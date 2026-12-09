#!/usr/bin/env python3
"""Schema extraction for the 994 .epr export/import presets."""
import csv
import glob
import json
import os
import sys
import xml.etree.ElementTree as ET
from collections import Counter, defaultdict

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
ART = os.path.join(ROOT, "_RE_Analysis", "artifacts")

files = sorted(glob.glob(os.path.join(ROOT, "**", "*.epr"), recursive=True))
EPR = {e.lower() for e in (".epr",)}
files = [f for f in files if os.path.splitext(f)[1].lower() in EPR]

tag_counts = Counter()
identifiers = Counter()
aux_types = Counter()
per_file = []
param_children = defaultdict(Counter)

for p in files:
    try:
        root = ET.parse(p).getroot()
    except Exception as exc:  # noqa: BLE001
        per_file.append({"file": os.path.relpath(p, ROOT), "error": str(exc)[:60]})
        continue
    params = list(root.iter("ExporterParam"))
    ids = set()
    for el in root.iter():
        tag_counts[el.tag] += 1
    for prm in params:
        for ch in prm:
            param_children[ch.tag][ch.text.strip()[:60] if ch.text else ""] += 1
        for pid in prm.iter("ParamIdentifier"):
            if pid.text:
                ids.add(pid.text.strip())
                identifiers[pid.text.strip()] += 1
        for at in prm.iter("ParamAuxType"):
            if at.text:
                aux_types[at.text.strip()] += 1
    per_file.append({
        "file": os.path.relpath(p, ROOT),
        "params": len(params),
        "unique_identifiers": len(ids),
        "bytes": os.path.getsize(p),
    })

with open(os.path.join(ART, "epr_files.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.DictWriter(fh, fieldnames=["file", "params", "unique_identifiers", "bytes", "error"])
    w.writeheader()
    for r in per_file:
        w.writerow(r)

with open(os.path.join(ART, "epr_tags.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.writer(fh)
    w.writerow(["tag", "occurrences"])
    for t, n in tag_counts.most_common():
        w.writerow([t, n])

with open(os.path.join(ART, "epr_param_identifiers.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.writer(fh)
    w.writerow(["identifier", "presets", "child_tags"])
    for i, n in identifiers.most_common(400):
        kids = ",".join(sorted(param_children)[:0])
        w.writerow([i, n, kids])

json.dump({
    "files": len(files),
    "total_params": sum(r.get("params", 0) for r in per_file),
    "unique_tags": len(tag_counts),
    "top_tags": tag_counts.most_common(40),
    "top_identifiers": identifiers.most_common(60),
    "aux_types": aux_types.most_common(20),
    "param_child_tags": {k: v.most_common(5) for k, v in list(param_children.items())[:25]},
    "largest": sorted([r for r in per_file if "params" in r], key=lambda r: -r["params"])[:10],
}, open(os.path.join(ART, "epr_schema.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)

print("epr files:", len(files))
print("total ExporterParam:", sum(r.get("params", 0) for r in per_file))
print("unique tags:", len(tag_counts))
print("top tags:", tag_counts.most_common(10))
print("top ids:", identifiers.most_common(12))
