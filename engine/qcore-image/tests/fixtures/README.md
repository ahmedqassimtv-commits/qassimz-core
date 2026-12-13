# Real-Application Image Format Fixtures

Every fixture in this directory was produced by an external application
(Adobe Photoshop or GIMP) and taken verbatim from the pinned upstream corpora
referenced in `docs/QDT_ADOBE_FORMAT_COVERAGE.md` (pinned at
`storytold/photocraft` commit `45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`).

## Included Fixtures

| File | Source Repository | Commit Pin | Upstream Path | SHA-256 | Coverage |
|---|---|---|---|---|---|
| `psd_groups.psd` | `Agamnentzar/ag-psd` | `387049670cb89b88fb8fe1b7c01aeacf98dd2e3b` | `test/read-write/group-blend/src.psd` | `fa6dda1e79536531539272454b8dc35fffcf03b5c0f67e01ea330fb1171546f1` | 8-bit RGB PSD with nested layer groups (`Group 1` pass-through, `Group 2` multiply) |
| `psd_mask.psd` | `Agamnentzar/ag-psd` | `387049670cb89b88fb8fe1b7c01aeacf98dd2e3b` | `test/read-write/masks/src.psd` | `bdb6c9d5b5c659086f9659f4cb5a35d5357b52fdf9ff12e7c3c872277f4f0204` | 8-bit RGB PSD with layer masks |
| `psd_adjustment.psd` | `Agamnentzar/ag-psd` | `387049670cb89b88fb8fe1b7c01aeacf98dd2e3b` | `test/read-write/adjustments/src.psd` | `60a8e5f4226345bc5adc8ea6a1ce2f65c36ff03000fdb94be98c8931a71c7bc2` | 8-bit RGB PSD with 16 Photoshop adjustment layers |
| `psd_text.psd` | `Agamnentzar/ag-psd` | `387049670cb89b88fb8fe1b7c01aeacf98dd2e3b` | `test/read-write/text/src.psd` | `20a45f99e4a07a1377e29735b5bbba41d2d6167065c568e05e54142dfb303887` | 8-bit RGB PSD with a Photoshop text layer (`TEST`) |
| `psb_64bit.psb` | `Agamnentzar/ag-psd` | `387049670cb89b88fb8fe1b7c01aeacf98dd2e3b` | `test/read-write/psb2/src.psb` | `3aae71e57e7e6044c3df63ee9292151007eec7e63c44587e79c607d0eda34449` | 8-bit RGB PSB (v2, 64-bit section/channel lengths) |
| `psd_float32.psd` | `storytold/photocraft-corpus` | `f5b1178cab15309e05b7b504545df3c701f6d8fd` | `photoshop/adjustments/rgb32/baseline-layer-copy.psd` | `73199414108280d7717cc5c908a76f51c5e3091d7471e21e7d0bac1a75734f32` | 32-bit IEEE-754 float RGB PSD (`Lr32`, ZIP with horizontal prediction) |
| `psd_rgb16_baseline.psd` | `storytold/photocraft-corpus` | `f5b1178cab15309e05b7b504545df3c701f6d8fd` | `photoshop/adjustments/rgb16/baseline-layer-copy.psd` | `f31e10d19689df9dba71ebdc60652b28eb364ad8da9040a80bc5aeffcf34228e` | 16-bit RGB PSD (`Lr16`), 96x96, two ZIP-predicted layers and an uncompressed merged image |
| `psd_cmyk16_levels.psd` | `storytold/photocraft-corpus` | `f5b1178cab15309e05b7b504545df3c701f6d8fd` | `photoshop/adjustments/cmyk16/levels.psd` | `f2ec5fc028cc61fa688d492d552fe099a25e1ff3731990e48c0c6f069df459a8` | 16-bit CMYK PSD (`Lr16`) with Levels adjustment layer & mask |
| `psd_cmyk8_levels.psd` | `storytold/photocraft-corpus` | `f5b1178cab15309e05b7b504545df3c701f6d8fd` | `photoshop/adjustments/cmyk8/levels.psd` | `878459305a4eca17ed51e80f40ad47802308708dd792720da820196085dda18e` | 8-bit CMYK PSD with Levels adjustment layer & mask |
| `psd_lab8_levels.psd` | `storytold/photocraft-corpus` | `f5b1178cab15309e05b7b504545df3c701f6d8fd` | `photoshop/adjustments/lab8/levels.psd` | `f13cd7300e9dea246083cbea458ff3d0e0e7c75168449649d0b40522fe076b8c` | 8-bit Lab PSD with Levels adjustment layer & mask |
| `gimp_layers_8bit.xcf` | `storytold/photocraft-corpus` | `fbe9227a48d06de87061e527541209a178fd685c` | `gimp/layers-8bit.xcf` | `b408c8f746a3a790781703291c59b3cd3d185a967327480a4bd4bbe39d8f8bce` | GIMP XCF v023 (64-bit pointers, RLE tiles) with 4 layers: normal, multiply 60%, screen off-canvas, hidden |

The PhotoCraft Corpus fixture `psd_rgb16_baseline.psd` is redistributed under
the [MIT license](LICENSE-PHOTOCRAFT-MIT.txt). Copyright (c) 2026 ArtCraft Team
and the PhotoCraft contributors.

## Formats Without Upstream Corpus Fixtures

Neither `storytold/photocraft-corpus` nor the pinned manifests in
`storytold/photocraft` (`xtask/photoshop-corpus.sha256` and
`xtask/psd-corpus.sha256` at `45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`) ship
real-application fixtures for:

- **Layered TIFF** (`.tif` / `.tiff` with Photoshop tag `37724`)
- **OpenRaster** (`.ora`)
- **Paint.NET** (`.pdn`)
- **Krita** (`.kra`)

Per review requirements, we do **not** substitute our own encoder's output as
fake external fixtures; those codecs remain tested by their round-trip and
structural unit tests until real-application fixtures for those formats are
added to a pinned corpus.
