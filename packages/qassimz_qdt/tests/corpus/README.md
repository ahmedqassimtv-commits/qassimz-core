# .Qdt v1 Golden Corpus (ORDER 54 Stage 2, Rule 113)

A change to any file in this directory is a format change and requires the same review as a code change (ORDER 54 rule 114).

| File | What it proves |
|---|---|
| `01_valid_minimal.qdt` | Minimal valid v1 container (`qdt.json`, `entries.tsv`, one `primary` payload, EOCD `QDT/1`) opens writable and routes to `QASSIMZ.Host`. |
| `02_valid_with_preview.qdt` | Valid v1 container carrying an optional `preview.png` entry opens writable with both payloads hash-verified. |
| `03_newer_qdt_version.qdt` | Future `qdt_version: 99` is refused immediately with `qdt_too_new` naming both container and reader versions (Rule 120). |
| `04_older_qdt_version.qdt` | Unsupported `qdt_version: 0` is refused with `qdt_bad_manifest` before trusting any other field. |
| `05_unknown_manifest_key.qdt` | Valid v1 container with an unknown top-level manifest key opens marked `read_only=True` and refuses in-place overwrite (Rule 121). |
| `06_unknown_entry_role.qdt` | Valid v1 container with an unknown entry role in `entries.tsv` opens marked `read_only=True` and requires save-as to a new file. |
| `07_bad_entry_traversal.qdt` | Entry name containing a `..` traversal segment is refused with `qdt_bad_entry_name`. |
| `08_bad_entry_reserved_device.qdt` | Entry name using a reserved Windows device name (`CON.txt`) is refused with `qdt_bad_entry_name`. |
| `09_hash_mismatch.qdt` | Payload bytes whose SHA-256 differs from `entries.tsv` are refused with `qdt_hash_mismatch` before use. |
| `10_oversized_entry_count.qdt` | Container with 513 entries (over the 512 limit) is refused with `qdt_limit_exceeded`. |
| `11_missing_manifest.qdt` | Container missing `qdt.json` is refused with `qdt_bad_manifest`. |
| `12_missing_primary_entry.qdt` | Container whose `primary_entry` is absent from `entries.tsv`/archive is refused with `qdt_missing_primary`. |
| `13_truncated_archive.qdt` | Truncated ZIP file is refused with `qdt_bad_container` without raising an exception. |
| `14_wrong_eocd_comment.qdt` | Archive whose EOCD comment is not `QDT/1` is refused with `qdt_bad_container`. |
