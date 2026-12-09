#!/usr/bin/env python3
"""Generate SVG diagrams for the dossier (no external deps)."""
import html
import json
import os
import sys

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
OUT = os.path.join(ROOT, "_RE_Analysis", "diagrams")
os.makedirs(OUT, exist_ok=True)

FONT = "Segoe UI, Arial, sans-serif"


def esc(s):
    return html.escape(s, quote=True)


def rect(x, y, w, h, fill, stroke="#2b3a55", rx=6, sw=1.2, op=1):
    return (f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" fill="{fill}" '
            f'stroke="{stroke}" stroke-width="{sw}" opacity="{op}"/>')


def text(x, y, s, size=12, color="#12202f", weight="normal", anchor="start", family=FONT):
    return (f'<text x="{x}" y="{y}" font-family="{family}" font-size="{size}" '
            f'fill="{color}" font-weight="{weight}" text-anchor="{anchor}">{esc(s)}</text>')


def arrow(x1, y1, x2, y2, color="#4a5b78", dash=""):
    d = f' stroke-dasharray="{dash}"' if dash else ""
    return (f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{color}" '
            f'stroke-width="1.6" marker-end="url(#a)"{d}/>')


DEFS = ('<defs><marker id="a" markerWidth="9" markerHeight="9" refX="7" refY="3" '
        'orient="auto"><path d="M0,0 L7,3 L0,6 z" fill="#4a5b78"/></marker></defs>')


def architecture():
    W, H = 1180, 1080
    s = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">',
         DEFS, rect(0, 0, W, H, "#f7f9fc", stroke="none")]
    s.append(text(30, 42, "Adobe Premiere Pro 2025 (25.1.0.73) - static module architecture", 22, "#12202f", "bold"))
    s.append(text(30, 64, "Derived from PE import tables, export symbols, directory layout and resource manifests", 12, "#5a6b85"))

    layers = [
        ("L0  Launcher", "#ffe9d6", 0.0,
         ["Adobe Premiere Pro.exe (7.6 MB, 14 imports)",
          "PProHeadless.exe", "dynamiclinkmanager.exe", "dvaapprelauncher.exe"]),
        ("L1  Runtime framework", "#ffd9b3", 0.0,
         ["dvacore.dll  (core registry / task / plugin loader - 576 dependants)",
          "dvaappsupport.dll", "prm.dll  (plugin module support)", "Registration / lec / Vulcan"]),
        ("L2  Application", "#cfe6ff", 0.0,
         ["Frontend.dll (UI shell)", "Backend.dll (project + editing engine, 3.5k exports)",
          "Mezzanine.dll (timeline/media orchestration, 3.7k exports)",
          "dvaui / UIFramework / dvaworkspace / Dialogs",
          "dvascripting / ScriptLayerPPro / ScriptLayerPProQE",
          "dvauxphost / dvauxpui / csxsmanager (CEP)"]),
        ("L3  Media pipeline", "#d8f2df", 0.0,
         ["ImporterHost / ExporterHost / VideoFilterHost / AudioFilterHost",
          "dvamediatypes / VideoFrame / VideoRenderer / ImageRenderer",
          "EncoderHost / ExportSettings / MediaCoreUI / PlayerHost",
          "dvaaudiofilters / essentialsound / dvacaptioning",
          "GPUFoundation / RendererGPU / RendererCPU / dvaccelerate"]),
        ("L4  Codecs & platform", "#eee1ff", 0.0,
         ["MainConcept mc_* (AVC/HEVC/MPEG/DV/AAC)", "FFmpeg avcodec/avformat/avutil 59/57",
          "RED REDR3D/Cuda/OpenCL, ARRI ImageSDK, SonyRawDev, ProRes, DNxHR, CFHD",
          "AdobeXMP / ACE / AGM / CoolType / ICU / IPP / MKL / TBB",
          "ONNX Runtime + DirectML + OpenCV (ML stack)"]),
        ("L5  Plugins (loaded on demand)", "#ffe1ea", 0.0,
         ["477 .aex  (After Effects effect ABI)", "73 .prm  (Premiere importer/exporter/transmit ABI)",
          "4 .8BX + 1 .8BF + 1 .8BI (Photoshop)", "Radar.vst3 (VST3 audio)",
          "9 UXP plugins, 5 CEP extensions"]),
    ]
    y = 92
    for title, color, _, items in layers:
        h = 34 + 22 * len(items)
        s.append(rect(30, y, 780, h, color))
        s.append(text(44, y + 24, title, 14, "#12202f", "bold"))
        for i, it in enumerate(items):
            s.append(text(56, y + 46 + i * 22, "- " + it, 12))
        y += h + 16

    # right column: plugin wall + shader + data
    s.append(rect(840, 92, 310, 250, "#fff6d6"))
    s.append(text(856, 118, "GPU kernel library (PTX/)", 13, "#12202f", "bold"))
    for i, line in enumerate(["HLSL  : 272 .csod dirs (830 .bo / .sig)",
                              "OpenCL: 271 .clz (zipped binaries)",
                              "CUDA  : 267 .ptx",
                              "836 .cso compiled shader objects",
                              "ACES / OCIO / Lumetri LUT kernels"]):
        s.append(text(856, 142 + i * 22, "- " + line, 11))

    s.append(rect(840, 358, 310, 210, "#e8f7ff"))
    s.append(text(856, 384, "Data / asset layer", 13, "#12202f", "bold"))
    for i, line in enumerate(["PTX (shaders), PNG/SVG (icons)",
                              "LocalizedPresets, .sqpreset (392), .epr (994)",
                              "Essential Graphics .mogrt (77)",
                              "MLModels (.mlem, 57 models)",
                              "OpenColorIO-Configs (ACES 1.2)",
                              "zstring (18 locales), typesupport fonts"]):
        s.append(text(856, 408 + i * 22, "- " + line, 11))

    s.append(rect(840, 584, 310, 236, "#f0f2f7"))
    s.append(text(856, 610, "Interop surfaces", 13, "#12202f", "bold"))
    for i, line in enumerate(["ExtendScript DOM (868 symbols)",
                              "QE DOM (ScriptLayerPProQE)",
                              "UXP JS + native modules",
                              "CEP/CSXS HTML panels (CEF 121)",
                              "BridgeTalk (/adobe/bridgetalk/premierepro-25.0)",
                              ".prproj XML object graph",
                              "PPro C++ SDK (plugin ABI)",
                              "Dynamic Link / AAF / OMF / FCPXML / OTIO"]):
        s.append(text(856, 634 + i * 22, "- " + line, 11))

    for yy in (300, 470, 630):
        s.append(arrow(812, yy, 838, yy))

    s.append(text(30, 1050, "Reachability: 236 internal modules reachable via static imports; 853 modules (plugins, codecs, helpers) are loaded dynamically.",
                  11, "#5a6b85"))
    s.append("</svg>")
    open(os.path.join(OUT, "architecture.svg"), "w", encoding="utf-8").write("\n".join(s))


