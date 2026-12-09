#!/usr/bin/env python3
"""Static PE inventory scanner for the Premiere Pro 2025 installation.

Walks every .exe/.dll under the install root, extracts headers, sections,
entropy, imports (normal + delay), exports, debug/PDB path, resources and
version info, and writes JSONL + CSV summaries.
"""
import csv
import hashlib
import json
import math
import os
import sys
import datetime as dt
from collections import Counter

import pefile

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
OUT = os.path.abspath(sys.argv[2] if len(sys.argv) > 2 else "_RE_Analysis/data")


def entropy(data: bytes) -> float:
    if not data:
        return 0.0
    counts = Counter(data)
    n = len(data)
    return -sum((c / n) * math.log2(c / n) for c in counts.values())


def version_strings(pe):
    out = {}
    try:
        if not hasattr(pe, "FileInfo") or not pe.FileInfo:
            return out
        for entry in pe.FileInfo:
            for fi in entry:
                if fi.Key == b"StringFileInfo":
                    for st in fi.StringTable:
                        for k, v in st.entries.items():
                            key = k.decode("utf-8", "replace")
                            if key not in out:
                                out[key] = v.decode("utf-8", "replace")
                elif fi.Key == b"VarFileInfo":
                    for vs in fi.Var:
                        out.setdefault("Translation", str(vs.entry))
    except Exception:
        pass
    return out


def pdb_path(pe):
    try:
        for dbg in getattr(pe, "DIRECTORY_ENTRY_DEBUG", []):
            if dbg.entry is None:
                continue
            if dbg.entry.Type == 2:  # IMAGE_DEBUG_TYPE_CODEVIEW
                d = pe.get_data(dbg.entry.AddressOfRawData, dbg.entry.SizeOfData)
                if d.startswith(b"RSDS"):
                    guid = d[4:20].hex()
                    rest = d[24:].split(b"\x00")[0].decode("utf-8", "replace")
                    return {"type": "RSDS", "guid": guid, "pdb": rest}
                if d.startswith(b"NB10"):
                    return {"type": "NB10", "pdb": d[16:].split(b"\x00")[0].decode("utf-8", "replace")}
    except Exception:
        pass
    return None


def res_types(pe):
    types = {}
    try:
        res = getattr(pe, "DIRECTORY_ENTRY_RESOURCE", None)
        for entry in getattr(res, "entries", []) or []:
            name = entry.name.string.decode("utf-8", "replace") if entry.name else str(entry.id)
            cnt = 0
            subdir = getattr(entry, "directory", None)
            for sub in getattr(subdir, "entries", []) or []:
                leafdir = getattr(sub, "directory", None)
                cnt += len(getattr(leafdir, "entries", []) or [])
            types[name] = cnt
    except Exception:
        pass
    return types


def main():
    os.makedirs(OUT, exist_ok=True)
    targets = []
    for dirpath, dirnames, filenames in os.walk(ROOT):
        dirnames[:] = [d for d in dirnames if d not in ("_RE_Analysis",)]
        for fn in filenames:
            if fn.lower().endswith((".exe", ".dll", ".aex", ".prm", ".8bx", ".8bf", ".8bi", ".vst3")):
                targets.append(os.path.join(dirpath, fn))
    targets.sort()
    records = []
    errors = []
    for path in targets:
        rec = {"path": os.path.relpath(path, ROOT), "size": os.path.getsize(path)}
        try:
            pe = pefile.PE(path, fast_load=True, max_symbol_exports=200000)
            pe.parse_data_directories(
                directories=[
                    pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"],
                    pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT"],
                    pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"],
                    pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_RESOURCE"],
                    pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_DEBUG"],
                    pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_SECURITY"],
                ]
            )
            fh = pe.FILE_HEADER
            oh = pe.OPTIONAL_HEADER
            rec.update(
                machine=pefile.MACHINE_TYPE.get(fh.Machine, hex(fh.Machine)),
                subsystem=pefile.SUBSYSTEM_TYPE.get(oh.Subsystem, hex(oh.Subsystem)),
                is_dll=bool(fh.Characteristics & 0x2000),
                timestamp=dt.datetime.fromtimestamp(fh.TimeDateStamp, dt.timezone.utc).isoformat(),
                linker=f"{oh.MajorLinkerVersion}.{oh.MinorLinkerVersion}",
                checksum=hex(oh.CheckSum),
                size_of_image=oh.SizeOfImage,
                has_signature=bool(oh.DATA_DIRECTORY[4].Size),
            )
            secs = []
            for s in pe.sections:
                raw = s.get_data()
                secs.append(
                    {
                        "name": s.Name.decode("utf-8", "replace").rstrip("\x00"),
                        "vaddr": hex(s.VirtualAddress),
                        "vsize": s.Misc_VirtualSize,
                        "rawsize": s.SizeOfRawData,
                        "entropy": round(entropy(raw), 3),
                        "flags": hex(s.Characteristics),
                    }
                )
            rec["sections"] = secs
            imports = {}
            for entry in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []) or []:
                dll = entry.dll.decode("utf-8", "replace")
                imports[dll] = len(entry.imports)
            rec["imports"] = imports
            delay = {}
            for entry in getattr(pe, "DIRECTORY_ENTRY_DELAY_IMPORT", []) or []:
                dll = entry.dll.decode("utf-8", "replace")
                delay[dll] = len(entry.imports)
            rec["delay_imports"] = delay
            exports = []
            if hasattr(pe, "DIRECTORY_ENTRY_EXPORT") and pe.DIRECTORY_ENTRY_EXPORT:
                exports = [e.name.decode("utf-8", "replace") for e in pe.DIRECTORY_ENTRY_EXPORT.symbols if e.name]
            rec["exports"] = exports
            rec["export_count"] = len(exports)
            rec["debug"] = pdb_path(pe)
            rec["resources"] = res_types(pe)
            rec["version"] = version_strings(pe)
            pe.close()
        except Exception as exc:  # noqa: BLE001
            rec["error"] = f"{type(exc).__name__}: {exc}"
            errors.append(rec["path"])
        rec["sha256"] = hashlib.sha256(open(path, "rb").read()).hexdigest()
        records.append(rec)

    with open(os.path.join(OUT, "pe_scan.jsonl"), "w", encoding="utf-8") as fh:
        for r in records:
            fh.write(json.dumps(r, ensure_ascii=False) + "\n")

    cols = ["path", "size", "machine", "subsystem", "is_dll", "timestamp", "linker",
            "has_signature", "export_count", "sha256", "error"]
    with open(os.path.join(OUT, "pe_scan.csv"), "w", newline="", encoding="utf-8") as fh:
        w = csv.DictWriter(fh, fieldnames=cols, extrasaction="ignore")
        w.writeheader()
        for r in records:
            w.writerow(r)

    print(f"scanned={len(records)} errors={len(errors)}")
    for e in errors:
        print("ERR", e)


if __name__ == "__main__":
    main()
