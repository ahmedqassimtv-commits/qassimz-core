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

* **Replaceability has to survive packaging.** Every FFmpeg DLL that ships must be replaceable by a compatible build (same major version, same options), so the DLLs travel as ordinary files beside the executable: not embedded in a bundle, not renamed, not folded into the application's own binary.
* **Keep the source offer.** The LGPL requires the library's source and its notices to be available to recipients. FFmpeg is unmodified and comes from vcpkg at the pinned baseline, so naming the version, the baseline and the exact configure line is what satisfies this. That record is this section and the build metadata.
* **The engine stays closed only while no GPL component enters the link.** That is what the CI gate enforces, and it is why the feature list is a list and not the port's `all` meta-feature.
* **No software HEVC encode.** x265 is GPL and stays out, so HEVC encode is hardware only until the E5 helper. H.264 software encode is `openh264`. AAC and ProRes are native to FFmpeg and LGPL. `libfdk-aac` is nonfree and stays out.
* **Trademark:** FFmpeg's name and logo are not used in product branding; attribution of the library stays in this file and in the build metadata.

### x264/x265 (E5): a separate process, and a review before it ships

x264 and x265 are GPL. They arrive at E5 as a separate, hidden encoder process driven over pipes, so the engine never links them and the GPL covers the helper rather than the engine.

The process boundary alone is not what keeps this clean; the coupling is. The engine must not link the helper, must not load it as a module, and must exchange only data with it. A pre-distribution review of that coupling is required before the helper ships, and the helper's own source is offered to its recipients.
