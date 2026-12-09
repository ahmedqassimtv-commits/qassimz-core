#!/usr/bin/env python3
"""ASCII + UTF-16LE string extraction with interest scoring."""
import json
import os
import re
import sys

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
OUT = os.path.join(ROOT, "_RE_Analysis", "data", "strings")
os.makedirs(OUT, exist_ok=True)

TARGETS = [
    "Adobe Premiere Pro.exe", "PProHeadless.exe", "dvacore.dll", "dvascripting.dll",
    "dvascriptingES.dll", "dvascriptingNAPI.dll", "ScriptLayerPPro.dll",
    "ScriptLayerPProQE.dll", "dvauxphost.dll", "dvauxpui.dll", "csxsmanager.dll",
    "PlugPlug.dll", "ImporterHost.dll", "ExporterHost.dll", "Backend.dll",
    "Mezzanine.dll", "dvacaptioning.dll", "dvamediatypes.dll", "dvastorage.dll",
    "dvaappsupport.dll", "MediaCoreUI.dll", "UIFramework.dll", "extendscript.dll",
    "dvaeve.dll", "dvaevefactory.dll", "Frontend.dll", "dvaui.dll",
]

PAT = re.compile(rb"[\x20-\x7e]{6,}")
UTF16 = re.compile(rb"(?:[\x20-\x7e]\x00){6,}")

INTEREST = [
    (re.compile(r"SOFTWARE\\\\?Adobe", re.I), 6),
    (re.compile(r"HKEY_|HKCU|HKLM", re.I), 6),
    (re.compile(r"https?://", re.I), 5),
    (re.compile(r"%[A-Z_]{3,}%"), 5),
    (re.compile(r"\.(prproj|mogrt|epr|aex|prm|xml|json|jsx|mlem)\b", re.I), 4),
    (re.compile(r"^(get|set|add|remove|create|delete|export|import|open|close)[A-Z]\w+$"), 5),
    (re.compile(r"^[a-z]+([A-Z][a-z0-9]+){1,4}$"), 3),
    (re.compile(r"-[a-z]{2,20}$"), 3),
    (re.compile(r"vst|audio|video|sequence|track|clip|project", re.I), 2),
]


def extract(path):
    data = open(path, "rb").read()
    ascii_s = [m.group().decode("latin-1") for m in PAT.finditer(data)]
    utf_s = [m.group().decode("utf-16le", "replace").rstrip("\x00") for m in UTF16.finditer(data)]
    return ascii_s, utf_s


def score(s):
    for rx, w in INTEREST:
        if rx.search(s):
            return w
    return 0


def main():
    summary = {}
    for name in TARGETS:
        path = os.path.join(ROOT, name)
        if not os.path.exists(path):
            continue
        a, u = extract(path)
        keep = sorted({s for s in a + u if len(s) < 400 and score(s) >= 3})
        with open(os.path.join(OUT, name.replace(".", "_") + ".txt"), "w",
                  encoding="utf-8", errors="replace") as fh:
            fh.write("\n".join(keep))
        summary[name] = {"ascii": len(a), "utf16": len(u), "kept": len(keep),
                         "size": os.path.getsize(path)}
    json.dump(summary, open(os.path.join(OUT, "_summary.json"), "w"), indent=1)
    print(json.dumps(summary, indent=1)[:2000])


if __name__ == "__main__":
    main()
