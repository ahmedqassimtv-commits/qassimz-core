#!/usr/bin/env python3
"""Format-level reverse engineering of Premiere Pro data files.

Covers: .prproj (gzip XML), .epr / .sqpreset / .mogrt, .spi1d LUTs,
.eve UI DSL, .aex PiPL resources, .bo/.sig shader metadata, .qml manifests.
Writes JSON summaries into the data directory.
"""
import gzip
import io
import json
import os
import re
import sys
import zipfile
import xml.etree.ElementTree as ET
from collections import Counter, defaultdict

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
OUT = os.path.abspath(sys.argv[2] if len(sys.argv) > 2 else "_RE_Analysis/data")
os.makedirs(OUT, exist_ok=True)

import pefile


def walk(exts):
    for dirpath, dirnames, filenames in os.walk(ROOT):
        dirnames[:] = [d for d in dirnames if d != "_RE_Analysis"]
        for fn in filenames:
            if os.path.splitext(fn)[1].lower() in exts:
                yield os.path.join(dirpath, fn)


def xml_profile(paths, limit=None):
    tags = Counter()
    attrs = Counter()
    root_name = Counter()
    depth_paths = Counter()
    files = []
    for p in paths[:limit] if limit else paths:
        try:
            with open(p, "rb") as fh:
                raw = fh.read()
            if raw[:2] == b"\x1f\x8b":
                raw = gzip.decompress(raw)
            root = ET.fromstring(raw)
        except Exception as exc:  # noqa: BLE001
            files.append({"path": os.path.relpath(p, ROOT), "error": str(exc)})
            continue
        root_name[root.tag] += 1
        for el in root.iter():
            tags[el.tag] += 1
            for a in el.attrib:
                attrs[a] += 1
        # structural paths (first 4 levels)
        def rec(node, prefix, d):
            if d > 4:
                return
            path = prefix + "/" + node.tag
            depth_paths[path] += 1
            for ch in node:
                rec(ch, path, d + 1)

        rec(root, "", 0)
        files.append({"path": os.path.relpath(p, ROOT), "bytes": len(raw), "root": root.tag})
    return {
        "file_count": len(files),
        "files": files[:40],
        "roots": root_name.most_common(10),
        "top_tags": tags.most_common(60),
        "unique_tags": len(tags),
        "top_attributes": attrs.most_common(40),
        "structure": depth_paths.most_common(80),
    }


def prproj_profile(paths):
    out = xml_profile(paths, limit=12)
    # attribute value samples for key tags
    samples = defaultdict(set)
    for p in paths[:6]:
        try:
            raw = gzip.open(p).read()
            root = ET.fromstring(raw)
        except Exception:
            continue
        for el in root.iter():
            if el.tag in ("Project", "Sequence", "VideoClip", "AudioClip", "Track",
                          "VideoComponent", "FilterComponent", "MasterClip", "Bin"):
                for k, v in el.attrib.items():
                    samples[el.tag + "@" + k].add(v[:80])
    out["attribute_samples"] = {k: sorted(v)[:8] for k, v in list(samples.items())[:40]}
    return out


def mogrt_profile(paths):
    out = []
    for p in paths[:6]:
        try:
            with zipfile.ZipFile(p) as z:
                names = z.namelist()
                info = {"path": os.path.relpath(p, ROOT), "entries": len(names),
                        "names": names[:40]}
                for candidate in ("definition.json", "manifest.json"):
                    if candidate in names:
                        data = z.read(candidate)[:8000].decode("utf-8", "replace")
                        info[candidate] = data
                out.append(info)
        except Exception as exc:  # noqa: BLE001
            out.append({"path": p, "error": str(exc)})
    return out


