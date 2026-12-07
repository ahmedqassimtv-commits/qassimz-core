#!/usr/bin/env python3
"""D-43 (R2): every *_for_test seam declaration must have a
definition that is compiled in every configuration where the
declaration is visible.

Run #188 failed at LINK because two seams were declared and used
but their definitions were compiled under a macro the library
build did not carry. The first version of this check only scanned
host.hpp and ignored preprocessor guards, so it could pass that
broken shape in any other header and could not tell a guarded
declaration from an unguarded one.

This version scans every header under engine/ and apps/ that
declares a *_for_test seam (host.hpp, worker_supervisor.hpp,
auth.hpp, channel.hpp today — discovered, not assumed), tracks
preprocessor state for each declaration and each definition, and
requires the definition's guard to be implied by the
declaration's guard: whenever the declaration is visible, the
definition must also be compiled. An unguarded definition
satisfies any declaration guard; a definition hidden behind
QASSIMZ_TESTING does not satisfy an unguarded declaration.

Guard model: a guard is the set of literals that must hold at
that point (one per nesting level; #ifdef X -> X, #ifndef X ->
!X, #if defined(X) -> X; other #if expressions are opaque
literals). Include guards (macros #defined in the same file)
are excluded: they are true whenever the header is included.
Definition guard G_d is implied by declaration guard G_c iff
G_d is a subset of G_c.

Usage: check_test_seams.py [repo-root]
       check_test_seams.py --self-test
Exit 0: every declared seam has an implied definition.
Exit 1: a seam is missing or its definition is not compiled
        where its declaration is visible.
"""

import re
import sys
import tempfile
from pathlib import Path

SEAM_RE = re.compile(r"\b(\w+_for_test)\s*\(")
DIRECTIVE_RE = re.compile(r"^\s*#\s*(ifdef|ifndef|if|elif|else|endif|define)\b(.*)$")
DEFINED_RE = re.compile(r"^!?\s*defined\s*\(?\s*(\w+)\s*\)?$")


def literal_for(kind: str, arg: str) -> tuple[str, bool]:
    """One guard literal: (macro-or-expression, must-be-true)."""
    arg = arg.strip()
    if kind == "ifdef":
        return (arg.split()[0], True)
    if kind == "ifndef":
        return (arg.split()[0], False)
    match = DEFINED_RE.match(arg)
    if match:
        return (match.group(1), not arg.startswith("!"))
    return (" ".join(arg.split()), True)


def strip_comments(text: str) -> str:
    """Remove // and /* */ comments, preserving line structure."""
    out_lines = []
    in_block = False
    for line in text.splitlines():
        result = []
        i = 0
        while i < len(line):
            if in_block:
                end = line.find("*/", i)
                if end == -1:
                    i = len(line)
                else:
                    in_block = False
                    i = end + 2
            elif line.startswith("/*", i):
                in_block = True
                i += 2
            elif line.startswith("//", i):
                break
            else:
                result.append(line[i])
                i += 1
        out_lines.append("".join(result))
    return "\n".join(out_lines)


class GuardTracker:
    """Preprocessor guard state while walking a file top to bottom."""

    def __init__(self, text: str) -> None:
        self.stack: list[list[tuple[str, bool]]] = []
        self.defined_here = set()
        for line in text.splitlines():
            match = DIRECTIVE_RE.match(line)
            if match and match.group(1) == "define":
                name = match.group(2).strip().split("(")[0].split()
                if name:
                    self.defined_here.add(name[0])

    def feed(self, line: str) -> None:
        match = DIRECTIVE_RE.match(line)
        if not match:
            return
        kind, arg = match.group(1), match.group(2)
        if kind in ("ifdef", "ifndef", "if"):
            self.stack.append([literal_for(kind, arg)])
        elif kind == "elif" and self.stack:
            self.stack[-1].append(literal_for("if", arg))
        elif kind == "else" and self.stack:
            first = self.stack[-1][0]
            self.stack[-1].append((f"else-of:{first[0]}", True))
        elif kind == "endif" and self.stack:
            self.stack.pop()

    def current(self) -> frozenset:
        literals = set()
        for frame in self.stack:
            literal = frame[-1]
            if literal[0] in self.defined_here:
                continue  # include guard: true on inclusion
            literals.add(literal)
        return frozenset(literals)


def scan_file(path: Path) -> tuple[dict, dict]:
    """Return ({name: guard} declarations, {name: guard} definitions)."""
    text = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
    tracker = GuardTracker(text)
    declarations: dict[str, frozenset] = {}
    definitions: dict[str, frozenset] = {}
    pending: tuple[str, frozenset] | None = None
    for line in text.splitlines():
        tracker.feed(line)
        if pending is None:
            match = SEAM_RE.search(line)
            if not match:
                continue
            pending = (match.group(1), tracker.current())
            rest = line[match.end():]
        else:
            rest = line
        # Classify by the first of ';' (declaration/call) or '{'
        # (definition body) after the seam name.
        semi = rest.find(";")
        brace = rest.find("{")
        if brace != -1 and (semi == -1 or brace < semi):
            definitions.setdefault(pending[0], pending[1])
            pending = None
        elif semi != -1:
            declarations.setdefault(pending[0], pending[1])
            pending = None
    return declarations, definitions


def component_sources(header: Path) -> list[Path]:
    """Library .cpp files of the component owning this header."""
    for parent in header.parents:
        src = parent / "src"
        if src.is_dir() and (parent / "include").is_dir():
            return sorted(src.glob("*.cpp"))
    return []


