# Third-Party Design Inspirations, Attribution & Licence Notes

This file records design inspirations, external test fixtures, and trademark
boundaries for `engine/qcore-color`, `engine/qcore-interchange` and `engine/qcore-codec`.

---

## 1. `storytold/filmcraft` (Design Inspiration Only — Clean-Room C++20)

* **Upstream reference:** `https://github.com/storytold/filmcraft` at commit `832a0be41c4c5fd919f9a2cbb3f21c34b1d19187`
* **Upstream licence:** Dual-licensed under **MIT OR Apache-2.0**.
* **Relationship:** No source code was copied from `storytold/filmcraft`. The C++20 modules `engine/qcore-color` and `engine/qcore-interchange` were written from scratch in Qassimz Core. The upstream repository informed high-level architectural choices such as a single-source-of-truth effect parameter table, linear-light float32 evaluation, an integer-tick timeline model (`254,016,000,000` ticks/sec), and the foreign `.fcproj` (`format: "filmcraft.project"`) JSON reader.
* **Trademark & branding exclusion:** Neither the **ArtCraft** name, wordmark, nor logo is used anywhere in Qassimz Core code, tests, UI, or packaging.

---

## 2. `PRPROJ-READER` Test Fixture (`test.prproj`)

* **File:** `engine/qcore-interchange/tests/fixtures/test.prproj`
* **Licence:** **CC0 1.0 Universal (Public Domain Dedication)**.
* **Purpose:** Real Premiere Pro XML-in-gzip project fixture used to verify `qcore::interchange::read_prproj` against hand-checked sequences, media items, exact Premiere tick ranges, gzip CRC-32/ISIZE validation, and dropped-class reporting.

---

## 3. Existing Repository Dependencies

No new third-party dependencies were added to `vcpkg.json`. `qcore-interchange`
uses the already-pinned `zlib` (`1.4`) for `.prproj` gzip decompression and
CRC-32 verification, and `qcore-color` uses `qcore-image` and `qcore-json`.

---

## 4. FFmpeg (`engine/qcore-codec`) — LGPL, dynamic, replaceable DLLs (owner decision 2026-12-12)

* **Dependency:** `ffmpeg`, added to `vcpkg.json` for Windows, built by vcpkg from source at the baseline `ba33ef1a` (port version **9.1**). No manual download, no vendored copy.
* **Features:** an explicit LGPL-only list — the six module features (`avcodec`, `avformat`, `avfilter`, `swscale`, `swresample`, `avdevice`), the Windows hardware acceleration features (`nvcodec`, `amf`, `qsv`), and the LGPL/permissive codecs (`dav1d`, `svt-av1`, `openh264`, `vpx`, `opus`, `mp3lame`, `vorbis`, `webp`). `gpl`, `all-gpl`, `nonfree`, `all-nonfree` and the `all` meta-feature are not used, and the manifest sets `default-features: false` so the port's defaults cannot add anything unlisted.
* **Licence of the linked build:** LGPL. The port adds `--enable-gpl` only for the `gpl` feature (`ports/ffmpeg/portfile.cmake`, `if("gpl" IN_LIST FEATURES)`), so the feature list above is the whole of the configure line's licence decision. `engine/qcore-codec/tests/test_ffmpeg.cpp` asserts `avutil_license()` reports the LGPL and that `gpl_enabled` is false, and `.github/scripts/check_ffmpeg_licence.py` fails the build if a GPL-family feature, a GPL-family dependency in the resolved plan, or a `--enable-gpl` / `--enable-nonfree` configure flag comes back.
* **How it is linked:** dynamically. The vcpkg build is shared (`--disable-static --enable-shared`), so FFmpeg travels as its own DLLs beside the binary and they can be replaced. That is the property the LGPL actually depends on, and it is checked rather than asserted: the codec test proves an FFmpeg library is a loaded module rather than code inside the executable, and `.github/scripts/stage_windows_app_artifact.ps1` fails if FFmpeg ever ends up inside a shipped executable.
* **Owner decision:** 2026-12-12, in writing at 03:53 and 03:57, confirmed at 03:58 and 04:00. Recorded in `docs/adr/ADR-001-codec-boundary.md`, which keeps the superseded 2026-12-11 GPL decision visible.

### What that obliges

