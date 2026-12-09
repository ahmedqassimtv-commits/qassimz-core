#!/usr/bin/env python3
"""Aggregate PE scan data into architecture-level facts."""
import json
import os
import re
import sys
from collections import Counter, defaultdict

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
DATA = os.path.join(ROOT, "_RE_Analysis", "data")
recs = [json.loads(line) for line in open(os.path.join(DATA, "pe_scan.jsonl"), encoding="utf-8")]

by_path = {r["path"]: r for r in recs}


def norm(name):
    return name.lower()


# ---------- dependency graph ----------
edges = []
for r in recs:
    src = os.path.basename(r["path"]).lower()
    for dll, cnt in (r.get("imports") or {}).items():
        edges.append((src, dll.lower(), cnt, "import"))
    for dll, cnt in (r.get("delay_imports") or {}).items():
        edges.append((src, dll.lower(), cnt, "delay"))

known = {os.path.basename(p).lower() for p in by_path}
indeg = Counter()
outdeg = Counter()
for s, d, c, kind in edges:
    outdeg[s] += 1
    indeg[d] += 1

internal_edges = [(s, d, c, k) for s, d, c, k in edges if d in known]
external_edges = [(s, d, c, k) for s, d, c, k in edges if d not in known]

# ---------- PDB / build provenance ----------
pdbs = [r["debug"]["pdb"] for r in recs if r.get("debug") and r["debug"].get("pdb")]
pdb_roots = Counter()
for p in pdbs:
    m = re.match(r"^([A-Za-z]:\\[^\\]+\\[^\\]+\\)", p.replace("/", "\\"))
    if m:
        pdb_roots[m.group(1)] += 1
    else:
        pdb_roots["<relative>"] += 1
pdb_samples = {}
for r in recs:
    if r.get("debug") and r["debug"].get("pdb"):
        pdb_samples.setdefault(os.path.dirname(r["debug"]["pdb"]), []).append((r["path"], r["debug"]["pdb"]))

# ---------- toolchain ----------
linkers = Counter(r.get("linker") for r in recs)
timestamps = Counter((r.get("timestamp") or "")[:10] for r in recs)
machines = Counter(r.get("machine") for r in recs)
subsystems = Counter(r.get("subsystem") for r in recs)
signed = sum(1 for r in recs if r.get("has_signature"))

# ---------- plugin exports ----------
aex = [r for r in recs if r["path"].lower().endswith(".aex")]
prm = [r for r in recs if r["path"].lower().endswith(".prm")]
plugin_exports = Counter()
for r in aex + prm:
    for e in r.get("exports") or []:
        plugin_exports[e] += 1

# ---------- subsystem classification ----------
def subsystem(path):
    p = path.lower()
    base = os.path.basename(p)
    if p.startswith("plugins"):
        if p.startswith("plugins\\(aftereffectslib)"):
            return "AE plugin host (AE effects/formats)"
        return "Premiere native plugins"
    if p.startswith("cephtmlengine"):
        return "CEPHtmlEngine (CEF runtime)"
    if p.startswith("cep"):
        return "CEP extensions"
    if p.startswith("uxp"):
        return "UXP extensions"
    if p.startswith("ptx"):
        return "GPU shader kernels"
    if base.startswith("dva"):
        return "DVA core framework"
    if base.startswith("mc_"):
        return "MainConcept codecs"
    if base.startswith(("ipp", "mkl", "svml")):
        return "Intel performance libs"
    if base in ("adobe premiere pro.exe", "pproheadless.exe", "dynamiclinkmanager.exe"):
        return "Executables"
    if base.startswith(("handler",)):
        return "UI panel handlers"
    if base.startswith(("importer", "exporter", "encoder", "renderer", "player")):
        return "Media pipeline"
    return "Support libraries"


subs = defaultdict(list)
for r in recs:
    subs[subsystem(r["path"])].append(r["path"])

# ---------- size by subsystem ----------
sub_bytes = defaultdict(int)
for r in recs:
    sub_bytes[subsystem(r["path"])] += r["size"]

out = {
    "binary_count": len(recs),
    "signed_count": signed,
    "machine": machines.most_common(),
    "subsystems": subsystems.most_common(),
    "linkers": linkers.most_common(10),
    "build_dates": timestamps.most_common(15),
    "pdb_root_patterns": pdb_roots.most_common(10),
    "pdb_dirs": [{"dir": k, "count": len(v), "sample_file": v[0][0], "sample_pdb": v[0][1]}
                 for k, v in sorted(pdb_samples.items(), key=lambda kv: -len(kv[1]))[:25]],
    "top_indegree": indeg.most_common(40),
    "top_outdegree": outdeg.most_common(25),
    "external_deps": Counter(d for _, d, _, _ in external_edges).most_common(30),
    "internal_edge_count": len(internal_edges),
    "aex_count": len(aex),
    "prm_count": len(prm),
    "plugin_exports": plugin_exports.most_common(30),
    "aex_exports_sample": sorted({e for r in aex for e in (r.get("exports") or [])})[:40],
    "prm_exports_sample": sorted({e for r in prm for e in (r.get("exports") or [])})[:60],
    "subsystems_detail": {k: {"count": len(v), "bytes": sub_bytes[k]} for k, v in
                          sorted(subs.items(), key=lambda kv: -len(kv[1]))},
}
json.dump(out, open(os.path.join(DATA, "aggregate.json"), "w", encoding="utf-8"),
          indent=1, ensure_ascii=False)

# DOT graph for internal binaries (skip noisy leaf-only nodes)
with open(os.path.join(DATA, "dependency_graph.dot"), "w", encoding="utf-8") as fh:
    fh.write("digraph PPro {\n  rankdir=LR;\n  node [shape=box,fontsize=9];\n")
    seen = set()
    for s, d, c, k in internal_edges:
        if s in known and d in known and s != d and c >= 1:
            el = f'"{s}" -> "{d}"' + (" [style=dashed]" if k == "delay" else "")
            if el not in seen:
                fh.write("  " + el + ";\n")
                seen.add(el)
    fh.write("}\n")

# adjacency JSON
adj = defaultdict(list)
for s, d, c, k in internal_edges:
    adj[s].append({"to": d, "symbols": c, "kind": k})
json.dump(adj, open(os.path.join(DATA, "dependency_graph.json"), "w", encoding="utf-8"),
          indent=0, ensure_ascii=False)

print(json.dumps({k: out[k] for k in ("binary_count", "signed_count", "aex_count", "prm_count",
                                      "internal_edge_count")}, indent=1))
print("top indegree:", out["top_indegree"][:15])
print("linkers:", out["linkers"][:4])
print("pdb roots:", out["pdb_root_patterns"][:6])
