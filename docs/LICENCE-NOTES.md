# Third-Party Design Inspirations, Attribution & Licence Notes

This file records design inspirations, external test fixtures, and trademark
boundaries for `engine/qcore-color` and `engine/qcore-interchange`.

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

## 4. FFmpeg (`engine/qcore-codec`) — GPL build, owner decision 2026-12-11

* **Dependency:** `ffmpeg`, added to `vcpkg.json` for Windows, built by vcpkg from source at the baseline `ba33ef1a` (port version **9.1**). No manual download, no vendored copy.
* **Features:** the vcpkg port's defaults (avcodec, avdevice, avfilter, avformat, swresample, swscale) plus **`gpl`**.
* **Licence of the linked build:** GPL (the `gpl` feature enables `--enable-gpl`, and `avutil_license()` reports it). `engine/qcore-codec/tests/test_ffmpeg.cpp` asserts the GPL build is the one that linked, so the licence cannot change silently.
* **Why GPL was accepted:** the owner decided it in writing on 2026-12-11 - the product is not sold, so GPL components are acceptable. Recorded in `docs/adr/ADR-001-codec-boundary.md`, which is now Accepted.

### What that obliges, if binaries are ever distributed for money

The GPL is not a problem while the binaries stay with the owner. It becomes one the moment a build is distributed to anyone else, and in particular sold:

* Distributing binaries that link this FFmpeg means the **whole work** must be licensed under the GPL and the **complete corresponding source** offered to every recipient, including the engine code that links it. That reaches far beyond `engine/qcore-codec`.
* Selling does not remove the obligation; it only makes the distribution commercial. A paid binary under the GPL must still ship source and the same freedoms to the buyer, who may redistribute it.
* Static linking (`qcore-codec` links `${FFMPEG_LIBRARIES}` statically) makes the combined work the distribution unit; there is no dynamic-linking argument to fall back on here.
* An alternative, if the product is ever sold: rebuild the dependency without `gpl` and without GPL-only components, or obtain a commercial FFmpeg licence from a provider that offers one. Both are re-decisions of this ADR, not configuration tweaks.
* Trademark: FFmpeg's name and logo are not used in product branding; attribution of the library stays in this file and in the build metadata.
