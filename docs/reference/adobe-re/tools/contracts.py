#!/usr/bin/env python3
"""Plugin -> host contract: what .prm/.aex actually import from Premiere modules."""
import csv
import json
import os
import sys
from collections import Counter, defaultdict

import pefile

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
ART = os.path.join(ROOT, "_RE_Analysis", "artifacts")
os.makedirs(ART, exist_ok=True)

SYSTEM = ("api-ms-win", "kernel32", "user32", "gdi32", "advapi32", "shell32", "ole32",
          "oleaut32", "shlwapi", "ws2_32", "winmm", "version", "comctl32", "comdlg32",
          "uxtheme", "dwmapi", "dbghelp", "psapi", "crypt32", "secur32", "winhttp",
          "msvcp", "vcruntime", "concrt", "ucrtbase", "msvcrt", "ntdll", "setupapi",
          "imm32", "mpr", "netapi32", "userenv", "wtsapi32", "d3d", "dxgi", "opengl",
          "mfc", "atl", "mscoree", "rpcrt4", "iphlpapi", "dnsapi", "bcrypt", "ncrypt")


def is_system(dll):
    d = dll.lower()
    return any(d.startswith(s) or s in d for s in SYSTEM)


plugins = []
for dirpath, dirnames, filenames in os.walk(os.path.join(ROOT, "PlugIns")):
    for fn in filenames:
        if os.path.splitext(fn)[1].lower() in (".prm", ".aex"):
            plugins.append(os.path.join(dirpath, fn))

rows = []
host_funcs = Counter()
host_func_plugins = defaultdict(set)
mod_usage = Counter()
api_by_family = defaultdict(Counter)

for p in plugins:
    fam = "aex" if p.lower().endswith(".aex") else "prm"
    entry = {"plugin": os.path.basename(p), "family": fam, "size": os.path.getsize(p)}
    try:
        pe = pefile.PE(p, fast_load=True)
        pe.parse_data_directories(directories=[
            pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
        deps = {}
        for imp in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []) or []:
            dll = imp.dll.decode("utf-8", "replace")
            deps[dll] = len(imp.imports)
            mod_usage[dll] += 1
            if is_system(dll):
                continue
            for s in imp.imports:
                name = s.name.decode("utf-8", "replace") if s.name else f"ord{s.ordinal}"
                host_funcs[name] += 1
                host_func_plugins[name].add(os.path.basename(p))
                api_by_family[fam][name] += 1
        entry["host_deps"] = ";".join(f"{k}({v})" for k, v in
                                      sorted(deps.items(), key=lambda kv: -kv[1])
                                      if not is_system(k))
        entry["dep_count"] = len(deps)
        pe.close()
    except Exception as exc:  # noqa: BLE001
        entry["error"] = str(exc)[:80]
    rows.append(entry)

rows.sort(key=lambda r: (r["family"], r["plugin"].lower()))
with open(os.path.join(ART, "plugin_host_imports.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.DictWriter(fh, fieldnames=["plugin", "family", "size", "dep_count", "host_deps", "error"])
    w.writeheader()
    for r in rows:
        w.writerow(r)

with open(os.path.join(ART, "plugin_host_api.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.writer(fh)
    w.writerow(["imported_symbol", "plugins_using", "occurrences"])
    for name, n in host_funcs.most_common(300):
        w.writerow([name, len(host_func_plugins[name]), n])

json.dump({"plugins": len(rows),
           "families": Counter(r["family"] for r in rows),
           "modules": mod_usage.most_common(60),
           "top_host_symbols": host_funcs.most_common(120),
           "aex_top": api_by_family["aex"].most_common(40),
           "prm_top": api_by_family["prm"].most_common(60)},
          open(os.path.join(ART, "plugin_contracts.json"), "w", encoding="utf-8"),
          indent=1, ensure_ascii=False)

print("plugins:", len(rows), Counter(r["family"] for r in rows))
print("top modules:", mod_usage.most_common(12))
print("top host symbols:", host_funcs.most_common(15))
