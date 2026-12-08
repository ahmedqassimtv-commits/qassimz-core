#!/usr/bin/env python3
"""Local build and test gate mirroring CI checks before a push (ORDER 58).

Python 3 standard library only. Resolves the repository root from its own
path and runs every step with that directory as cwd.

Modes:
  python tools/local_gate.py              Windows required gate (steps 1-15)
  python tools/local_gate.py --full       Required gate + opt-in steps (F1-F5)
  python tools/local_gate.py --tidy       Add windows-msvc-clang-tidy if 22.1.8
  python tools/local_gate.py --linux      Linux half (L1-L4; +L5 with --full)
  python tools/local_gate.py --allow-dirty  Allow dirty tree (ORDER 58 §10 only)

Exit codes:
  0  Every executed step passed
  1  A step failed (stops at first failure)
  2  Preflight refused to start
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
EXPECTED_COUNTS_REL = ".github/scripts/expected_counts.json"
PINNED_MSVC_VERSION_PREFIX = "Version 19.52."
PINNED_LLVM_VERSION = "22.1.8"
CRASH_EXPECTED_SIGNED = -1073741819
CRASH_EXPECTED_UNSIGNED = 0xC0000005  # 3221225477


@dataclass
class StepRecord:
    label: str
    name: str
    state: str  # "PASS", "FAIL", or "CI-ONLY"
    elapsed: float
    detail: str = ""
    ci_check: str = ""


class GateFailure(Exception):
    def __init__(self, label: str, name: str, command: str, exit_code: int, output: str) -> None:
        super().__init__(f"{label} {name} failed (exit {exit_code})")
        self.label = label
        self.name = name
        self.command = command
        self.exit_code = exit_code
        self.output = output


def format_cmd(cmd: list[str]) -> str:
    parts: list[str] = []
    for token in cmd:
        if any(ch in token for ch in (" ", "\t", '"')):
            escaped = token.replace('"', '\\"')
            parts.append(f'"{escaped}"')
        else:
            parts.append(token)
    return " ".join(parts)


def base_env() -> dict[str, str]:
    env = dict(os.environ)
    cache_dir = str(REPO_ROOT / ".vcpkg-binary-cache")
    env["VCPKG_BINARY_SOURCES"] = f"clear;files,{cache_dir},readwrite"
    env["ALLOWED_GTEST_SKIPS"] = ""
    env["EXPECTED_COUNTS_MANIFEST"] = EXPECTED_COUNTS_REL
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def run_capture(
    cmd: list[str],
    env: dict[str, str],
    cwd: Path = REPO_ROOT,
) -> tuple[int, str]:
    proc = subprocess.run(
        cmd,
        cwd=str(cwd),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    return proc.returncode, proc.stdout


def git_head_shas(env: dict[str, str]) -> tuple[str, str]:
    rc_full, out_full = run_capture(["git", "rev-parse", "HEAD"], env)
    rc_short, out_short = run_capture(["git", "rev-parse", "--short", "HEAD"], env)
    full = out_full.strip() if rc_full == 0 else "unknown"
    short = out_short.strip() if rc_short == 0 else "unknown"
    return full, short


def git_dirty_files(env: dict[str, str]) -> list[str]:
    rc, out = run_capture(["git", "status", "--porcelain"], env)
    if rc != 0:
        return [f"<git status failed: {out.strip()}>"]
    return [line for line in out.splitlines() if line.strip()]


def parse_cmake_version(text: str) -> tuple[int, int] | None:
    match = re.search(r"cmake version (\d+)\.(\d+)", text, re.IGNORECASE)
    if not match:
        return None
    return int(match.group(1)), int(match.group(2))


def load_configure_preset_names() -> set[str]:
    presets_path = REPO_ROOT / "CMakePresets.json"
    data = json.loads(presets_path.read_text(encoding="utf-8"))
    return {
        entry["name"]
        for entry in data.get("configurePresets", [])
        if isinstance(entry, dict) and "name" in entry
    }


def setup_msvc_env(env: dict[str, str]) -> tuple[dict[str, str] | None, str]:
    if shutil.which("cl", path=env.get("PATH")):
        return env, ""

    candidates: list[Path] = []
    pf86 = env.get("ProgramFiles(x86)")
    pf = env.get("ProgramFiles")
    if pf86:
        candidates.append(
            Path(pf86) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
        )
    if pf:
        candidates.append(
            Path(pf) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
        )

    vswhere = next((p for p in candidates if p.is_file()), None)
    if vswhere is None:
        return (
            None,
            "cl is not on PATH and vswhere.exe was not found under Program Files (x86) or Program Files; "
            "install Visual Studio C++ build tools or run from an x64 Native Tools Command Prompt",
        )

    rc, out = run_capture(
        [
            str(vswhere),
            "-latest",
            "-products",
            "*",
            "-requires",
            "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
            "-property",
            "installationPath",
        ],
        env,
    )
    install_path = out.strip()
    if rc != 0 or not install_path:
        return (
            None,
            f"vswhere.exe did not find Visual Studio with VC.Tools.x86.x64 (exit {rc}); "
            "install Desktop development with C++ and retry",
        )

    vcvars = Path(install_path) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
    if not vcvars.is_file():
        return None, f"vcvars64.bat not found at {vcvars}"

    bat_content = (
        "@echo off\r\n"
        f'call "{vcvars}" -vcvars_ver=14.52 >nul\r\n'
        "if errorlevel 1 exit /b 1\r\n"
        "set\r\n"
    )
    tmp_bat: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="w",
            suffix=".bat",
            prefix="qassimz-vcvars64-",
            encoding="ascii",
            delete=False,
        ) as handle:
            handle.write(bat_content)
            tmp_bat = Path(handle.name)
        rc_bat, out_bat = run_capture(["cmd.exe", "/c", str(tmp_bat)], env)
    finally:
        if tmp_bat is not None and tmp_bat.exists():
            try:
                tmp_bat.unlink()
            except OSError:
                pass

    if rc_bat != 0:
        return (
            None,
            f"vcvars64.bat -vcvars_ver=14.52 failed (exit {rc_bat}); "
            "install MSVC v143/14.52 x64 build tools or run from a configured x64 developer prompt",
        )

    updated = dict(env)
    before_lower = {k.lower(): k for k in env}
    for line in out_bat.splitlines():
        eq = line.find("=")
        if eq <= 0:
            continue
        name = line[:eq]
        value = line[eq + 1 :]
        existing_key = before_lower.get(name.lower())
        if existing_key is not None and env.get(existing_key, "").lower() == value.lower():
            continue
        if existing_key is not None and existing_key != name:
            updated.pop(existing_key, None)
        updated[name] = value
    return updated, ""


def detect_cl_version(env: dict[str, str]) -> str:
    rc, out = run_capture(["cmd.exe", "/c", "cl 2>&1"], env)
    _ = rc
    for line in out.splitlines():
        if "Version " in line:
            return line.strip()
    return out.strip().splitlines()[0] if out.strip() else "unknown"


def detect_clang_tidy_version(env: dict[str, str]) -> tuple[str | None, str]:
    exe = shutil.which("clang-tidy", path=env.get("PATH"))
    if not exe:
        return None, ""
    rc, out = run_capture([exe, "--version"], env)
    if rc != 0:
        return None, ""
    match = re.search(r"version\s+([0-9]+\.[0-9]+\.[0-9]+)", out, re.IGNORECASE)
    return exe, (match.group(1) if match else out.strip())


def parse_project_version() -> str | None:
    cmake_lists = (REPO_ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    match = re.search(
        r"project\(\s*qassimz-core\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)",
        cmake_lists,
    )
    return match.group(1) if match else None


def read_cmake_cache_var(cache_path: Path, var_name: str) -> str | None:
    if not cache_path.is_file():
        return None
    prefix = f"{var_name}:"
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith(prefix) and "=" in line:
            return line.split("=", 1)[1].strip()
    return None


class GateRunner:
    def __init__(self, env: dict[str, str], dirty: bool) -> None:
        self.env = env
        self.dirty = dirty
        self.records: list[StepRecord] = []
        self.count_lines: list[str] = []
        self.start_time = time.monotonic()

    def record_ci_only(self, label: str, name: str, reason: str, ci_check: str) -> None:
        rec = StepRecord(
            label=label,
            name=name,
            state="CI-ONLY",
            elapsed=0.0,
            detail=reason,
            ci_check=ci_check,
        )
        self.records.append(rec)
        print(f"CI-ONLY  {label}  {name} — {reason} [{ci_check}]")

    def run_step(
        self,
        label: str,
        name: str,
        commands: list[list[str]],
        *,
        note: str = "",
        verify_exists: Path | None = None,
        capture_counts: bool = False,
    ) -> str:
        t0 = time.monotonic()
        combined_output: list[str] = []
        for cmd in commands:
            rc, out = run_capture(cmd, self.env)
            if out:
                combined_output.append(out)
            if rc != 0:
                elapsed = time.monotonic() - t0
                self.records.append(StepRecord(label, name, "FAIL", elapsed))
                raise GateFailure(label, name, format_cmd(cmd), rc, out)

        full_output = "\n".join(combined_output)
        if verify_exists is not None and not verify_exists.is_file():
            elapsed = time.monotonic() - t0
            self.records.append(StepRecord(label, name, "FAIL", elapsed))
            raise GateFailure(
                label,
                name,
                format_cmd(commands[-1]),
                1,
                f"expected output file was not created: {verify_exists}\n{full_output}",
            )

        if capture_counts:
            for line in full_output.splitlines():
                stripped = line.strip()
                if stripped.startswith("count gate:") or stripped.startswith("junit count gate:"):
                    self.count_lines.append(stripped)

        elapsed = time.monotonic() - t0
        self.records.append(StepRecord(label, name, "PASS", elapsed, detail=note))
        suffix = f" — {note}" if note else ""
        print(f"PASS  step {label}  {name}  ({elapsed:.1f}s){suffix}")
        return full_output

    def run_crash_test_step(self, label: str, name: str, short_sha: str) -> None:
        t0 = time.monotonic()
        dump_dir = REPO_ROOT / "crash-dumps"
        if dump_dir.exists():
            shutil.rmtree(dump_dir)
        dump_dir.mkdir(parents=True, exist_ok=True)

        exe_path = (
            REPO_ROOT
            / "out"
            / "build"
            / "windows-msvc-release"
            / "engine"
            / "qcore-diagnostics"
            / "qcore-crash-test.exe"
        )
        crash_cmd = [str(exe_path), str(dump_dir)]
        rc, out = run_capture(crash_cmd, self.env)
        if rc not in (CRASH_EXPECTED_SIGNED, CRASH_EXPECTED_UNSIGNED):
            elapsed = time.monotonic() - t0
            self.records.append(StepRecord(label, name, "FAIL", elapsed))
            raise GateFailure(
                label,
                name,
                format_cmd(crash_cmd),
                rc,
                f"crash-test exited with {rc}, expected {CRASH_EXPECTED_SIGNED} (0xC0000005)\n{out}",
            )

        version = parse_project_version()
        if not version:
            elapsed = time.monotonic() - t0
            self.records.append(StepRecord(label, name, "FAIL", elapsed))
            raise GateFailure(
                label,
                name,
                "parse project VERSION from CMakeLists.txt",
                1,
                "could not parse project(qassimz-core VERSION x.y.z) from CMakeLists.txt",
            )

        verify_cmd = [
            "powershell",
            "-NoProfile",
            "-ExecutionPolicy",
            "Bypass",
            "-File",
            "engine/qcore-diagnostics/tools/crash-test/verify_crash.ps1",
            "-DumpDir",
            str(dump_dir),
            "-ExePath",
            str(exe_path),
            "-ExpectedVersion",
            version,
            "-ExpectedCommit",
            short_sha,
        ]
        rc_v, out_v = run_capture(verify_cmd, self.env)
        if rc_v != 0:
            elapsed = time.monotonic() - t0
            self.records.append(StepRecord(label, name, "FAIL", elapsed))
            raise GateFailure(label, name, format_cmd(verify_cmd), rc_v, out_v)

        elapsed = time.monotonic() - t0
        self.records.append(
            StepRecord(label, name, "PASS", elapsed, detail=f"exit 0xC0000005, version {version}")
        )
        print(f"PASS  step {label}  {name}  ({elapsed:.1f}s) — exit 0xC0000005, version {version}")

    def format_summary(self, full_sha: str, short_sha: str, mode_desc: str) -> str:
        total = time.monotonic() - self.start_time
        lines: list[str] = [
            "=== qassimz-core local gate summary ===",
            f"mode: {mode_desc}",
            f"head: {full_sha} ({short_sha})",
            f"dirty: {'yes' if self.dirty else 'no'}",
            "note: first run builds vcpkg dependencies into .vcpkg-binary-cache (slow); later runs are incremental.",
            "",
            "steps:",
        ]
        for rec in self.records:
            if rec.state == "CI-ONLY":
                lines.append(
                    f"  CI-ONLY  {rec.label:<6}  {rec.name} — {rec.detail} [{rec.ci_check}]"
                )
            else:
                extra = f" — {rec.detail}" if rec.detail else ""
                lines.append(
                    f"  {rec.state:<7}  {rec.label:<6}  {rec.name}  ({rec.elapsed:.1f}s){extra}"
                )

        lines.append("")
        lines.append("count gates:")
        if self.count_lines:
            for cline in self.count_lines:
                lines.append(f"  {cline}")
        else:
            lines.append("  (none executed)")

        ci_only_records = [r for r in self.records if r.state == "CI-ONLY"]
        lines.append("")
        lines.append("CI-ONLY (gaps not proven locally):")
        for rec in ci_only_records:
            lines.append(f"  - {rec.ci_check}: {rec.detail}")

        lines.append("")
        lines.append(f"total wall time: {total:.1f}s")
        return "\n".join(lines) + "\n"

    def write_and_print_summary(self, full_sha: str, short_sha: str, mode_desc: str) -> Path:
        summary = self.format_summary(full_sha, short_sha, mode_desc)
        out_dir = REPO_ROOT / "out" / "local-gate"
        out_dir.mkdir(parents=True, exist_ok=True)
        out_file = out_dir / f"summary-{short_sha}.txt"
        out_file.write_text(summary, encoding="utf-8")
        print()
        print(summary, end="")
        print(f"summary written to: {out_file.relative_to(REPO_ROOT)}")
        return out_file


def print_failure(err: GateFailure) -> None:
    print(f"FAIL  step {err.label}  {err.name}")
    print(f"  command: {err.command}")
    print(f"  exit: {err.exit_code}")
    print("  --- last 40 lines of the step's output ---")
    tail = err.output.splitlines()[-40:]
    for line in tail:
        print(f"  {line}")


def run_windows_gate(args: argparse.Namespace) -> int:
    env = base_env()
    reasons: list[str] = []

    if sys.platform != "win32":
        reasons.append(
            "Windows gate requires a Windows host (use --linux on Linux/WSL2)"
        )

    if not (REPO_ROOT / "CMakePresets.json").is_file() or not (
        REPO_ROOT / ".github/scripts/check_junit_counts.py"
    ).is_file():
        reasons.append(
            f"not inside a qassimz-core checkout at {REPO_ROOT} "
            "(missing CMakePresets.json or .github/scripts/check_junit_counts.py)"
        )

    dirty_files = git_dirty_files(env)
    if dirty_files and not args.allow_dirty:
        reasons.append(
            "working tree is dirty (commit/stash or pass --allow-dirty for §10 proofs):\n  "
            + "\n  ".join(dirty_files)
        )

    vcpkg_exe = REPO_ROOT / "third_party" / "vcpkg" / "vcpkg.exe"
    if not vcpkg_exe.is_file():
        reasons.append(
            "third_party/vcpkg/vcpkg.exe is missing. Run these two commands first:\n"
            "  git submodule update --init --recursive\n"
            "  third_party\\vcpkg\\bootstrap-vcpkg.bat"
        )

    if sys.platform == "win32":
        msvc_env, msvc_err = setup_msvc_env(env)
        if msvc_env is None:
            reasons.append(msvc_err)
        else:
            env = msvc_env

    cmake_exe = shutil.which("cmake", path=env.get("PATH"))
    if not cmake_exe:
        reasons.append("cmake is missing from PATH (requires >= 3.28)")
    else:
        rc_c, out_c = run_capture([cmake_exe, "--version"], env)
        ver = parse_cmake_version(out_c) if rc_c == 0 else None
        if ver is None or ver < (3, 28):
            reasons.append(f"cmake version must be >= 3.28 (found: {out_c.strip()})")

    for tool in ("ninja", "node"):
        if not shutil.which(tool, path=env.get("PATH")):
            reasons.append(f"{tool} is missing from PATH")

    required_presets = [
        "windows-msvc-debug",
        "windows-msvc-release",
        "windows-msvc-release-prod",
    ]
    if args.full:
        required_presets.extend(
            [
                "windows-msvc-asan",
                "windows-msvc-release-cxx23",
                "windows-msvc-analyze",
            ]
        )
    if args.tidy:
        required_presets.append("windows-msvc-clang-tidy")

    if (REPO_ROOT / "CMakePresets.json").is_file():
        available = load_configure_preset_names()
        missing_presets = [p for p in required_presets if p not in available]
        if missing_presets:
            reasons.append(
                "missing required presets in CMakePresets.json: "
                + ", ".join(missing_presets)
            )

    if reasons:
        print("PREFLIGHT FAILED (exit 2):")
        for reason in reasons:
            print(f"  - {reason}")
        return 2

    cl_banner = detect_cl_version(env)
    cl_matches_pinned = PINNED_MSVC_VERSION_PREFIX in cl_banner
    if not cl_matches_pinned:
        print(f"MSVC toolset is {cl_banner}, CI pins 14.52")

    full_sha, short_sha = git_head_shas(env)
    runner = GateRunner(env, dirty=bool(dirty_files))
    py = sys.executable

    def preset_checks(step_prefix: str, preset: str) -> None:
        junit_name = f"junit-{preset}.xml"
        junit_path = REPO_ROOT / "out" / "build" / preset / junit_name
        runner.run_step(
            f"{step_prefix}a",
            f"UI sync check ({preset})",
            [
                [
                    py,
                    ".github/scripts/sync_ui.py",
                    "check",
                    "apps/qassimz-host/ui",
                    f"out/build/{preset}/bin/ui",
                ],
                [
                    py,
                    ".github/scripts/sync_ui.py",
                    "check",
                    "apps/qassimz-host/ui",
                    f"out/build/{preset}/apps/qassimz-host/ui",
                ],
            ],
        )
        runner.run_step(
            f"{step_prefix}b",
            f"test seams ({preset})",
            [[py, ".github/scripts/check_test_seams.py"]],
        )
        runner.run_step(
            f"{step_prefix}c",
            f"UI render checks ({preset})",
            [
                ["node", ".github/scripts/check_ui_events.js"],
                ["node", ".github/scripts/check_crash_dialog.js"],
                ["node", ".github/scripts/check_document_open.js"],
            ],
        )
        runner.run_step(
            f"{step_prefix}d",
            f"timeout gates ({preset})",
            [
                [py, ".github/scripts/check_timeouts.py", "ci", ".github/workflows/ci.yml"],
                [
                    py,
                    ".github/scripts/check_timeouts.py",
                    "ci",
                    ".github/workflows/tidy-next.yml",
                ],
                [
                    py,
                    ".github/scripts/check_timeouts.py",
                    "non-required",
                    ".github/workflows/tidy-next.yml",
                ],
                [py, ".github/scripts/check_timeouts.py", "ctest", f"out/build/{preset}"],
            ],
        )
        runner.run_step(
            f"{step_prefix}e",
            f"ctest ({preset})",
            [
                [
                    "ctest",
                    "--preset",
                    preset,
                    "--output-on-failure",
                    "--output-junit",
                    junit_name,
                ]
            ],
            verify_exists=junit_path,
        )
        runner.run_step(
            f"{step_prefix}f",
            f"skip & count gates ({preset})",
            [
                [py, ".github/scripts/check_gtest_skips.py", f"out/build/{preset}/{junit_name}"],
                [
                    py,
                    ".github/scripts/check_junit_counts.py",
                    "--build-dir",
                    f"out/build/{preset}",
                    f"out/build/{preset}/{junit_name}",
                ],
            ],
            capture_counts=True,
        )

    try:
        runner.records.append(
            StepRecord("1/15", f"preflight ({cl_banner})", "PASS", 0.0)
        )
        print(f"PASS  step 1/15  preflight ({cl_banner})  (0.0s)")

        # Steps 2-9: windows-msvc-debug
        runner.run_step(
            "2/15",
            "configure windows-msvc-debug",
            [["cmake", "--preset", "windows-msvc-debug"]],
        )
        runner.run_step(
            "3/15",
            "build windows-msvc-debug",
            [["cmake", "--build", "--preset", "windows-msvc-debug"]],
        )
        runner.run_step(
            "4/15",
            "UI sync check (windows-msvc-debug)",
            [
                [
                    py,
                    ".github/scripts/sync_ui.py",
                    "check",
                    "apps/qassimz-host/ui",
                    "out/build/windows-msvc-debug/bin/ui",
                ],
                [
                    py,
                    ".github/scripts/sync_ui.py",
                    "check",
                    "apps/qassimz-host/ui",
                    "out/build/windows-msvc-debug/apps/qassimz-host/ui",
                ],
            ],
        )
        runner.run_step(
            "5/15",
            "test seams (D-43)",
            [[py, ".github/scripts/check_test_seams.py"]],
        )
        runner.run_step(
            "6/15",
            "UI render checks",
            [
                ["node", ".github/scripts/check_ui_events.js"],
                ["node", ".github/scripts/check_crash_dialog.js"],
                ["node", ".github/scripts/check_document_open.js"],
            ],
        )
        runner.run_step(
            "7/15",
            "timeout gates (D-17)",
            [
                [py, ".github/scripts/check_timeouts.py", "ci", ".github/workflows/ci.yml"],
                [
                    py,
                    ".github/scripts/check_timeouts.py",
                    "ci",
                    ".github/workflows/tidy-next.yml",
                ],
                [
                    py,
                    ".github/scripts/check_timeouts.py",
                    "non-required",
                    ".github/workflows/tidy-next.yml",
                ],
                [
                    py,
                    ".github/scripts/check_timeouts.py",
                    "ctest",
                    "out/build/windows-msvc-debug",
                ],
            ],
        )
        debug_junit = REPO_ROOT / "out/build/windows-msvc-debug/junit-windows-msvc-debug.xml"
        runner.run_step(
            "8/15",
            "debug tests (windows-msvc-debug)",
            [
                [
                    "ctest",
                    "--preset",
                    "windows-msvc-debug",
                    "--output-on-failure",
                    "--output-junit",
                    "junit-windows-msvc-debug.xml",
                ]
            ],
            verify_exists=debug_junit,
        )
        runner.run_step(
            "9/15",
            "skip & count gates (windows-msvc-debug)",
            [
                [
                    py,
                    ".github/scripts/check_gtest_skips.py",
                    "out/build/windows-msvc-debug/junit-windows-msvc-debug.xml",
                ],
                [
                    py,
                    ".github/scripts/check_junit_counts.py",
                    "--build-dir",
                    "out/build/windows-msvc-debug",
                    "out/build/windows-msvc-debug/junit-windows-msvc-debug.xml",
                ],
            ],
            capture_counts=True,
        )
        runner.run_step(
            "10/15",
            "suppression ratchet",
            [[py, ".github/scripts/check_suppressions.py"]],
        )

        # Steps 11-12: windows-msvc-release
        runner.run_step(
            "11/15",
            "configure & build windows-msvc-release",
            [
                ["cmake", "--preset", "windows-msvc-release"],
                ["cmake", "--build", "--preset", "windows-msvc-release"],
            ],
        )
        preset_checks("12", "windows-msvc-release")

        # Step 13: hardening in shipped binaries (D-29)
        runner.run_step(
            "13/15",
            "hardening in shipped binaries (D-29)",
            [
                [
                    "powershell",
                    "-NoProfile",
                    "-ExecutionPolicy",
                    "Bypass",
                    "-File",
                    ".github/scripts/check_hardening.ps1",
                    "-ExePath",
                    "out/build/windows-msvc-release/apps/qassimz-host/qassimz-host.exe",
                    "-ExpectedDependentLoadFlags",
                    "2560",
                ],
                [
                    "powershell",
                    "-NoProfile",
                    "-ExecutionPolicy",
                    "Bypass",
                    "-File",
                    ".github/scripts/check_hardening.ps1",
                    "-ExePath",
                    "out/build/windows-msvc-release/bin/qassimz-ipc-worker.exe",
                    "-ExpectedDependentLoadFlags",
                    "2048",
                ],
                [
                    "powershell",
                    "-NoProfile",
                    "-ExecutionPolicy",
                    "Bypass",
                    "-File",
                    ".github/scripts/check_hardening.ps1",
                    "-ExePath",
                    "out/build/windows-msvc-release/engine/qcore-diagnostics/qcore-crash-test.exe",
                    "-ExpectedDependentLoadFlags",
                    "2048",
                ],
            ],
        )

        # Step 14: production worker (D-04)
        runner.run_step(
            "14/15",
            "production worker (D-04)",
            [
                ["cmake", "--preset", "windows-msvc-release-prod"],
                [
                    "cmake",
                    "--build",
                    "--preset",
                    "windows-msvc-release-prod",
                    "--target",
                    "qassimz-ipc-worker",
                ],
                [
                    "powershell",
                    "-NoProfile",
                    "-ExecutionPolicy",
                    "Bypass",
                    "-File",
                    ".github/scripts/check_hardening.ps1",
                    "-ExePath",
                    "out/build/windows-msvc-release-prod/bin/qassimz-ipc-worker.exe",
                    "-ExpectedDependentLoadFlags",
                    "2048",
                ],
                [
                    py,
                    ".github/scripts/check_prod_worker.py",
                    "out/build/windows-msvc-release-prod/bin/qassimz-ipc-worker.exe",
                ],
            ],
        )

        # Step 15: engine register
        rc_ref, out_ref = run_capture(["git", "rev-parse", "--short", "origin/main"], env)
        if rc_ref != 0:
            print("origin/main not found locally; running: git fetch origin main")
            rc_fetch, out_fetch = run_capture(["git", "fetch", "origin", "main"], env)
            if rc_fetch != 0:
                raise GateFailure(
                    "15/15",
                    "engine register (fetch origin/main)",
                    "git fetch origin main",
                    rc_fetch,
                    out_fetch,
                )
            rc_ref, out_ref = run_capture(["git", "rev-parse", "--short", "origin/main"], env)
            if rc_ref != 0:
                raise GateFailure(
                    "15/15",
                    "engine register (resolve origin/main)",
                    "git rev-parse --short origin/main",
                    rc_ref,
                    out_ref,
                )
        origin_main_short = out_ref.strip()
        print(f"origin/main is {origin_main_short}")
        runner.run_step(
            "15/15",
            f"engine register (base origin/main={origin_main_short})",
            [
                [py, ".github/scripts/check_engine_register.py", "--wiring-check"],
                [
                    py,
                    ".github/scripts/check_engine_register.py",
                    "--base",
                    "origin/main",
                    "--head",
                    "HEAD",
                ],
            ],
        )

        # Opt-in --full steps (F1-F5)
        if args.full:
            # F1: windows-msvc-asan
            asan_junit = REPO_ROOT / "out/build/windows-msvc-asan/junit-windows-msvc-asan.xml"
            runner.run_step(
                "F1",
                "windows-msvc-asan build & test",
                [
                    ["cmake", "--preset", "windows-msvc-asan"],
                    ["cmake", "--build", "--preset", "windows-msvc-asan"],
                    [
                        "ctest",
                        "--preset",
                        "windows-msvc-asan",
                        "--output-on-failure",
                        "--output-junit",
                        "junit-windows-msvc-asan.xml",
                    ],
                ],
                verify_exists=asan_junit,
            )
            runner.run_step(
                "F1b",
                "skip & count gates (windows-msvc-asan)",
                [
                    [
                        py,
                        ".github/scripts/check_gtest_skips.py",
                        "out/build/windows-msvc-asan/junit-windows-msvc-asan.xml",
                    ],
                    [
                        py,
                        ".github/scripts/check_junit_counts.py",
                        "--build-dir",
                        "out/build/windows-msvc-asan",
                        "out/build/windows-msvc-asan/junit-windows-msvc-asan.xml",
                    ],
                ],
                capture_counts=True,
            )

            # F2: windows-msvc-release-cxx23
            cxx23_junit = (
                REPO_ROOT
                / "out/build/windows-msvc-release-cxx23/junit-windows-msvc-release-cxx23.xml"
            )
            runner.run_step(
                "F2",
                "windows-msvc-release-cxx23 build & test",
                [
                    ["cmake", "--preset", "windows-msvc-release-cxx23"],
                    ["cmake", "--build", "--preset", "windows-msvc-release-cxx23"],
                    [
                        "ctest",
                        "--preset",
                        "windows-msvc-release-cxx23",
                        "--output-on-failure",
                        "--output-junit",
                        "junit-windows-msvc-release-cxx23.xml",
                    ],
                ],
                verify_exists=cxx23_junit,
            )
            runner.run_step(
                "F2b",
                "skip & count gates (windows-msvc-release-cxx23)",
                [
                    [
                        py,
                        ".github/scripts/check_gtest_skips.py",
                        "out/build/windows-msvc-release-cxx23/junit-windows-msvc-release-cxx23.xml",
                    ],
                    [
                        py,
                        ".github/scripts/check_junit_counts.py",
                        "--build-dir",
                        "out/build/windows-msvc-release-cxx23",
                        "out/build/windows-msvc-release-cxx23/junit-windows-msvc-release-cxx23.xml",
                    ],
                ],
                capture_counts=True,
            )

            # F3: windows-msvc-analyze
            if cl_matches_pinned:
                runner.run_step(
                    "F3",
                    "windows-msvc-analyze build",
                    [
                        [
                            "cmake",
                            "--preset",
                            "windows-msvc-analyze",
                            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                        ],
                        ["cmake", "--build", "--preset", "windows-msvc-analyze"],
                    ],
                    note="build-only locally; ctest omitted (CI runs it once)",
                )
            else:
                runner.record_ci_only(
                    "F3",
                    "windows-msvc-analyze",
                    f"local cl toolset is {cl_banner}, CI pins 19.52.x (toolset 14.52)",
                    "static-analysis (MSVC /analyze)",
                )

            # F4: unsigned-worker override + cache restore
            runner.run_step(
                "F4",
                "unsigned-worker override (windows-msvc-debug)",
                [
                    [
                        "cmake",
                        "--preset",
                        "windows-msvc-debug",
                        "-DQASSIMZ_ALLOW_UNSIGNED_WORKER=ON",
                    ],
                    [
                        "cmake",
                        "--build",
                        "--preset",
                        "windows-msvc-debug",
                        "--target",
                        "qcore-host-tests",
                    ],
                    [
                        str(REPO_ROOT / "out/build/windows-msvc-debug/bin/qcore-host-tests.exe"),
                        "--gtest_filter=WorkerSupervisor.Order52_UnsignedOverrideCompiledOutInRelease",
                    ],
                    [
                        "cmake",
                        "--preset",
                        "windows-msvc-debug",
                        "-DQASSIMZ_ALLOW_UNSIGNED_WORKER=OFF",
                    ],
                    ["cmake", "--build", "--preset", "windows-msvc-debug"],
                ],
            )
            cache_val = read_cmake_cache_var(
                REPO_ROOT / "out/build/windows-msvc-debug/CMakeCache.txt",
                "QASSIMZ_ALLOW_UNSIGNED_WORKER",
            )
            print(f"F4 cache check: QASSIMZ_ALLOW_UNSIGNED_WORKER={cache_val}")
            if cache_val != "OFF":
                raise GateFailure(
                    "F4",
                    "unsigned-worker cache restore check",
                    "read QASSIMZ_ALLOW_UNSIGNED_WORKER from CMakeCache.txt",
                    1,
                    f"expected OFF after restore, got: {cache_val!r}",
                )

            # F5: crash test
            runner.run_crash_test_step("F5", "crash-test (release, no ASan)", short_sha)
        else:
            runner.record_ci_only(
                "F1",
                "windows-msvc-asan",
                "opt-in step not requested (pass --full to run locally)",
                "build+test (windows-msvc-asan)",
            )
            runner.record_ci_only(
                "F2",
                "windows-msvc-release-cxx23",
                "opt-in step not requested (pass --full to run locally)",
                "build+test (windows-msvc-release-cxx23)",
            )
            runner.record_ci_only(
                "F3",
                "windows-msvc-analyze",
                "opt-in step not requested (pass --full to run locally)",
                "static-analysis (MSVC /analyze)",
            )
            runner.record_ci_only(
                "F4",
                "unsigned-worker override",
                "opt-in step not requested (pass --full to run locally)",
                "unsigned-worker override (windows-msvc-debug)",
            )
            runner.record_ci_only(
                "F5",
                "crash-test",
                "opt-in step not requested (pass --full to run locally)",
                "crash-test (release, no ASan)",
            )

        # --tidy
        tidy_ran = False
        if args.tidy:
            tidy_exe, tidy_ver = detect_clang_tidy_version(env)
            if tidy_exe and tidy_ver == PINNED_LLVM_VERSION:
                runner.run_step(
                    "T1",
                    f"windows-msvc-clang-tidy (LLVM {tidy_ver})",
                    [
                        [
                            "cmake",
                            "--preset",
                            "windows-msvc-clang-tidy",
                            f"-DQASSIMZ_CLANG_TIDY_EXE={tidy_exe}",
                            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                            "-DCMAKE_CXX_SCAN_FOR_MODULES=OFF",
                        ],
                        ["cmake", "--build", "--preset", "windows-msvc-clang-tidy"],
                    ],
                )
                tidy_ran = True
            else:
                reason = (
                    f"local clang-tidy is {tidy_ver or 'not found'}, CI pins LLVM {PINNED_LLVM_VERSION} "
                    "(older clang-tidy fails on MSVC STL STL1000)"
                )
                for shard in range(6):
                    runner.record_ci_only(
                        f"T{shard}",
                        f"clang-tidy shard {shard}",
                        reason,
                        f"static-analysis (clang-tidy shard {shard})",
                    )
                runner.record_ci_only(
                    "TC",
                    "clang-tidy coverage",
                    reason,
                    "static-analysis (clang-tidy coverage)",
                )
        if not args.tidy and not tidy_ran:
            reason = (
                f"needs pinned LLVM {PINNED_LLVM_VERSION} and 6-shard scheme "
                "(pass --tidy with local LLVM 22.1.8 to run single-preset build)"
            )
            for shard in range(6):
                runner.record_ci_only(
                    f"T{shard}",
                    f"clang-tidy shard {shard}",
                    reason,
                    f"static-analysis (clang-tidy shard {shard})",
                )
            runner.record_ci_only(
                "TC",
                "clang-tidy coverage",
                reason,
                "static-analysis (clang-tidy coverage)",
            )

        # Always-CI-ONLY entries (§8)
        runner.record_ci_only(
            "CI-L1",
            "Linux GCC debug",
            "Windows host; run `python3 tools/local_gate.py --linux` inside WSL2 or on Linux",
            "build+test-linux (linux-gcc-debug)",
        )
        runner.record_ci_only(
            "CI-L2",
            "Linux GCC ASan",
            "Windows host; run `python3 tools/local_gate.py --linux --full` inside WSL2 or on Linux",
            "build+test-linux (linux-gcc-asan)",
        )
        runner.record_ci_only(
            "CI-SU",
            "standard-user suites (4.1/4.2)",
            "needs throwaway local standard account via run_as_standard_user.ps1 on an admin runner",
            "build+test (windows-msvc-release)",
        )
        runner.record_ci_only(
            "CI-ENV",
            "runner image & branch protection",
            "CI pins windows-2025 + setup-msvc and enforces all 18 required checks on GitHub",
            "18 required checks / branch protection",
        )

    except GateFailure as err:
        print_failure(err)
        runner.write_and_print_summary(
            full_sha, short_sha, "windows-full" if args.full else "windows-required"
        )
        return 1

    mode_desc = "windows" + ("+full" if args.full else "") + ("+tidy" if args.tidy else "")
    runner.write_and_print_summary(full_sha, short_sha, mode_desc)
    return 0


def run_linux_gate(args: argparse.Namespace) -> int:
    env = base_env()
    reasons: list[str] = []

    if not sys.platform.startswith("linux"):
        reasons.append("--linux mode requires a Linux host (or WSL2)")

    if not (REPO_ROOT / "CMakePresets.json").is_file() or not (
        REPO_ROOT / ".github/scripts/check_junit_counts.py"
    ).is_file():
        reasons.append(
            f"not inside a qassimz-core checkout at {REPO_ROOT} "
            "(missing CMakePresets.json or .github/scripts/check_junit_counts.py)"
        )

    dirty_files = git_dirty_files(env)
    if dirty_files and not args.allow_dirty:
        reasons.append(
            "working tree is dirty (commit/stash or pass --allow-dirty for §10 proofs):\n  "
            + "\n  ".join(dirty_files)
        )

    # L1: core tools
    for tool in ("g++", "cmake", "ninja", "python3"):
        if not shutil.which(tool, path=env.get("PATH")):
            reasons.append(f"{tool} is missing from PATH")

    cmake_exe = shutil.which("cmake", path=env.get("PATH"))
    if cmake_exe:
        rc_c, out_c = run_capture([cmake_exe, "--version"], env)
        ver = parse_cmake_version(out_c) if rc_c == 0 else None
        if ver is None or ver < (3, 28):
            reasons.append(f"cmake version must be >= 3.28 (found: {out_c.strip()})")

    # L3: build dependencies (never run sudo). On Debian/Ubuntu the `libtool`
    # package provides `libtoolize` (the `libtool` binary is in `libtool-bin`).
    missing_apt: list[str] = []
    for tool in ("autoconf", "automake", "ninja"):
        if not shutil.which(tool, path=env.get("PATH")):
            missing_apt.append(tool)
    if not (
        shutil.which("libtool", path=env.get("PATH"))
        or shutil.which("libtoolize", path=env.get("PATH"))
    ):
        missing_apt.append("libtool")
    if missing_apt:
        reasons.append(
            f"missing Linux build dependencies ({', '.join(missing_apt)}). Install them with:\n"
            "  sudo apt-get update && sudo apt-get install -y autoconf autoconf-archive automake libtool ninja-build"
        )

    required_presets = ["linux-gcc-debug"]
    if args.full:
        required_presets.append("linux-gcc-asan")
    if (REPO_ROOT / "CMakePresets.json").is_file():
        available = load_configure_preset_names()
        missing_presets = [p for p in required_presets if p not in available]
        if missing_presets:
            reasons.append(
                "missing required presets in CMakePresets.json: "
                + ", ".join(missing_presets)
            )

    if reasons:
        print("PREFLIGHT FAILED (exit 2):")
        for reason in reasons:
            print(f"  - {reason}")
        return 2

    full_sha, short_sha = git_head_shas(env)
    runner = GateRunner(env, dirty=bool(dirty_files))
    py = sys.executable

    try:
        runner.records.append(StepRecord("L1", "preflight (Linux)", "PASS", 0.0))
        print("PASS  step L1  preflight (Linux)  (0.0s)")

        # L2: bootstrap vcpkg if missing
        vcpkg_bin = REPO_ROOT / "third_party" / "vcpkg" / "vcpkg"
        if not vcpkg_bin.is_file():
            runner.run_step(
                "L2",
                "bootstrap vcpkg",
                [["./third_party/vcpkg/bootstrap-vcpkg.sh", "-disableMetrics"]],
                verify_exists=vcpkg_bin,
            )
        else:
            runner.records.append(StepRecord("L2", "vcpkg present", "PASS", 0.0))
            print("PASS  step L2  vcpkg present  (0.0s)")

        runner.records.append(StepRecord("L3", "Linux build dependencies", "PASS", 0.0))
        print("PASS  step L3  Linux build dependencies  (0.0s)")

        # L4: linux-gcc-debug
        debug_junit = REPO_ROOT / "out/build/linux-gcc-debug/junit-linux-gcc-debug.xml"
        runner.run_step(
            "L4a",
            "configure linux-gcc-debug",
            [["cmake", "--preset", "linux-gcc-debug"]],
        )
        runner.run_step(
            "L4b",
            "build linux-gcc-debug",
            [["cmake", "--build", "--preset", "linux-gcc-debug"]],
        )
        runner.run_step(
            "L4c",
            "timeout gate (linux-gcc-debug)",
            [[py, ".github/scripts/check_timeouts.py", "ctest", "out/build/linux-gcc-debug"]],
        )
        runner.run_step(
            "L4d",
            "ctest (linux-gcc-debug)",
            [
                [
                    "ctest",
                    "--preset",
                    "linux-gcc-debug",
                    "--output-on-failure",
                    "--output-junit",
                    "junit-linux-gcc-debug.xml",
                ]
            ],
            verify_exists=debug_junit,
        )
        runner.run_step(
            "L4e",
            "skip & count gates (linux-gcc-debug)",
            [
                [
                    py,
                    ".github/scripts/check_gtest_skips.py",
                    "out/build/linux-gcc-debug/junit-linux-gcc-debug.xml",
                ],
                [
                    py,
                    ".github/scripts/check_junit_counts.py",
                    "--build-dir",
                    "out/build/linux-gcc-debug",
                    "out/build/linux-gcc-debug/junit-linux-gcc-debug.xml",
                ],
            ],
            capture_counts=True,
        )
        runner.run_step(
            "L4f",
            "suppression ratchet",
            [[py, ".github/scripts/check_suppressions.py"]],
        )
        runner.run_step(
            "L4g",
            "QDT v1 package and corpus tests",
            [[py, "-m", "unittest", "discover", "-s", "packages/qassimz_qdt/tests", "-v"]],
        )

        # L5: linux-gcc-asan (--full only)
        if args.full:
            asan_junit = REPO_ROOT / "out/build/linux-gcc-asan/junit-linux-gcc-asan.xml"
            runner.run_step(
                "L5a",
                "configure linux-gcc-asan",
                [["cmake", "--preset", "linux-gcc-asan"]],
            )
            runner.run_step(
                "L5b",
                "build linux-gcc-asan",
                [["cmake", "--build", "--preset", "linux-gcc-asan"]],
            )
            runner.run_step(
                "L5c",
                "timeout gate (linux-gcc-asan)",
                [[py, ".github/scripts/check_timeouts.py", "ctest", "out/build/linux-gcc-asan"]],
            )
            runner.run_step(
                "L5d",
                "ctest (linux-gcc-asan)",
                [
                    [
                        "ctest",
                        "--preset",
                        "linux-gcc-asan",
                        "--output-on-failure",
                        "--output-junit",
                        "junit-linux-gcc-asan.xml",
                    ]
                ],
                verify_exists=asan_junit,
            )
            runner.run_step(
                "L5e",
                "skip & count gates (linux-gcc-asan)",
                [
                    [
                        py,
                        ".github/scripts/check_gtest_skips.py",
                        "out/build/linux-gcc-asan/junit-linux-gcc-asan.xml",
                    ],
                    [
                        py,
                        ".github/scripts/check_junit_counts.py",
                        "--build-dir",
                        "out/build/linux-gcc-asan",
                        "out/build/linux-gcc-asan/junit-linux-gcc-asan.xml",
                    ],
                ],
                capture_counts=True,
            )
        else:
            runner.record_ci_only(
                "L5",
                "linux-gcc-asan",
                "opt-in step not requested (pass --linux --full to run locally)",
                "build+test-linux (linux-gcc-asan)",
            )

        # L6 + Windows CI-ONLY entries
        runner.record_ci_only(
            "L6",
            "non-Windows tidy gate (7 TUs)",
            f"needs pinned LLVM {PINNED_LLVM_VERSION} Linux archive and tidy_nonwindows.py (ci.yml:283)",
            "build+test-linux (linux-gcc-debug)",
        )
        for label, name, check_name in [
            ("W1", "Windows MSVC debug", "build+test (windows-msvc-debug)"),
            ("W2", "Windows MSVC release", "build+test (windows-msvc-release)"),
            ("W3", "Windows MSVC ASan", "build+test (windows-msvc-asan)"),
            ("W4", "Windows MSVC release C++23", "build+test (windows-msvc-release-cxx23)"),
            ("W5", "MSVC /analyze", "static-analysis (MSVC /analyze)"),
            ("W6", "crash-test", "crash-test (release, no ASan)"),
            ("W7", "production worker", "production worker (no known demo strings)"),
            ("W8", "unsigned-worker override", "unsigned-worker override (windows-msvc-debug)"),
            ("W9", "engine-register", "engine-register"),
        ]:
            runner.record_ci_only(
                label,
                name,
                "Linux mode does not compile Win32 sources; run `python tools/local_gate.py` on Windows",
                check_name,
            )
        for shard in range(6):
            runner.record_ci_only(
                f"T{shard}",
                f"clang-tidy shard {shard}",
                f"needs Windows host and pinned LLVM {PINNED_LLVM_VERSION}",
                f"static-analysis (clang-tidy shard {shard})",
            )
        runner.record_ci_only(
            "TC",
            "clang-tidy coverage",
            f"needs Windows host and pinned LLVM {PINNED_LLVM_VERSION}",
            "static-analysis (clang-tidy coverage)",
        )

    except GateFailure as err:
        print_failure(err)
        runner.write_and_print_summary(
            full_sha, short_sha, "linux-full" if args.full else "linux"
        )
        return 1

    runner.write_and_print_summary(
        full_sha, short_sha, "linux+full" if args.full else "linux"
    )
    return 0


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Local build and test gate mirroring qassimz-core CI checks (ORDER 58)."
    )
    parser.add_argument(
        "--full",
        action="store_true",
        help="Run opt-in steps (F1-F5 on Windows, L5 linux-gcc-asan on Linux).",
    )
    parser.add_argument(
        "--tidy",
        action="store_true",
        help="Run windows-msvc-clang-tidy when local clang-tidy is exactly 22.1.8.",
    )
    parser.add_argument(
        "--linux",
        action="store_true",
        help="Run the Linux half (L1-L4, plus L5 with --full).",
    )
    parser.add_argument(
        "--allow-dirty",
        action="store_true",
        help="Allow running with uncommitted changes (for ORDER 58 §10 proofs only).",
    )
    return parser.parse_args(argv)


def main(argv: list[str]) -> int:
    args = parse_args(argv)
    if args.linux:
        return run_linux_gate(args)
    return run_windows_gate(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
