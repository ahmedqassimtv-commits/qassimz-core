#!/usr/bin/env python3
"""Full .prproj schema inventory across all bundled template projects."""
import csv
import glob
import gzip
import json
import os
import sys
import xml.etree.ElementTree as ET
from collections import Counter, defaultdict

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
ART = os.path.join(ROOT, "_RE_Analysis", "artifacts")
os.makedirs(ART, exist_ok=True)

paths = sorted(glob.glob(os.path.join(ROOT, "TemplateProjects", "*", "*.prproj")))
tags = Counter()
tag_files = defaultdict(set)
attrs = Counter()
parents = defaultdict(Counter)
values = defaultdict(set)
depth_paths = Counter()
roots = Counter()

for p in paths:
    try:
        root = ET.fromstring(gzip.open(p).read())
    except Exception:
        continue
    roots[root.tag] += 1

    def rec(node, parent, path, d):
        tags[node.tag] += 1
        tag_files[node.tag].add(os.path.basename(p))
        if parent:
            parents[node.tag][parent] += 1
        for a, v in node.attrib.items():
            attrs[a] += 1
            if a in ("ClassID", "ObjectUID", "ObjectURef") and len(values[a]) < 40:
                values[a].add(v)
        if d <= 5:
            depth_paths[path + "/" + node.tag] += 1
        for ch in node:
            rec(ch, node.tag, path + "/" + node.tag, d + 1)

    rec(root, None, "", 0)

with open(os.path.join(ART, "prproj_tags.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.writer(fh)
    w.writerow(["tag", "occurrences", "files", "parent_tags", "sample_classids"])
    for tag, n in tags.most_common():
        w.writerow([tag, n, len(tag_files[tag]),
                    ";".join(f"{k}({v})" for k, v in parents[tag].most_common(3)),
                    ";".join(sorted(values["ClassID"])[:2]) if tag in ("Sequence", "VideoClip") else ""])

with open(os.path.join(ART, "prproj_attrs.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.writer(fh)
    w.writerow(["attribute", "occurrences", "distinct_samples"])
    for a, n in attrs.most_common():
        w.writerow([a, n, len(values[a])])

with open(os.path.join(ART, "prproj_paths.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.writer(fh)
    w.writerow(["path", "occurrences"])
    for p_, n in depth_paths.most_common(200):
        w.writerow([p_, n])

summary = {"files": len(paths), "roots": roots.most_common(),
           "unique_tags": len(tags), "unique_attrs": len(attrs),
           "total_elements": sum(tags.values()),
           "classid_samples": sorted(values["ClassID"])[:40],
           "objectuid_samples": sorted(values["ObjectUID"])[:20]}
json.dump(summary, open(os.path.join(ART, "prproj_summary.json"), "w"), indent=1)
print(json.dumps({k: summary[k] for k in ("files", "unique_tags", "unique_attrs", "total_elements")}, indent=1))
print("top tags:", tags.most_common(12))
print("top attrs:", attrs.most_common(8))
