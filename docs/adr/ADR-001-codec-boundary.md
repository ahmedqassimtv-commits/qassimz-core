# ADR-001: Codec boundary (FFmpeg behind `qcore-codec`)

- **Status:** **Accepted.** Owner decision, 2026-12-11. `engine/qcore-codec` links FFmpeg; the tests assert the GPL build is the one that linked.
- **Origin:** ORDER 65 §5.5 (the recommended pick) and §6 Stage G (the stage that is blocked on this decision).
- **Replaces:** the README sentence that called this "approved conceptually in `ADR-001`". No such record existed; this file is that record.

## Context

`qcore-video` has a decode seam (`decode_backend`) and `qcore-media` has frame and time contracts, but no decoder or encoder exists. Stage G of ORDER 65 needs exactly one real video importer working end to end through the plugin ABI. That needs a codec library.

ORDER 65 §5.5 recommends FFmpeg, built as LGPL, dynamically linked, with no GPL components, behind a new `qcore-codec` module (layer L5, loaded through an interface L3 owns, per `docs/QCORE_LAYERS.md`). Stage G says the stage starts only after the owner records the one-line decision: LGPL dynamic linking approved or not.

## Decision

**Approved: FFmpeg, full build including the GPL components, behind `qcore-codec`.**

- [x] **Approved:** FFmpeg, full build including the GPL components, behind `qcore-codec`.
- [ ] **Rejected:** use another route (name it here).

Decided by: the owner, Ahmed Mahrous, in writing on 2026-12-11 ("اعمل كل الخطوات دي والتوقيع وكل حاجة انت اعملها، معاك الموافقة"), relayed with these terms and no wider: full FFmpeg with GPL components is acceptable **because he is not selling the product and has said so explicitly**; the version is pinned and comes from the dependency manager, not a manual download.

This supersedes the framing above it. The draft decision on this page proposed an **LGPL** build, dynamically linked, with no GPL components (`no --enable-gpl`, no `--enable-nonfree`). The owner was asked and chose the opposite, knowingly: the GPL build is the one that ships in the engine. That is a wider licence than the draft recommended, and the obligations it creates are written down in `docs/LICENCE-NOTES.md` §5 rather than left to be rediscovered.

## What approval commits the project to

These come from ORDER 65 §5.5, §6 Stage G and §7, not from new design:

1. ~~The build is dynamically linked and contains no GPL components.~~ **Superseded by the decision above:** the build is GPL-enabled. What still holds is the recording requirement: the pull request that first links it records the exact version, the feature set and where the build comes from in `docs/LICENCE-NOTES.md` §5.
2. The FFmpeg version is pinned and named: **9.1**, resolved through the vcpkg baseline `ba33ef1a` in `vcpkg.json`, built by vcpkg from source. There is no manual download step and no vendored copy.
3. The dependency set is closed (README rule 4). Adding FFmpeg to `vcpkg.json` needs the written approval, licence review, supply-chain assessment and update policy that rule asks for. A recorded approval here covers the first of those only.
4. The decoder runs behind the Stage F plugin ABI. Per ORDER 65 §3.6 plugins run in-process in v1; because a codec parses untrusted media, decode should run in `qassimz-ipc-worker`, not in the host process. That placement is a design question for the Stage G pull request and is listed here so it is not forgotten.
5. FFmpeg's attack surface is large. Before it is enabled for user files, the demuxers and decoders actually needed are listed and everything else is compiled out. The current feature set is the vcpkg port's defaults plus `gpl`; narrowing it is a follow-up decision, and the codec tests name what is actually used.

## What approval does not commit the project to

- Encoding or export (deferred until a delivery format is required, ORDER 65 §6).
- GPU decode, audio output, or any MainConcept-class licensed SDK.
- Any claim that files qcore writes open in another application (ORDER 65 §10).

## Consequences if rejected

Stage G has no route to real video, and everything that depends on it (playback, preview, FilmCraft) stays blocked. The alternatives ORDER 65 names as change triggers are a delivery format FFmpeg cannot encode at the required quality, or a licence review that rejects LGPL dynamic linking.