def fanin():
    d = json.load(open(os.path.join(ROOT, "_RE_Analysis", "data", "layers.json"), encoding="utf-8"))
    rows = [r for r in d["central_modules"] if r["module"].endswith(".dll")][:28]
    W = 900
    H = 60 + len(rows) * 26
    s = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}">',
         rect(0, 0, W, H, "#ffffff", stroke="none")]
    s.append(text(24, 34, "Internal modules by number of dependent binaries (fan-in)", 16, "#12202f", "bold"))
    mx = max(r["used_by"] for r in rows)
    for i, r in enumerate(rows):
        y = 56 + i * 26
        w = int(430 * r["used_by"] / mx)
        s.append(rect(300, y, max(w, 2), 16, "#4c7fd4", stroke="none", rx=3))
        s.append(text(292, y + 13, r["module"], 11, anchor="end"))
        s.append(text(300 + w + 6, y + 13, str(r["used_by"]), 11, "#33415c"))
    s.append("</svg>")
    open(os.path.join(OUT, "fanin.svg"), "w", encoding="utf-8").write("\n".join(s))


def plugin_abi():
    W, H = 1120, 640
    s = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}">', DEFS,
         rect(0, 0, W, H, "#fbfcfe", stroke="none")]
    s.append(text(28, 38, "Plugin ABI: host entry points discovered by export-table analysis", 18, "#12202f", "bold"))

    hosts = [("ImporterHost.dll", 60, "xImportEntry"), ("ExporterHost.dll", 170, "xSDKExport"),
             ("VideoFilterHost.dll", 280, "EffectMain / PluginDataEntryFunction"),
             ("AudioFilterHost.dll", 390, "FilterMain / AudioFilterMain"),
             ("PlayerHost.dll", 500, "xPlayEntry / xRendererEntry")]
    for name, y, entry in hosts:
        s.append(rect(40, y, 210, 64, "#cfe6ff"))
        s.append(text(52, y + 26, name, 13, "bold"))
        s.append(text(52, y + 46, "resolves: " + entry, 10, "#33415c"))

    plugs = [("Importer*.prm  (39)", 60), ("Exporter*.prm  (23)", 150),
             ("AEFilter*.aex / AEGP (477)", 240), ("Audio .aex / VST3 (1)", 330),
             ("PlayerMediaCore.prm", 420), ("Transmit*.prm  (6)", 500)]
    for name, y in plugs:
        s.append(rect(560, y, 250, 56, "#ffe1ea"))
        s.append(text(572, y + 24, name, 12, "bold"))
        s.append(text(572, y + 42, "exports entry point", 10, "#33415c"))

    s.append(rect(870, 60, 220, 210, "#fff6d6"))
    s.append(text(882, 86, "Shared ABI facts", 12, "bold"))
    for i, line in enumerate(["__cdecl xImportEntry(PrPro*, ...)",
                              "xSDKExport = exporter selector",
                              "PluginDataEntryFunction v1/v2",
                              "EffectMainExtra2 = AE 25 ABI",
                              "Host calls plugin via selector",
                              "except / PiPL metadata"]):
        s.append(text(882, 110 + i * 22, "- " + line, 10))

    for y in (92, 182, 272, 362, 452, 532):
        s.append(arrow(252, y, 556, y))
    s.append(text(28, 615, "Hosts load plugin DLLs by scanning PlugIns/ and matching the exported selector; AE effects additionally expose xGPUFilterEntry for Mercury GPU paths.",
                  11, "#5a6b85"))
    s.append("</svg>")
    open(os.path.join(OUT, "plugin_abi.svg"), "w", encoding="utf-8").write("\n".join(s))


architecture()
fanin()
plugin_abi()
print("diagrams written")
