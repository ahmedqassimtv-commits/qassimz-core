# Image decode corpus (ORDER 55 PR2, rules 38-39)

Generated with Pillow 13.0.0 (libwebp 1.6.0) plus hand-written PNG/ICC/PDF/SVG
writers and the PR #86 encoders (KRA/PDN) where noted. PSD/PSB/XCF files are
copied from tests/fixtures (see its README for provenance). Reference hashes
are FNV-1a 64 over canonical rgba16_unorm_premul bytes, computed independently
of the C++ decoder: source pixels for lossless formats, Pillow (libwebp/libjpeg)
decode for lossy formats, Pillow composite decode for PSD/PSB, spec-math ICC
matrix transform for ICC-tagged files, and the documented normal-over flatten
rule applied to PR #86 layer output for layered routing formats.

WIC parity subset (tests/win32): TIFF/PNG files with opaque or binary alpha and
no embedded profile, so WIC premultiplication and 8-to-16-bit expansion are
exact; the WIC format converter is not colour-managed, so ICC-tagged files are
covered by the portable tests only.

- tiff_rgb8.tif: 8-bit RGB TIFF decodes to canonical; untagged so assumed_srgb.
- tiff_rgb16.tif: 16-bit RGB TIFF (hand-written, little-endian); 16-bit samples preserved exactly; WIC parity member.
- tiff_tiled.tif: tiled TIFF (16x16 tiles) decodes to canonical.
- tiff_lzw.tif: LZW-compressed TIFF decodes to canonical.
- tiff_deflate.tif: Deflate-compressed TIFF decodes to canonical.
- tiff_icc.tif: TIFF ICC tag 34675 (Adobe RGB) extracted and transformed to sRGB working space.
- tiff_orientation6.tif: TIFF orientation 6 reported; pixels unrotated by default.
- tiff_gray8.tif: grayscale TIFF expands to RGB canonical.
- tiff_multipage.tif: two-page TIFF: first page decoded, frame_count 2, first_frame_only_applied.
- png_rgba8.png: 8-bit RGBA PNG with binary alpha; WIC parity member.
- png_rgba8_semi.png: 8-bit RGBA PNG with gradient alpha; premultiply rounding proven.
- png_rgb16.png: 16-bit RGBA PNG (hand-written) with binary alpha; WIC parity member.
- png_palette.png: palette PNG with tRNS (binary alpha) expands to canonical; WIC parity member.
- png_iccp.png: PNG iCCP (Adobe RGB) extracted byte-identical and transformed to sRGB.
- png_gray8.png: grayscale PNG expands to RGB canonical; WIC parity member.
- png_apng.png: APNG: first frame decoded, frame_count 2, first_frame_only_applied.
- webp_lossless_rgb.webp: VP8L lossless RGB pixel-exact vs libwebp reference (Pillow 13.0.0).
- webp_lossless_rgba.webp: VP8L lossless RGBA: alpha preserved exactly (exact=True).
- webp_lossless_palette.webp: VP8L few-colour image exercises color-index transform.
- webp_lossless_small.webp: VP8L 3x2 edge case: predictor edges and transparent pixel RGB preserved.
- webp_lossy_q90.webp: VP8 lossy q90 hash matches libwebp reference decode (Pillow 13.0.0, libwebp 1.6.0).
- webp_lossy_alpha.webp: VP8 lossy + ALPH chunk: alpha plane decoded and combined; hash vs libwebp reference.
- webp_iccp.webp: WebP ICCP chunk (Adobe RGB) extracted byte-identical and transformed to sRGB.
- webp_animated.webp: animated WebP: first frame decoded, frame_count 3, first_frame_only_applied.
- webp_exif_xmp.webp: WebP EXIF (orientation 6) and XMP chunks preserved as opaque metadata.
- psd_groups.psd: layered PSD with groups: decode returns the merged composite (rule 38 fallback); merged image compression RLE; ICC resource 1039 transformed to sRGB; reference: PR #86 merged Background layer (Pillow cannot read this file).
- psb_64bit.psb: PSB (large document) decodes to canonical via merged composite; merged image compression RLE; ICC resource 1039 transformed to sRGB; reference: PR #86 merged Background layer (Pillow cannot read this file).
- psd_rle.psd: PSD with RLE-compressed merged image decodes to canonical; merged image compression RLE; ICC resource 1039 transformed to sRGB; reference: PR #86 merged Background layer (Pillow cannot read this file).
- kra_layers.kra: KRA written by PR #86 encode_kra (Background + 200-opacity overlay); decode flattens bottom-to-top.
- pdn_layers.pdn: PDN written by PR #86 encode_pdn (Background + 200-opacity overlay); decode flattens bottom-to-top.
- ora_single.ora: OpenRaster single layer (hand-built zip) decodes to canonical.
- xcf_layers.xcf: GIMP XCF fixture: PR #86 layer output flattened by documented normal-over rule.
- svg_rects.svg: SVG with pixel-aligned rects rasterizes to exact fills.
- pdf_image.pdf: hand-written PDF with FlateDecode image XObject decodes to canonical.
- jpeg_rgb.jpg: JPEG q90 hash vs libjpeg reference decode (Pillow 13.0.0).
- tiff_truncated.tif: tiff_rgb8.tif cut to 60%: refused with kImageTruncatedFile.
- png_truncated.png: png_rgba8.png cut to 60%: refused with kImageTruncatedFile.
- webp_truncated.webp: webp_lossless_rgb.webp cut to 60%: refused with kImageTruncatedFile.
- webp_lossy_truncated.webp: webp_lossy_q90.webp cut to 60%: refused with kImageTruncatedFile.
- psd_truncated.psd: psd_groups.psd cut to 60%: refused with kImageTruncatedFile.
- jpeg_truncated.jpg: jpeg_rgb.jpg cut to 60%: refused with kImageTruncatedFile.
- webp_vp8_truncated.webp: webp_lossy_q90.webp cut inside the VP8 bitstream: refused with kImageTruncatedFile.
- kra_truncated.kra: kra_layers.kra cut to 60%: refused with kImageTruncatedFile (no end-of-central-directory record).
- ora_truncated.ora: ora_single.ora cut to 60%: refused with kImageTruncatedFile (no end-of-central-directory record).
- pdf_truncated.pdf: pdf_image.pdf cut to 60%: refused with kImageTruncatedFile (no end-of-file marker).
- png_lying.png: PNG IHDR declares 20000x20000 (3.2 GB canonical): refused before allocation.
- tiff_lying.tif: TIFF IFD declares 20000x20000: refused before allocation.
- webp_lying.webp: VP8L header declares 16384x16384: refused before allocation.
- psd_lying.psd: PSD header declares 20000x20000: refused before allocation.
- unknown.bin: unknown magic bytes refused with kImageUnsupportedFormat.

