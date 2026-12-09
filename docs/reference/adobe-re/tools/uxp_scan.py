#!/usr/bin/env python3
"""Bounded analysis of UXP plugin bundles (no giant dumps)."""
import csv
import json
import os
import re
import sys
from collections import Counter

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
ART = os.path.join(ROOT, "_RE_Analysis", "artifacts")
os.makedirs(ART, exist_ok=True)
BASE = os.path.join(ROOT, "UXP", "plugins")

REQ = re.compile(r'require\(\s*["\']([^"\']{1,60})["\']\s*\)')
STR = re.compile(r'["\']([A-Za-z_$][\w$]*(?:\.[A-Za-z_$][\w$]*){1,4})["\']')
NS = ["dva", "premierepro", "photoshop", "uxp", "core", "app", "fs", "os", "fetch",
      "Torq", "spectrum", "batch", "exporter", "encoder", "mediaCore", "sequence"]

plugins = []
for d in sorted(os.listdir(BASE)):
    p = os.path.join(BASE, d)
    if not os.path.isdir(p):
        continue
    info = {"id": d, "files": 0, "bytes": 0, "ext": Counter(), "modules": Counter(),
            "api": Counter(), "torq": 0, "manifest": {}}
    mf = os.path.join(p, "manifest.json")
    if os.path.exists(mf):
        try:
            info["manifest"] = json.load(open(mf, encoding="utf-8-sig"))
        except Exception:
            pass
    for dp, _, fns in os.walk(p):
        for fn in fns:
            fp = os.path.join(dp, fn)
            info["files"] += 1
            info["bytes"] += os.path.getsize(fp)
            ext = os.path.splitext(fn)[1].lower()
            info["ext"][ext] += 1
            if ext in (".js", ".mjs"):
                try:
                    txt = open(fp, "r", encoding="utf-8", errors="replace").read()
                except Exception:
                    continue
                for m in REQ.finditer(txt):
                    info["modules"][m.group(1)] += 1
                for s in STR.finditer(txt):
                    v = s.group(1)
                    head = v.split(".")[0]
                    if head in NS:
                        info["api"][v[:48]] += 1
                info["torq"] += txt.count("Torq") + txt.count("pushTemplateNode")
    plugins.append(info)

def _minver(m):
    h = m.get("host")
    if isinstance(h, list):
        for x in h:
            if isinstance(x, dict) and x.get("app") == "premierepro":
                return str(x.get("minVersion", ""))
        h = h[0] if h else {}
    if isinstance(h, dict):
        return str(h.get("minVersion", ""))
    return ""


rows = []
for i in plugins:
    rows.append({
        "id": i["id"], "files": i["files"], "kb": round(i["bytes"] / 1024, 1),
        "js": i["ext"].get(".js", 0), "html": i["ext"].get(".html", 0),
        "css": i["ext"].get(".css", 0), "torq_markers": i["torq"],
        "top_modules": ";".join(f"{k}({v})" for k, v in i["modules"].most_common(6)),
        "top_api": ";".join(f"{k}({v})" for k, v in i["api"].most_common(6)),
        "min_version": _minver(i["manifest"]),
        "version": str(i["manifest"].get("version", "")),
    })
with open(os.path.join(ART, "uxp_plugins.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
    w.writeheader()
    w.writerows(rows)

agg = Counter()
for i in plugins:
    agg.update(i["modules"])
json.dump({"plugins": [{"id": i["id"], "files": i["files"], "bytes": i["bytes"],
                        "modules": i["modules"].most_common(20),
                        "api": i["api"].most_common(25)} for i in plugins],
           "module_histogram": agg.most_common(40)},
          open(os.path.join(ART, "uxp_analysis.json"), "w", encoding="utf-8"), indent=1)

print("plugins:", len(rows))
for r in rows:
    print(r["id"], r["files"], "files", r["kb"], "KB", "torq", r["torq_markers"])
print("top modules:", agg.most_common(15))
