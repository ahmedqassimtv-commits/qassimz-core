# `.Qdt` Version 1 Container Format Specification (Normative)

**Status:** Normative (ORDER 54, Stage 2, Rule 123). When this specification and any implementation disagree, this specification wins and the implementation is fixed.

## 1. Container Structure (Rules 84–86)
- A `.Qdt` v1 file is a standard ZIP archive using **STORED (`0`) entries only**: no compression, no encryption, no ZIP64 requirement, and no multi-disk spanning.
- The ZIP end-of-central-directory (EOCD) comment MUST be the exact 5-byte ASCII sequence `QDT/1`. Any other comment is refused with `qdt_bad_container`.
- Directory entries (names ending in `/` or ZIP directory records) are forbidden (`qdt_bad_container`).
- Required entries:
  1. `qdt.json` — flat JSON manifest object (no arrays).
  2. `entries.tsv` — UTF-8 entry table.
  3. At least one payload entry (including the entry named by `primary_entry`).
  4. Optionally `preview.png` (or the entry named by `preview_entry`); never generated automatically for private documents (Rule 103).

## 2. Manifest (`qdt.json`, Rules 87–89)
`qdt.json` is a flat UTF-8 JSON object containing **no JSON arrays anywhere** (the engine's `qcore-json` parser rejects arrays outright). In version 1, the required fields are:

| Field | Type & Rule |
|---|---|
| `qdt_version` | Integer `1`. Checked **first** before any other field is trusted (Rule 97). |
| `doc_type` | Reverse-DNS string (`a-z`, `0-9`, `.`, 3–6 segments, <= 96 chars). |
| `doc_id` | UUID string created once and never regenerated across save, save-as, copy, or move (Rule 112). |
| `doc_rev` | Non-negative integer incremented on each save / save-as. |
| `app_min_version` | Strict three-part semantic version string (`MAJOR.MINOR.PATCH`). Enforced as a separate gate against the caller-supplied `app_version` (`qdt_app_too_old`, Rule 101). Caller `app_version` accepts full SemVer (`MAJOR.MINOR.PATCH[-prerelease][+build]`); comparison is performed on the three numeric parts only (pre-release and build metadata are ignored for the gate, while malformed `app_version` strings fail closed with `qdt_bad_manifest`). |
| `created_utc` | Strict ISO-8601 UTC string ending in `Z`. |
| `modified_utc` | Strict ISO-8601 UTC string ending in `Z`. |
| `created_by_app` | Non-empty string identifying the creating application. |
| `created_by_version` | Non-empty string identifying the creating application version. |
| `entry_count` | Non-negative integer equal to the number of data rows in `entries.tsv`. |
| `primary_entry` | Valid entry name present in both `entries.tsv` and the archive. |
| `preview_entry` | Valid entry name, or `""` when no preview is present. |
| `flags` | Empty JSON object `{}` in version 1. |
| `signed` | Boolean `false` in version 1. |

The container **describes and never instructs** (Rule 93): no field may name an executable, script, URL to fetch, or filesystem path to write.

## 3. Entry Table (`entries.tsv`, Rules 90–92)
- Kept as a separate file (`entries.tsv`); lists never move into `qdt.json` (Rule 91).
- UTF-8, LF (`\n`) line endings only, no BOM, trailing LF required.
- Header line is exact: `name\trole\tmedia_type\tsha256\tbyte_size`.
- Each data line has exactly five TAB-separated fields with no quoting and no escaping:
  - `name`: relative, forward slashes only, <= 255 UTF-8 bytes, no control characters (`< 0x20` or `0x7F`), no leading/trailing `/`, no `:` or drive letter, no `.` or `..` segments, and no reserved Windows device name (`CON`, `PRN`, `AUX`, `NUL`, `COM0`–`COM9`, `LPT0`–`LPT9`, with or without extension). Enforced independently by reader and writer (Rule 92).
  - `role`: `primary`, `payload`, `preview`, or `sidecar` in v1 (unknown roles mark the opened document read-only per Rule 98).
  - `media_type`: non-empty MIME media type.
  - `sha256`: 64 lowercase hexadecimal characters.
  - `byte_size`: non-negative decimal integer.

## 4. Integrity, Versioning, Compatibility & Save Atomicity (Rules 95–103, 110–112)
- Every entry's byte length and SHA-256 are verified against the bytes read from the archive before use; any mismatch is `qdt_hash_mismatch` (Rule 95). Hashes verify integrity only — they are **not** signatures, and the word `trusted` never appears in code or verify output (Rules 96, 110).
- **Version & compatibility matrix (Rules 97–101):**
  - `qdt_version > reader_version`: refused immediately with `qdt_too_new` naming both versions; never partially parsed.
  - `app_min_version > app_version`: refused with `qdt_app_too_old` (comparing the three numeric parts of `app_version` only). When `app_version` is `None` (omitted), no default is substituted from the package's `__version__`, and the version gate is reported as `not_evaluated` rather than passed.
  - Unknown top-level manifest key or unknown entry role: document opens marked **read-only** for the session; in-place overwrite is refused and saving requires writing a new file (`save_as`) so unknown future data is never silently destroyed (Rules 98, 99, 121).
- **Atomic save & `save_as` (Rules 111–112):**
  - Writes to a temporary file in the target's parent directory, flushes and `fsync`s, then atomically replaces the target (`os.replace`).
  - `save_as` writes a distinct file preserving `doc_id` and incrementing `doc_rev`.
- **Verify command (`packages.qassimz_qdt.verify`, Rule 110):**
  - Answers one question: is this file intact and readable by this app? Accepts `<path.qdt>` and an optional `--app-version <semver>` argument (never defaulting to the package's `__version__`).
  - Prints `doc_type`, `doc_id`, `revision`, `owning_app`, `version_gate`, and a separate `read_only` field (with reason when `true`).
  - `version_gate` takes only one of three values: `passed` (evaluated against an explicit `app_version` and accepted), `refused:<error_code>` (refused with that exact named error code), or `not_evaluated` (`app_version` was omitted / `None`). Read-only status is never merged into `version_gate`.
  - Never prints the word `trusted`.

## 5. Limits (Rule 104)
Enforced identically on read and write (`qdt_limit_exceeded` when exceeded):
- Maximum entries: **512**
- Maximum `qdt.json` size: **256 KiB** (262,144 bytes)
- Maximum `entries.tsv` size: **256 KiB** (262,144 bytes)
- Maximum single entry size: **4 GiB** (4,294,967,296 bytes)
- Maximum total uncompressed size: **8 GiB** (8,589,934,592 bytes)
- Maximum entry name length: **255 UTF-8 bytes**

## 6. Named Error Codes (Rule 105)
Exactly these nine stable error codes and no others:
`qdt_too_new`, `qdt_bad_container`, `qdt_bad_manifest`, `qdt_bad_entry_name`, `qdt_hash_mismatch`, `qdt_limit_exceeded`, `qdt_missing_primary`, `qdt_unknown_type`, `qdt_app_too_old`.

## 7. Golden Corpus (Rules 113–114)
14 normative test containers live in `packages/qassimz_qdt/tests/corpus/` with one-line descriptions in `packages/qassimz_qdt/tests/corpus/README.md`, executed in CI on every run.