Real photographs (CC0)

Ten of the WebP fixtures are photographs rather than generated patterns:
`cc0_1_*`, `cc0_2_*` and `cc0_4_*` at q10, q50 and q90, plus `crop0_q10`.
They cover what the generated corpus cannot, macroblocks whose coded skip flag
is 0 but whose coefficients all decode to zero, which RFC 6386 section 15.1
excludes from internal-edge filtering. Each file's source, licence, author,
source page and SHA-256 are recorded in `REAL_IMAGE_SOURCES.md`; all sources are
CC0 from Wikimedia Commons and every bitstream was produced by reference
`cwebp` 1.6.0.

Forged WebP (dequantiser overflow)

`forged_dequant_overflow.webp` is not encoder output. It is a 16x16 VP8 key
frame with one macroblock, written by `forge_webp_overflow.py` (in this
directory, Python 3 standard library only, using a small VP8 boolean encoder
from RFC 6386 section 7.3 and the default coefficient probabilities read from
`src/webp_vp8_tables.hpp`). The Y2 block carries a category 6 token of +1500 at
the DC position and -2114 at the next, at base quantiser index 127, so
`value * quantiser` is 471000 and -930160, outside int16. libwebp 1.6.0 keeps
the low 16 bits of that product (vp8_dec.c lines 476 and 506) and this decoder
does the same; the expected hash comes from libwebp 1.6.0's own decode, not from
this engine. SHA-256 of the file:
`7d2d7db80066c6c295157ef1371a4aec4edf2c00800834bf788151b4a17af12a`.
Regenerate with `python3 forge_webp_overflow.py ../../src/webp_vp8_tables.hpp forged_dequant_overflow.webp`.
