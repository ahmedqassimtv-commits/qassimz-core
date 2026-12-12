# Build configuration matrix and the Skia artifacts

**Status: normative for the build matrix.** If a CMake preset, a workflow or a
developer's local build disagrees with this page, the disagreement is a defect
in one of them and gets fixed, not worked around. The decisions themselves come
from the Phase 1.5 stack notes; this page is how they are carried out.

## 1. The matrix

| Configuration | Runtime library | `_ITERATOR_DEBUG_LEVEL` | Skia artifact | Role |
|---|---|---|---|---|
| `RelWithDebInfo` | `/MD` | 0 | `skia-win-x64-release` | **Daily default.** Optimized, with debug info, dynamic CRT. |
| `Debug` | `/MDd` | 2 | `skia-win-x64-debug` | Opt-in, for chasing one specific problem. |
| `Release` | `/MD` | 0 | `skia-win-x64-release` | What ships. |
| `MinSizeRel` | `/MD` | 0 | `skia-win-x64-release` | Supported by the flags, not used yet. |
| `windows-msvc-asan` | `/MD` (RelWithDebInfo) | 0 | `skia-win-x64-release` | ASan+UBSan; needs no separate Skia build. |

`_HAS_STD_BYTE=1` and `/Zc:__cplusplus` are the same in every configuration.
The whole table lives in one place in the build: `cmake/QassimzStlFlags.cmake`,
which is included by the root `CMakeLists.txt` before any target exists. The
configure log prints the resolved row, so a build log carries the proof.

Why `RelWithDebInfo` is the default rather than `Debug`: a Skia built with
`is_debug=true` is slow enough that it is unusable behind a 120 Hz interface.
`RelWithDebInfo` gives `/MD` plus debug information plus optimizations, which is
what day-to-day work needs, and it consumes the release artifact, so the daily
build and the shipping build agree on the CRT.

Why the pair is pinned rather than left to defaults: `Debug` and `Release` differ
in `_ITERATOR_DEBUG_LEVEL` as well as in `/MD` vs `/MDd`. A translation unit that
passes an STL type across a library boundary built for the other configuration
fails with LNK2038, or links and corrupts at run time. Skia is prebuilt, so the
pair has to be stated explicitly on both sides.

## 2. Where Skia comes from

Skia is **not** a vcpkg port. The port trails upstream, builds with settings
nobody here chose, and can change without a request. Instead:

- `.github/workflows/build-skia.yml` compiles Skia at a pinned commit, twice.
- The two results are published as release assets on the release tagged
  `skia-pin-<first 12 characters of the commit>`:
  - `skia-win-x64-release.zip`
  - `skia-win-x64-debug.zip`
- `cmake/SkiaImported.cmake` imports them as `IMPORTED` targets. CMake remains
  the only build system an engineer has to see.

Each zip holds `lib/skia.lib`, `include/`, `gen/` and `skia-artifact.json`. The
manifest records the commit the artifact was built from, and the import module
refuses an artifact whose manifest names a different commit than the pin: a
stale artifact is an error, not a warning.

The GN arguments are checked in as `.github/skia/args-release.gn` and
`.github/skia/args-debug.gn` rather than written inside the workflow, so a change
to them is a one-line diff in review.

### The pinned commit

`QASSIMZ_SKIA_COMMIT` in `cmake/SkiaImported.cmake` and `SKIA_COMMIT` in
`.github/workflows/build-skia.yml` are the same fact written twice.
`.github/scripts/check_skia_pin.py` fails when they disagree, when either is not a
full commit hash, or when the checked-in argument files drift from the pinned
decision set.

**Follow-up, not yet decided.** The pin is Skia `main` at 2026-12-11. Before
`QASSIMZ_WITH_SKIA` is flipped on in the main matrix, the alternative to evaluate
is pinning to the revision Chrome's current stable `DEPS` points at, because that
is the most exercised Skia commit in existence. The decision is open; nothing
below assumes either answer, and the pin does not move until it is taken.

**Bumping the pin is a deliberate act.** One commit changes both files, and it
runs the full matrix before it lands: both artifacts rebuild, the link smoke runs
in all four configurations, and the header gate and pin gate stay green. A bump
that does not run the matrix is how a CRT mismatch reaches a developer's machine.

### One deviation from "same settings, configuration differs"

The release artifact is `is_official_build = true, is_debug = false`. The debug
artifact is `is_official_build = false, is_debug = true`.

That is forced by Skia, not chosen here. `gn/BUILDCONFIG.gn` at the pinned commit
declares `is_debug = !is_official_build` and then asserts
`assert(!(is_debug && is_official_build))`; the same assert is present back to
`chrome/m90` (2021), so no Skia commit accepts an official build that is also a
debug build. Everything that decides the CRT, the STL level and the system
libraries is identical between the two artifacts, which is what the link smoke
checks.

## 3. The system libraries