* **Replaceability has to survive packaging.** Every FFmpeg DLL that ships must be replaceable by a compatible build (same major version, same options), so the DLLs travel as ordinary files beside the executable: not embedded in a bundle, not renamed, not folded into the application's own binary. The obligation is LGPL 2.1 **section 6(b)**: a suitable shared library mechanism is one that "will operate properly with a modified version of the library, if the user installs one, as long as the modified version is interface-compatible with the version that the work was made with". Two goals have to be kept separate when the DLLs are pinned by hash: the packaged path must reject accidental or unauthorized substitution, and a documented user replacement must still work on a staged non-admin install without a vendor re-sign. A vendor-only allowlist that refuses every replacement satisfies the first and fails 6(b).
* **The route exists now, in the app.** REG-267 pins the five codec DLLs by SHA-256 and accepts a replacement when the user writes `worker-codecs\REPLACEMENT.txt`, after checking that the replacement is interface-compatible (same major and minor version, reports LGPL, exports what the app calls). `docs/CODEC-REPLACEMENT.md` is the user-facing version of that route and ships with the app; a refusal names the file, the reason and the opt-in file, so the route is findable from the failure rather than only from this note. The pin list is the whole staged codec inventory, and the packaging step refuses to build an artifact whose compiled pin disagrees with what it staged.
* **The source offer is a thing we ship, not a thing we record.** Naming the vcpkg version, the baseline and the configure line identifies the build; it does not give a recipient the corresponding source, and FFmpeg's own compliance checklist asks for the source itself (items 3-8) as a separate obligation from explaining how it was compiled (item 6). What the release process will do, per that checklist:
  * Publish the FFmpeg source for the pinned baseline (`ba33ef1a`, port version 9.1) as a tarball or zip, **corresponding exactly to the DLLs in that release** - not to the manifest, not to a nearby revision.
  * Include a changes file for anything the build applies on top of that source, including the vcpkg port's own patches, so a recipient gets the source that was actually compiled rather than the upstream tree it started from.
  * Include a build-instructions text file at the root of that source carrying the exact configure line, so the archive is reproducible rather than merely complete.
  * Host the source on the same server that serves the binary download, and put the notice FFmpeg's checklist gives - that this software uses FFmpeg under the LGPLv2.1 and the source can be downloaded here, with the link - on every page that offers the download, in the application's about box, and in the EULA.
  * Run the same pass for the LGPL libraries compiled into FFmpeg rather than linked by us (`mp3lame`, `opus`, `vorbis`, `vpx`, `dav1d`, `svt-av1`, `openh264`, `webp`), which checklist item 17 requires and which is easy to forget because they are inside FFmpeg's own build rather than beside it.
  * Keep the version, baseline and configure line as build identity underneath the offer: they are how a recipient reproduces the build, and they are not a substitute for the source.
  * **Status, stated plainly: the release process does not do this yet.** No release has shipped FFmpeg, and until the archive, the changes file, the build instructions and the notices exist and are published with a release, a public release would not satisfy the LGPL. The process work is tracked as its own item; this note describes the obligation, not a completed one.
* **The engine stays closed only while no GPL component enters the link.** That is what the CI gate enforces, and it is why the feature list is a list and not the port's `all` meta-feature.
* **No software HEVC encode.** x265 is GPL and stays out, so HEVC encode is hardware only until the E5 helper. H.264 software encode is `openh264`. AAC and ProRes are native to FFmpeg and LGPL. `libfdk-aac` is nonfree and stays out.
* **Trademark:** FFmpeg's name and logo are not used in product branding; attribution of the library stays in this file and in the build metadata.

### x264/x265 (E5): a separate process, and a review before it ships

x264 and x265 are GPL. The **proposal**, not yet a settled arrangement, is that they arrive at E5 as a separate, hidden encoder process driven over pipes, so that the engine never links them and the GPL covers the helper rather than the engine.

That is a proposed separation subject to review, and the note says so because a boundary nobody has reviewed is a plan rather than a guarantee: whether a given coupling is "separate processes" or "one work" is a judgement about how the two sides communicate, and it is made by the review, not by the fact that pipes are involved. The engine must not link the helper, must not load it as a module, and must exchange only data with it - and a pre-distribution review of that coupling is required before the helper ships, with its own source offered to its recipients. Until that review happens, nothing here should be read as establishing that shipping the helper keeps the engine closed.