def pipl_profile(paths):
    """Extract PiPL resources from AE plugin binaries."""
    results = []
    for p in paths:
        entry = {"path": os.path.relpath(p, ROOT), "size": os.path.getsize(p)}
        try:
            pe = pefile.PE(p, fast_load=True)
            pe.parse_data_directories(
                directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_RESOURCE"],
                             pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"]])
            props = {}
            res = getattr(pe, "DIRECTORY_ENTRY_RESOURCE", None)
            for rt in getattr(res, "entries", []) or []:
                tname = rt.name.string.decode("utf-8", "replace") if rt.name else rt.id
                if tname != "PiPL":
                    continue
                for rid in getattr(rt.directory, "entries", []) or []:
                    for lang in getattr(getattr(rid, "directory", None), "entries", []) or []:
                        data = pe.get_data(lang.data.struct.OffsetToData, lang.data.struct.Size)
                        props = parse_pipl(data)
            entry["pipl"] = props
            entry["exports"] = [e.name.decode() for e in pe.DIRECTORY_ENTRY_EXPORT.symbols
                                if e.name] if hasattr(pe, "DIRECTORY_ENTRY_EXPORT") else []
            pe.close()
        except Exception as exc:  # noqa: BLE001
            entry["error"] = f"{type(exc).__name__}: {exc}"
        results.append(entry)
    return results


def parse_pipl(data):
    """Generic AE PiPL parser: version, count, then OSType/length/data records."""
    props = {}
    if len(data) < 8:
        return props
    version = int.from_bytes(data[0:4], "big")
    count = int.from_bytes(data[4:8], "big")
    props["_version"] = version
    props["_count"] = count
    off = 8
    for _ in range(min(count, 200)):
        if off + 8 > len(data):
            break
        key = data[off:off + 4].decode("latin-1")
        length = int.from_bytes(data[off + 4:off + 8], "big")
        val = data[off + 8:off + 8 + length]
        off += 8 + length
        if off % 2:
            off += 1
        if key in ("name", "catg", "kind", "vers", "parm", "oute", "ae_p", "PiPL"):
            props[key] = val.decode("latin-1", "replace").strip("\x00")
        else:
            props[key] = val.hex()[:64] + ("..." if len(val) > 32 else "")
    return props


def spi1d_profile(paths):
    out = []
    for p in paths[:5]:
        try:
            with open(p, "r", errors="replace") as fh:
                head = [next(fh).strip() for _ in range(5)]
            out.append({"path": os.path.relpath(p, ROOT), "header": head})
        except Exception as exc:  # noqa: BLE001
            out.append({"path": p, "error": str(exc)})
    return out


def shader_profile():
    base = os.path.join(ROOT, "PTX")
    out = {"ptx_files": 0, "clz": 0, "csod_dirs": 0, "cso": 0, "bo": 0, "sig": 0}
    for dirpath, dirnames, filenames in os.walk(base):
        for fn in filenames:
            ext = os.path.splitext(fn)[1].lower()
            if ext in (".ptx", ".clz", ".cso", ".bo", ".sig"):
                out[ext.lstrip(".")] = out.get(ext.lstrip("."), 0) + 1
        for d in dirnames:
            if d.endswith(".csod"):
                out["csod_dirs"] += 1
    # shader families by top-level dir
    fam = Counter()
    for entry in os.listdir(base):
        fam[entry] = len(os.listdir(os.path.join(base, entry)))
    out["families"] = fam.most_common()
    # sample .bo content
    for dirpath, _, filenames in os.walk(base):
        if "0.bo" in filenames:
            with open(os.path.join(dirpath, "0.bo"), "r", errors="replace") as fh:
                out["bo_sample"] = fh.read()[:400]
            break
    return out


def eve_profile(paths):
    verbs = Counter()
    widgets = Counter()
    for p in paths:
        try:
            txt = open(p, "r", errors="replace").read()
        except Exception:
            continue
        for m in re.finditer(r"\b([a-z_][a-z0-9_]*)\s*\(", txt):
            verbs[m.group(1)] += 1
        for m in re.finditer(r"\b(dva_[a-z0-9_]+)\b", txt):
            widgets[m.group(1)] += 1
    return {"files": len(paths), "calls": verbs.most_common(50),
            "widgets": widgets.most_common(50)}


def main():
    prproj = list(walk({".prproj"}))
    epr = list(walk({".epr"}))
    sq = list(walk({".sqpreset"}))
    mogrt = list(walk({".mogrt"}))
    aex = list(walk({".aex"}))
    spi = list(walk({".spi1d"}))
    eve = list(walk({".eve"}))

    result = {
        "prproj": prproj_profile(prproj),
        "epr": xml_profile(epr),
        "sqpreset": xml_profile(sq),
        "mogrt": mogrt_profile(mogrt),
        "spi1d": spi1d_profile(spi),
        "shaders": shader_profile(),
        "eve": eve_profile(eve),
        "counts": {"prproj": len(prproj), "epr": len(epr), "sqpreset": len(sq),
                   "mogrt": len(mogrt), "aex": len(aex), "spi1d": len(spi),
                   "eve": len(eve)},
    }
    with open(os.path.join(OUT, "formats.json"), "w", encoding="utf-8") as fh:
        json.dump(result, fh, indent=1, ensure_ascii=False)
    print("formats written", result["counts"])

    pipl = pipl_profile(aex)
    with open(os.path.join(OUT, "pipl.json"), "w", encoding="utf-8") as fh:
        json.dump(pipl, fh, indent=1, ensure_ascii=False)
    ok = sum(1 for x in pipl if x.get("pipl"))
    print(f"aex={len(pipl)} with_pipl={ok}")


if __name__ == "__main__":
    main()