Skia is built with `skia_use_system_icu`, `skia_use_system_harfbuzz`,
`skia_use_system_freetype2`, `skia_use_system_libpng`, `skia_use_system_zlib` and
`skia_use_system_expat` all true, so it does not carry its own copies of those
libraries. `vcpkg.json` declares the same libraries for the tree, and
`cmake/SkiaImported.cmake` links them beside Skia.

This is not a size argument. With the `system_*` arguments false, the process
holds two copies of ICU, HarfBuzz and FreeType: an ODR violation, crashes that
read as unrelated, and text shaped differently by `qcore-text` than by the glyphs
Skia draws. One copy of each, and it comes from vcpkg.

The triplet is the repository's own `cmake/vcpkg-triplets/x64-windows.cmake`:
dynamic CRT, dynamic library linkage, with `zlib` static by an earlier decision
(ORDER 57) so no extra DLL appears beside the shipped executables.

Two consequences worth knowing before the first application links these:

- FFmpeg, OpenColorIO, ICU, HarfBuzz and FreeType are dynamic on this triplet, so
  a shipped executable that links them has DLLs beside it. Those executables need
  the `SYSTEM32_AND_APP_DIR` scope from `qassimz_harden_executable`, not
  `SYSTEM32_ONLY`.
- FFmpeg's hardware decode is not a vcpkg feature: the port's Windows
  configuration already enables `--enable-d3d11va --enable-d3d12va
  --enable-dxva2 --enable-mediafoundation` on MSVC targets.

## 4. Fetching or building the artifacts locally

Fetch the published artifacts (GitHub CLI, read access to the repository):

```powershell
$tag = 'skia-pin-' + (Select-String -Path cmake/SkiaImported.cmake `
  -Pattern 'QASSIMZ_SKIA_COMMIT "([0-9a-f]+)"').Matches[0].Groups[1].Value.Substring(0,12)
gh release download $tag -p 'skia-win-x64-release.zip' -D $env:TEMP
gh release download $tag -p 'skia-win-x64-debug.zip'   -D $env:TEMP
Expand-Archive "$env:TEMP\skia-win-x64-release.zip" -DestinationPath third_party/skia-artifacts
Expand-Archive "$env:TEMP\skia-win-x64-debug.zip"   -DestinationPath third_party/skia-artifacts
```

Or build them: **Actions → build-skia → Run workflow**. One configuration is
25-40 minutes; a repeat run with an unchanged pin and unchanged arguments is
minutes, because Skia's third-party sources and its ninja output directory are
both cached.

Then turn Skia on for the tree:

```powershell
cmake --preset windows-msvc-relwithdebinfo -DQASSIMZ_WITH_SKIA=ON
cmake --build --preset windows-msvc-relwithdebinfo
```

`QASSIMZ_WITH_SKIA` is `OFF` by default because no artifact exists until
`build-skia.yml` has run once. Flipping it to `ON` in `CMakeLists.txt` is the one
line that puts Skia into every configuration of the main matrix; the import
module refuses a missing artifact with the fetch instructions above rather than
skipping quietly, so the flip is a commitment, not a switch that does nothing.

## 5. The gates

| Gate | Where | What it refuses |
|---|---|---|
| Link smoke, every configuration | `build-skia.yml` (`link-smoke` job) | A `_ITERATOR_DEBUG_LEVEL` or CRT mismatch between this tree and a Skia artifact. Builds `tests/skia_link_smoke.cpp` for `RelWithDebInfo`, `Debug`, `Release` and the ASan configuration. |
| Platform headers | `.github/workflows/platform-gates.yml` | `windows.h`, `d3d12.h`, `dxgi.h`, Cocoa or Metal includes, and any `_WIN32`, inside `engine/qcore-render`, `engine/qcore-vector`, `engine/qcore-text`, `md_ui`, `md_workspace`. The platform layer is exempt by path, listed with a reason in the script. |
| Skia pin | same workflow | The workflow and `cmake/SkiaImported.cmake` naming different commits, or the GN argument files drifting from the pinned set. |
| One copy of each dependency | the `system_*` GN arguments, checked by the pin gate, and `skia-artifact.json` | A Skia built with its own ICU, HarfBuzz or FreeType. |

The link smoke is deliberately not a CTest test: a link failure has to fail the
build step, and a CTest entry would also move the JUnit count gates.

Two gates from the notes' section 4 need no new file: the full matrix already runs
on every push and pull request, so a change to `qcore-gpu` or `qcore-text` cannot
skip it; and the duplicate-dependency check is the `system_*` argument set plus the
artifact manifest.

## 6. What this costs on the first run

Adding FreeType, HarfBuzz, ICU and OpenColorIO to `vcpkg.json` (and FFmpeg with
REG-218) re-keys the vcpkg binary cache (the key includes
`hashFiles('vcpkg.json')`), so the first CI run after this lands rebuilds every
vcpkg port, not only the new ones. Expect a long first run and normal times
afterwards.