def find_headers(root: Path) -> list[Path]:
    headers = []
    for base in (root / "engine", root / "apps"):
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.suffix not in (".hpp", ".h"):
                continue
            if "tests" in path.parts:
                continue
            headers.append(path)
    return headers


# Minimum seam count for the real tree. Measured on main 3eec6af:
# 13 seams. The floor sits at the current count so a tree that loses
# its test seams (down to zero) fails instead of passing vacuously.
MIN_SEAMS = 13


def check(root: Path, min_seams: int = 0) -> int:
    failures = []
    checked = 0
    for header in find_headers(root):
        declarations, inline_defs = scan_file(header)
        if not declarations and not inline_defs:
            continue
        definitions = dict(inline_defs)
        def_where = {name: header.name for name in inline_defs}
        for source in component_sources(header):
            _, source_defs = scan_file(source)
            for name, guard in source_defs.items():
                definitions.setdefault(name, guard)
                def_where.setdefault(name, source.name)
        rel = header.relative_to(root)
        print(f"header {rel}: {len(declarations)} declared seam(s)")
        for name in sorted(declarations):
            checked += 1
            decl_guard = declarations[name]
            if name not in definitions:
                failures.append(
                    f"{rel}: seam {name} declared (guard "
                    f"{sorted(decl_guard) or 'none'}) has NO definition")
                print(f"seam {name} ({rel}): MISSING")
                continue
            def_guard = definitions[name]
            if def_guard <= decl_guard:
                print(f"seam {name} ({rel}): defined in "
                      f"{def_where[name]}")
            else:
                failures.append(
                    f"{rel}: seam {name} declared under guard "
                    f"{sorted(decl_guard) or 'none'} but defined in "
                    f"{def_where[name]} under guard "
                    f"{sorted(def_guard)} — the definition is not "
                    f"compiled where the declaration is visible")
                print(f"seam {name} ({rel}): GUARD VIOLATION")
    if checked < min_seams:
        print(f"::error::test seam count {checked} is below the minimum "
              f"{min_seams} (test seams must not silently disappear)")
        failures.append(
            f"test seam count {checked} below minimum {min_seams}")
    if failures:
        for failure in failures:
            print(failure, file=sys.stderr)
        return 1
    print(f"all {checked} *_for_test seams have definitions compiled "
          f"wherever their declarations are visible")
    return 0


def write_fixture(root: Path, header_rel: str, header_text: str,
                  source_rel: str, source_text: str) -> None:
    header = root / header_rel
    header.parent.mkdir(parents=True, exist_ok=True)
    header.write_text(header_text, encoding="utf-8")
    source = root / source_rel
    source.parent.mkdir(parents=True, exist_ok=True)
    source.write_text(source_text, encoding="utf-8")


def self_test() -> int:
    """Prove the three shapes D-43 names, on synthetic trees."""
    ok = True
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)

        # Fixture A: declaration visible, definition not compiled
        # (the run #188 shape) — must FAIL.
        root_a = base / "a"
        write_fixture(
            root_a,
            "engine/qcore-x/include/qcore/x/x.hpp",
            "#pragma once\nvoid broken_for_test();\n",
            "engine/qcore-x/src/x.cpp",
            "#ifdef QASSIMZ_TESTING\nvoid broken_for_test() {}\n#endif\n")
        rc_a = check(root_a)
        print(f"fixture A (visible decl, hidden def): exit {rc_a} "
              f"({'FAIL as required' if rc_a == 1 else 'WRONG'})")
        ok = ok and rc_a == 1

        # Fixture B: declaration and definition under the same
        # guard — must PASS.
        root_b = base / "b"
        write_fixture(
            root_b,
            "engine/qcore-x/include/qcore/x/x.hpp",
            "#pragma once\n#ifdef QASSIMZ_TESTING\n"
            "void paired_for_test();\n#endif\n",
            "engine/qcore-x/src/x.cpp",
            "#ifdef QASSIMZ_TESTING\nvoid paired_for_test() {}\n#endif\n")
        rc_b = check(root_b)
        print(f"fixture B (same guard both sides): exit {rc_b} "
              f"({'PASS as required' if rc_b == 0 else 'WRONG'})")
        ok = ok and rc_b == 0

        # Fixture C: a seam in auth.hpp (not host.hpp) with no
        # definition — must be caught, proving non-host headers
        # are scanned.
        root_c = base / "c"
        write_fixture(
            root_c,
            "engine/qcore-ipc/include/qcore/ipc/auth.hpp",
            "#pragma once\n#ifdef QASSIMZ_TESTING\n"
            "unsigned long long missing_count_for_test() noexcept;\n"
            "#endif\n",
            "engine/qcore-ipc/src/auth.cpp",
            "// no definition here\n")
        rc_c = check(root_c)
        print(f"fixture C (auth.hpp seam, no def): exit {rc_c} "
              f"({'FAIL as required' if rc_c == 1 else 'WRONG'})")
        ok = ok and rc_c == 1

    print("self-test: " + ("all fixtures behave as required" if ok
                           else "FIXTURE MISMATCH"))
    return 0 if ok else 1


def main(argv: list[str]) -> int:
    if len(argv) > 1 and argv[1] == "--self-test":
        return self_test()
    root = Path(argv[1]) if len(argv) > 1 else Path.cwd()
    return check(root, MIN_SEAMS)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
