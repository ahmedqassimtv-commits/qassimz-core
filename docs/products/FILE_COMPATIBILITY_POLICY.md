# QASSIMZ File Compatibility & Interchange Policy

## Core Principles

1. **Native Project First:** Every QASSIMZ product owns a versioned native project format with guaranteed round-trip fidelity, Autosave, Crash Recovery, and schema migration.
2. **Transparent Third-Party Matrix:** Proprietary and open interchange formats must be documented with explicit support status: **Full Read**, **Partial Read**, **Full Write**, **Partial Write**, and **Unsupported Elements**.
3. **Closed Dependency Rule:** Per `README.md`, adding any third-party codec/parser library (such as LGPL FFmpeg, libraw, or PDF engines) requires explicit owner sign-off, license audit, supply-chain review, and update policy before opening a PR.
4. **Untrusted Input Isolation:** All third-party format decoding runs inside `qassimz-ipc-worker` with strict memory/time bounds, cancellation support, and corrupted-file fuzz/corpus tests.

## Target Interchange Formats by Domain

| Domain | Primary Apps | Target Interchange Formats |
|---|---|---|
| Raster & Photography | PhotoDraft, LightDraft | PNG, JPEG, TIFF, WebP, PSD, PSB, DNG/RAW |
| Vector & UI | VectorDraft, UIDraft | SVG, PDF, AI (PDF-compatible stream), EPS |
| Video & Motion | FilmCraft, EffectDraft, MediaDraft | MP4, MOV, MXF, H.264, H.265, PRPROJ, OTIO, XML, EDL |
| Audio | AudioDraft, FilmCraft | WAV, FLAC, MP3, AAC, OMF/AAF |
| Publishing & Documents | PageDraft, DocDraft | PDF (PDF/A, PDF/X), IDML, EPUB |
| Typography | FontDraft (Suite-wide) | OTF, TTF, WOFF, WOFF2, Variable Fonts |

## Definition of Done for Any Format Parser/Exporter

- Public C++ contract in `engine/qcore-*` independent of any third-party library types.
- Valid, corrupted, empty, oversized, and cancellation test fixtures (licensed or generated in-repo with SHA-256 verification where needed).
- Explicit error reporting to the UI with zero silent data loss on unsupported elements.
