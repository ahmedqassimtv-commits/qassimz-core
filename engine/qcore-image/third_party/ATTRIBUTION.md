# Third-Party Attribution & Licence Record (`engine/qcore-image`)

This directory (`engine/qcore-image/third_party/`) holds the Apache-2.0 licence text ([`LICENSE-APACHE`](LICENSE-APACHE)) and [`NOTICE`](NOTICE) solely for the ported format codec modules listed below under `engine/qcore-image/src/`. It does **not** relicense the rest of `qassimz-core`. Apache-2.0 is elected for these ported modules per owner decision recorded on 2026-12-08 in [`docs/QDT_ADOBE_FORMAT_COVERAGE.md`](../../../docs/QDT_ADOBE_FORMAT_COVERAGE.md).

## Ported Open-Source Format Modules (Apache-2.0 Elected)

| Target Module in `qassimz-core` | Upstream Source & Pinned Commit | Upstream Paths | Licence Elected |
|---|---|---|---|
| `engine/qcore-image/src/psd.cpp` | `github.com/storytold/photocraft` @ `45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a` | `crates/io/src/psd_import*`, `psd_export*`, `blocks*`, `channel_map.rs`, `adjust_map.rs`, `effects_map.rs`, `text_import.rs` | Apache-2.0 |
| `engine/qcore-image/src/tiff.cpp` | `github.com/storytold/photocraft` @ `45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a` | `crates/io/src/tiff_layers.rs` | Apache-2.0 |
| `engine/qcore-image/src/ora_pdn.cpp` | `github.com/storytold/photocraft` @ `45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a` | `crates/io/src/ora*`, `crates/io/src/pdn*` | Apache-2.0 |
| `engine/qcore-image/src/kra_xcf.cpp` | `github.com/storytold/photocraft` @ `45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a` | `crates/io/src/kra*`, `crates/io/src/xcf*` | Apache-2.0 |
| `engine/qcore-image/src/svg.cpp` | `github.com/storytold/photocraft` @ `45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a` | `crates/io/src/svg*` | Apache-2.0 |
| `engine/qcore-image/src/pdf.cpp` | `github.com/storytold/photocraft` @ `45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a` | `crates/io/src/pdf*`, `pdf_import.rs`, `pdf_editable.rs` | Apache-2.0 |

All ported modules are translated and adapted into C++20 for `qassimz-core` with file-level modification notices. No upstream project name, logo, or icon is used in UI, window titles, or file-type badges.

## Third-Party Runtime Dependencies

| Dependency | Pinned Version | Licence | Approval |
|---|---|---|---|
| `zlib` (`vcpkg.json`) | `1.4` | Zlib | Owner-approved 2026-12-07 |
