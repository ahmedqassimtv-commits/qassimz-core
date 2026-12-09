#!/usr/bin/env python3
"""Curated fact extraction -> CSV/TXT artifacts for the dossier."""
import csv
import json
import os
import re
import sys
import xml.etree.ElementTree as ET

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
D = os.path.join(ROOT, "_RE_Analysis", "data")
S = os.path.join(D, "strings")
ART = os.path.join(ROOT, "_RE_Analysis", "artifacts")
os.makedirs(ART, exist_ok=True)

recs = [json.loads(l) for l in open(os.path.join(D, "pe_scan.jsonl"), encoding="utf-8")]

ENTRY = {"xImportEntry", "xSDKExport", "xTransmitEntry", "xPlayEntry", "xRendererEntry",
         "xProjectConverterEntry", "xProjectConverterEntryWithAAFSupport",
         "PluginDataEntryFunction", "PluginDataEntryFunction2", "EffectMain",
         "EffectMainExtra", "EffectMainExtra2", "FilterMain", "MainEntry",
         "xGPUFilterEntry", "AEPluginMain", "xPreviewEntry"}

# ---------- plugins ----------
rows = []
for r in recs:
    ext = os.path.splitext(r["path"])[1].lower()
    if ext not in (".aex", ".prm", ".8bx", ".8bf", ".8bi", ".vst3"):
        continue
    ex = [e for e in (r.get("exports") or []) if not e.startswith("?")]
    entries = sorted(set(ex) & ENTRY)
    rows.append({
        "name": os.path.basename(r["path"]),
        "ext": ext,
        "path": r["path"],
        "size": r["size"],
        "entrypoints": ";".join(entries),
        "other_exports": ";".join(sorted(set(ex) - ENTRY)[:5]),
        "export_count": r["export_count"],
        "imports": len(r.get("imports") or {}),
        "build_utc": (r.get("timestamp") or "")[:19],
        "description": (r.get("version") or {}).get("FileDescription", ""),
        "company": (r.get("version") or {}).get("CompanyName", ""),
    })
rows.sort(key=lambda x: (x["ext"], x["name"].lower()))
with open(os.path.join(ART, "plugins.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
    w.writeheader()
    w.writerows(rows)

# ---------- ExtendScript DOM surface ----------
def script_names(fname):
    p = os.path.join(S, fname)
    out = set()
    if not os.path.exists(p):
        return out
    for line in open(p, encoding="utf-8", errors="replace"):
        s = line.strip()
        if not s or len(s) > 60:
            continue
        if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]{2,}", s) and not s.islower():
            out.add(s)
        elif re.fullmatch(r"[a-z]+([A-Z][A-Za-z0-9]*)+", s):
            out.add(s)
    return out

es = sorted(script_names("ScriptLayerPPro_dll.txt") | script_names("ScriptLayerPProQE_dll.txt"))
with open(os.path.join(ART, "extendscript_dom_symbols.txt"), "w", encoding="utf-8") as fh:
    fh.write("\n".join(es))

# ---------- misc string mining ----------
def lines(fname):
    p = os.path.join(S, fname)
    return open(p, encoding="utf-8", errors="replace").read().splitlines() if os.path.exists(p) else []

allstr = []
for f in os.listdir(S):
    if f.endswith(".txt"):
        allstr += lines(f)

switches = sorted({s.split()[0] for s in allstr if re.match(r"^--?[a-zA-Z][\w:-]{1,40}$", s.split()[0] if s.split() else "")})
reg = sorted({s for s in allstr if re.match(r"^(SOFTWARE|Software)\\[\\A-Za-z0-9_.]+$", s)})
urls = sorted({s for s in allstr if s.startswith(("http://", "https://"))})
for name, data in (("switches.txt", switches), ("registry_keys.txt", reg), ("urls.txt", urls)):
    with open(os.path.join(ART, name), "w", encoding="utf-8") as fh:
        fh.write("\n".join(data))

# ---------- models ----------
models = json.load(open(os.path.join(ROOT, "MLModels", "model_metadata.json"), encoding="utf-8"))
mrows = []
for k, v in models.items():
    ins = ";".join(i.get("feature_name", "") for i in v.get("model_inputs", []))
    outs = ";".join(o.get("feature_name", "") for o in v.get("model_outputs", []))
    fmts = ";".join(f.get("format", "") for f in v.get("available_formats", []))
    mrows.append({"model": k, "module": v.get("module_name", ""),
                  "module_uuid": v.get("module_uuid", ""), "formats": fmts,
                  "inputs": ins, "outputs": outs,
                  "bundle": v.get("module_bundle_type", ""),
                  "version": v.get("model_version", "")})
with open(os.path.join(ART, "ml_models.csv"), "w", newline="", encoding="utf-8-sig") as fh:
    w = csv.DictWriter(fh, fieldnames=list(mrows[0].keys()))
    w.writeheader()
    w.writerows(mrows)

# ---------- workspace layout ----------
try:
    t = ET.parse(os.path.join(ROOT, "xml", "EDITINGWORKSPACELAYOUT.xml"))
    tags = {}
    for el in t.iter():
        tags[el.tag] = tags.get(el.tag, 0) + 1
    top = sorted(tags.items(), key=lambda kv: -kv[1])[:25]
    json.dump({"top_tags": top, "count": sum(tags.values())},
              open(os.path.join(ART, "workspace_layout.json"), "w"), indent=1)
except Exception as exc:  # noqa: BLE001
    print("workspace error", exc)

# ---------- summary numbers ----------
summary = {
    "plugins": len(rows),
    "plugins_by_ext": {ext: sum(1 for r in rows if r["ext"] == ext) for ext in {r["ext"] for r in rows}},
    "entrypoint_histogram": {},
    "es_symbols": len(es),
    "switches": len(switches),
    "registry_keys": len(reg),
    "urls": len(urls),
    "models": len(mrows),
}
from collections import Counter
c = Counter()
for r in rows:
    for e in r["entrypoints"].split(";"):
        if e:
            c[e] += 1
summary["entrypoint_histogram"] = c.most_common()
json.dump(summary, open(os.path.join(ART, "summary.json"), "w"), indent=1)
print(json.dumps(summary, indent=1))
