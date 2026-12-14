# Codec pinning and the replacement route

Design for pinning the packaged codec DLLs by hash, and for the route that lets a user
replace them. Two goals, deliberately kept apart:

- **Official-package pinning** - the packaged path rejects accidental or unauthorized
  substitution of the packaged codec DLLs.
- **The replacement acceptance test** - a documented user replacement works on a staged
  non-admin Windows install, without a vendor re-sign.

They pull against each other, so the route comes first: a pin design that cannot say how a
replacement works would satisfy the first goal and fail the licence.

Status: design, not implemented. No code exists for any of this yet.

## 1. The replacement route (LGPL 2.1 section 6(b))

The obligation, quoted from the licence: a suitable shared library mechanism is one that
"will operate properly with a modified version of the library, if the user installs one, as
long as the modified version is interface-compatible with the version that the work was
made with" (LGPL 2.1, section 6(b); section 4 is the object-code-and-source obligation for
distributing the Library itself, which is not this case).

### Where the libraries live and what a user replaces

The five DLLs sit in `worker-codecs\` beside `qassimz-ipc-worker.exe`, as ordinary files
that are not embedded, renamed or folded into the worker. A replacement is those files,
replaced in place with an interface-compatible build.

### What the worker checks before it loads them

Three states, decided per file, and the decision is what the user's replacement meets:

1. **Pinned.** The file's SHA-256 matches the pin for this build (section 2). Load. This is
   the packaged path and the default.
2. **Replacement accepted.** The digest differs, and the user has opted in by placing a
   plain-text `worker-codecs\REPLACEMENT.txt` that names what was installed (build version,
   where it came from, why). The worker then runs the interface check below and, if it
   passes, loads the file, logs the substitution with both digests, and records it as state
   the about box can show. The opt-in is a file the user writes, not a setting the app
   writes, so an accidental substitution cannot produce it.
3. **Refused.** The digest differs and there is no opt-in, or the interface check fails.
   Nothing loads. The log names the file, the expected and the actual digest, which check
   failed if any, and what to do about it.

### Where the decision lands in the code

`with_packaged_codec_runtime` in `apps/qassimz-ipc-worker/src/codec_runtime_win32.cpp` already
does part of this: it loads the five DLLs from `worker-codecs`, checks each loaded module's
path, and refuses a build whose `avutil_license` does not start with `LGPL`. The design adds
two things there, in this order, per file: the digest check before `LoadLibraryExW`, and the
rest of the interface check after it. The accept-or-refuse policy is one small function the
loader calls, so it can be unit tested without DLLs.

### What "interface-compatible" means mechanically

Checked against the loaded modules before the first decode, and each check names itself in
the failure:

- **Version:** `avutil_version()` and `avcodec_version()` report the same major and minor
  the worker was built against. A different major is refused outright; a different minor is
  refused with a message naming both numbers.
- **Licence:** `avutil_license()` reports LGPL. This check already exists in the loader and
  stays; the change is only that a refusal now names the replacement as its cause. A GPL or
  nonfree build is refused, because loading it would change the licence position of the
  whole worker.
- **Exports:** the functions the worker actually calls resolve. A library that loads but
  lacks one is refused with the missing symbol named.

### What the user sees when a replacement is refused

Not a silent "failed to load". The refusal is a decode failure whose message names the file
and the reason, written to `%TEMP%\qassimz-worker-stderr.log` (the host captures it, REG-264)
and it must reach the page as the failure detail rather than a generic failure. The three
common cases have distinct text:
"not the build this version expects" (digest, no opt-in), "replacement is not
interface-compatible" (with the check that failed), and "replacement could not be loaded"
(with the loader error).

## 2. Pinning (official packages)

- **What is pinned.** Every DLL the packaging step stages into `worker-codecs`, not only the
  five FFmpeg components. `stage_worker_ffmpeg.ps1` already resolves the five by name
  pattern and then walks their imports, staging whatever else they need; a pin over the five
  alone would leave the rest of the shipped closure unverified. The pin set is exactly the
  staged inventory.
- **One implementation of the closure rule.** That rule lives in the staging script, which
  gains an emit mode that writes the pin list (one `{name, sha256}` line per staged file);
  `cmake/WriteCodecPinHeader.cmake` turns that list into `qassimz_codec_digests.h` for the
  Windows build to compile in, so the header format stays beside the existing digest
  generator and only the rule lives in the script. The packaging
  run then re-hashes what it staged against the same pin and fails on any difference, on a
  missing file or on an extra file. Two copies of the rule would drift; this keeps one.
- **Where it is also recorded.** The signed `worker-manifest.json` gains the same entries, so
  a release artifact carries them through the existing Ed25519 payload and rollback guard
  rather than needing a second trust root.
- **What the worker does with it.** It hashes each DLL as it opens it and compares against
  the pin before `LoadLibraryExW`, inside `with_packaged_codec_runtime`. A mismatch is a
  refusal, not a warning. A file present in `worker-codecs` that the pin does not name is
  also a refusal, so an added DLL cannot ride along. The verdict is computed once per worker
  process and replayed: the shipped closure is 21 DLLs, which is not worth re-reading on
  every decode, and the window that leaves is inside the worker's own directory (section 2,
  the gap this leaves).
- **Why hash and not path.** REG-264 records what a container cost: the worker can no longer
  walk the ancestor chain or resolve a final path for its codec DLLs, because it has no
  traverse rights. A hash verifies the bytes regardless of how they were reached, which is
  both the property that survives the container and the stronger property in general.
- **The gap this leaves, stated plainly.** The worker hashes the file and then asks the
  loader for it by path, so a file swapped in between the two steps would load unverified.
  Closing that fully means loading from a mapped section rather than a path, which Windows
  does not offer for DLLs. The window is inside the worker's own directory, which REG-264
  already puts inside the trust boundary, so this design does not widen what an attacker
  with write access there can already do.

### Manifest schema change

`worker-manifest.json` is `{"version": <int>, "sha256": "<hex>"}` with a strict shape: any
other key is rejected. Adding codec entries is therefore a schema change, not an addition:

- payload becomes `{"version", "sha256", "codecs": [{"name", "sha256"}, ...]}`, one entry
  per staged DLL, strict shape preserved;
- the payload type stays `worker-manifest`, so the signature and the pinned keys do not
  change;
- the `version` integer keeps its rollback meaning: a manifest whose codec list differs is a
  different release, and the rollback guard already orders releases by that integer;
- the host verifies the codec list against the same pin the worker uses, so a manifest that
  disagrees with the build is refused before a process starts, with the same terminal
  behaviour as a worker digest mismatch.

## 3. The acceptance test (what CI has to prove)

Two halves, and both are needed: the packaged path must refuse substitution, and a
documented replacement must work.

**Staged, in the release job, as a standard user** - reusing the standard-user mechanism the
release job already has for the credential and app-dir suites, and driving
`qassimz-ipc-worker.exe --check-codec-runtime` (the self-test the staging script already
runs) for each refusal case, with a full staged first-frame run only for the acceptance case:

- *Acceptance:* append bytes to one packaged DLL (a valid PE ignores trailing bytes, so the
  file still loads and the ABI is unchanged), write `REPLACEMENT.txt`, run the staged host's
  first-frame path. It must decode, and the log must record the substitution with both
  digests. This proves the route - a differing digest is accepted when the user opted in and
  the interface check passes - rather than proving that an arbitrary third-party rebuild
  works, which is a heavier job named under what this does not do.
- *Refusal without opt-in:* the same mutated DLL, no `REPLACEMENT.txt`. Must refuse, name
  the file and both digests, and not decode.
- *Refusal on a broken file:* a truncated DLL with the opt-in present. Must refuse at load
  and name the loader error rather than crashing.

**Unit, portable, every leg:**

- `CodecPinDigest` (4 cases): a matching set is accepted; one mismatched digest is refused
  and names the file; a missing file is refused; a file the pin does not name is refused.
- `CodecReplacementDecision` (4 cases): pinned bytes load; differing bytes without the
  opt-in are refused; differing bytes with the opt-in and a passing interface check are
  accepted and flagged; a failing interface check is refused and names which check failed.
  The interface check takes version and licence values as arguments, so the GPL and
  major-version cases are unit tests with fakes rather than CI artifacts that do not exist.

**Counts:** eight new portable tests, so Linux 1280 to 1288, Windows 1749 to 1757, Windows
ASan 1746 to 1754, with `CodecPinDigest` and `CodecReplacementDecision` added to
`_portable_suites` in alphabetical position. The staged tests are job steps, not ctest
entries, and do not move the counts. The exact numbers land with the implementation and are
enforced by the count gate.

## 4. What this does not do

- It does not authenticate a replacement. A user who opts in gets whatever they installed,
  which is the point of the route; the pin protects the packaged path, not a user who has
  deliberately replaced the libraries.
- It does not protect against an attacker who can write to the install directory: such an
  attacker can replace the marker as easily as the DLL. REG-264 already says the worker's
  own directory is inside the trust boundary by construction.
- It does not make the FFmpeg source offer, the notices or the release packaging work that
  REG-245 tracks. Those are separate obligations on the same libraries.
- It does not change how the DLLs are built or which build ships. The vcpkg port, the
  LGPL-only feature list and the licence gate (REG-234) stay exactly as they are.
