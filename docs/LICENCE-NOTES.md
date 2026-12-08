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
