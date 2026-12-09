#!/usr/bin/env python3
"""Misc static facts: version resources, manifests, localization, domains."""
import csv
import glob
import json
import os
import re
import sys
import xml.etree.ElementTree as ET
from collections import Counter
from urllib.parse import urlparse

import pefile

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
ART = os.path.join(ROOT, "_RE_Analysis", "artifacts")
D = os.path.join(ROOT, "_RE_Analysis", "data")

recs = [json.loads(l) for l in open(os.path.join(D, "pe_scan.jsonl"), encoding="utf-8")]

# ---- version resources ----
rows = []
for r in recs:
    v = r.get("version") or {}
    if not v:
        continue
    rows.append({
        "path": r["path"], "size": r["size"],
        "description": v.get("FileDescription", ""),
        "company": v.get("CompanyName", ""),
        "product": v.get("ProductName", ""),
        "file_version": v.get("FileVersion", ""),
        "original": v.get("OriginalFilename", ""),
        "copyright": v.get("LegalCopyright", "")[:80],
    })
with open(os.path.join(ART, "version_resources.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
    w.writeheader()
    w.writerows(rows)

companies = Counter(r["company"] for r in rows)
products = Counter(r["product"] for r in rows)

# ---- manifests of executables ----
manifests = []
for exe in glob.glob(os.path.join(ROOT, "**", "*.exe"), recursive=True):
    try:
        pe = pefile.PE(exe, fast_load=True)
        pe.parse_data_directories(directories=[
            pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_RESOURCE"]])
        blob = None
        res = getattr(pe, "DIRECTORY_ENTRY_RESOURCE", None)
        for rt in getattr(res, "entries", []) or []:
            if (rt.name.string.decode("utf-8", "replace") if rt.name else rt.id) in ("24", 24, "RT_MANIFEST"):
                for rid in getattr(rt.directory, "entries", []) or []:
                    for lang in getattr(getattr(rid, "directory", None), "entries", []) or []:
                        blob = pe.get_data(lang.data.struct.OffsetToData, lang.data.struct.Size)
        pe.close()
        if not blob:
            continue
        txt = blob.decode("utf-8", "replace")
        el = None
        try:
            el = ET.fromstring(blob)
        except Exception:
            el = None
        info = {
            "exe": os.path.relpath(exe, ROOT),
            "size": os.path.getsize(exe),
            "requested_execution_level": "",
            "dpi_aware": "true" if "dpiAware" in txt else "",
            "long_path": "yes" if "longPathAware" in txt else "",
            "supported_os": "yes" if "supportedOS" in txt else "",
            "utf8_cp": "yes" if 'activeCodePage' in txt and 'UTF-8' in txt else "",
        }
        m = re.search(r'level="([^"]+)"', txt)
        if m:
            info["requested_execution_level"] = m.group(1)
        manifests.append(info)
    except Exception:
        continue

with open(os.path.join(ART, "exe_manifests.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.DictWriter(fh, fieldnames=list(manifests[0].keys()) if manifests else ["exe"])
    w.writeheader()
    for m in manifests:
        w.writerow(m)

# ---- localization ----
zrows = []
for d in sorted(os.listdir(os.path.join(ROOT, "zstring"))):
    fp = os.path.join(ROOT, "zstring", d, "localizabledictionary.dat")
    if not os.path.exists(fp):
        continue
    n = 0
    keys = set()
    for line in open(fp, "r", encoding="utf-8", errors="replace"):
        m = re.match(r'^"\$\$\$/([^=]+)=', line)
        if m:
            n += 1
            keys.add(m.group(1))
    zrows.append({"locale": d, "strings": n, "unique_keys": len(keys),
                  "bytes": os.path.getsize(fp)})
with open(os.path.join(ART, "localization.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.DictWriter(fh, fieldnames=["locale", "strings", "unique_keys", "bytes"])
    w.writeheader()
    w.writerows(zrows)

# ---- domains from extracted URLs ----
urls = open(os.path.join(ART, "urls.txt"), encoding="utf-8").read().splitlines()
doms = Counter()
for u in urls:
    try:
        host = urlparse(u).hostname or ""
    except Exception:
        host = ""
    if host:
        doms[host] += 1
with open(os.path.join(ART, "domains.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.writer(fh)
    w.writerow(["domain", "occurrences"])
    for d_, n in doms.most_common():
        w.writerow([d_, n])

json.dump({
    "binaries_with_version": len(rows),
    "companies": companies.most_common(10),
    "products": products.most_common(15),
    "manifests": manifests,
    "locales": zrows,
    "domains": doms.most_common(40),
}, open(os.path.join(ART, "misc_facts.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)

print("version rows", len(rows), "manifests", len(manifests), "locales", len(zrows))
print("companies", companies.most_common(5))
print("locales sample", zrows[:3])
print("domains", doms.most_common(12))
