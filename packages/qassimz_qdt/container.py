"""STORED-only .Qdt v1 ZIP container reader, writer, atomic save, and save-as (ORDER 54 Stage 2)."""

from __future__ import annotations

import hashlib
import os
import tempfile
import zipfile
from dataclasses import dataclass, replace
from pathlib import Path
from typing import Dict, Mapping, Optional, Tuple, Union

from .entries import (
    EntryTable,
    QdtEntry,
    parse_entries_tsv,
    serialize_entries_tsv,
    validate_entry_name,
)
from .errors import (
    QDT_BAD_CONTAINER,
    QDT_BAD_MANIFEST,
    QDT_HASH_MISMATCH,
    QDT_LIMIT_EXCEEDED,
    QDT_MISSING_PRIMARY,
    QdtResult,
)
from .limits import (
    CURRENT_QDT_VERSION,
    EOCD_COMMENT,
    MAX_ENTRIES,
    MAX_ENTRIES_TSV_BYTES,
    MAX_ENTRY_BYTES,
    MAX_MANIFEST_BYTES,
    MAX_TOTAL_UNCOMPRESSED_BYTES,
)
from .manifest import QdtManifest, parse_manifest_json, serialize_manifest_json

PathLike = Union[str, Path]


@dataclass(frozen=True)
class QdtDocument:
    manifest: QdtManifest
    entries: Tuple[QdtEntry, ...]
    payloads: Mapping[str, bytes]
    read_only: bool = False
    read_only_reason: str = ""
    source_path: Optional[Path] = None
    version_gate: str = "not_evaluated"


def _sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def open_container(
    path: PathLike,
    *,
    reader_version: int = CURRENT_QDT_VERSION,
    app_version: Optional[str] = None,
) -> QdtResult[QdtDocument]:
    """Open and verify a .Qdt container. Never raises on malformed files (ORDER 54 rule 109)."""
    target = Path(path)
    try:
        if not target.is_file():
            return QdtResult.failure(
                QDT_BAD_CONTAINER, f"container file does not exist: {target}"
            )
    except OSError as exc:
        return QdtResult.failure(QDT_BAD_CONTAINER, f"cannot stat container: {exc}")

    try:
        zf = zipfile.ZipFile(target, mode="r")
    except (zipfile.BadZipFile, OSError, ValueError) as exc:
        return QdtResult.failure(
            QDT_BAD_CONTAINER, f"file is not a valid ZIP container: {exc}"
        )

    with zf:
        # Rule 85: EOCD comment must be exact QDT/1.
        if zf.comment != EOCD_COMMENT:
            return QdtResult.failure(
                QDT_BAD_CONTAINER,
                f"invalid end-of-central-directory comment: expected {EOCD_COMMENT!r}, got {zf.comment!r}",
            )

        infos = zf.infolist()
        if not infos:
            return QdtResult.failure(QDT_BAD_CONTAINER, "container archive is empty")

        # Validate ZIP structure before reading any payload: STORED only, no
        # encryption, no directory entries, no duplicate names, entry limits.
        seen_zip_names = set()
        total_uncompressed = 0
        for info in infos:
            if info.is_dir() or info.filename.endswith("/"):
                return QdtResult.failure(
                    QDT_BAD_CONTAINER,
                    f"directory entries are forbidden in .Qdt containers: {info.filename!r}",
                )
            if info.flag_bits & 0x1:
                return QdtResult.failure(
                    QDT_BAD_CONTAINER,
                    f"encrypted entries are forbidden in .Qdt v1: {info.filename!r}",
                )
            if info.compress_type != zipfile.ZIP_STORED:
                return QdtResult.failure(
                    QDT_BAD_CONTAINER,
                    f"entry {info.filename!r} uses compression method {info.compress_type}; only STORED (0) is allowed",
                )
            if info.file_size != info.compress_size:
                return QdtResult.failure(
                    QDT_BAD_CONTAINER,
                    f"entry {info.filename!r} compressed size differs from uncompressed size",
                )
            if info.file_size > MAX_ENTRY_BYTES:
                return QdtResult.failure(
                    QDT_LIMIT_EXCEEDED,
                    f"entry {info.filename!r} exceeds maximum entry size of {MAX_ENTRY_BYTES} bytes",
                )
            total_uncompressed += info.file_size
            if total_uncompressed > MAX_TOTAL_UNCOMPRESSED_BYTES:
                return QdtResult.failure(
                    QDT_LIMIT_EXCEEDED,
                    f"container uncompressed total exceeds {MAX_TOTAL_UNCOMPRESSED_BYTES} bytes",
                )
            name_check = validate_entry_name(info.filename)
            if not name_check.ok:
                assert name_check.error is not None
                return QdtResult.failure(name_check.error.code, name_check.error.message)
            if info.filename in seen_zip_names:
                return QdtResult.failure(
                    QDT_BAD_CONTAINER,
                    f"duplicate ZIP entry name in container: {info.filename!r}",
                )
            seen_zip_names.add(info.filename)

        # Required metadata entries: qdt.json and entries.tsv.
        if "qdt.json" not in seen_zip_names:
            return QdtResult.failure(
                QDT_BAD_MANIFEST, "container is missing required entry 'qdt.json'"
            )
        if "entries.tsv" not in seen_zip_names:
            return QdtResult.failure(
                QDT_BAD_MANIFEST, "container is missing required entry 'entries.tsv'"
            )

        manifest_info = zf.getinfo("qdt.json")
        if manifest_info.file_size > MAX_MANIFEST_BYTES:
            return QdtResult.failure(
                QDT_LIMIT_EXCEEDED,
                f"qdt.json exceeds maximum size of {MAX_MANIFEST_BYTES} bytes",
            )
        try:
            manifest_raw = zf.read("qdt.json")
        except (zipfile.BadZipFile, OSError, EOFError, RuntimeError) as exc:
            return QdtResult.failure(QDT_BAD_CONTAINER, f"failed reading qdt.json: {exc}")

        manifest_res = parse_manifest_json(
            manifest_raw, reader_version=reader_version, app_version=app_version
        )
        if not manifest_res.ok:
            assert manifest_res.error is not None
            return QdtResult.failure(manifest_res.error.code, manifest_res.error.message)
        assert manifest_res.value is not None
        manifest = manifest_res.value

        entries_info = zf.getinfo("entries.tsv")
        if entries_info.file_size > MAX_ENTRIES_TSV_BYTES:
            return QdtResult.failure(
                QDT_LIMIT_EXCEEDED,
                f"entries.tsv exceeds maximum size of {MAX_ENTRIES_TSV_BYTES} bytes",
            )
        try:
            entries_raw = zf.read("entries.tsv")
        except (zipfile.BadZipFile, OSError, EOFError, RuntimeError) as exc:
            return QdtResult.failure(QDT_BAD_CONTAINER, f"failed reading entries.tsv: {exc}")

        table_res = parse_entries_tsv(entries_raw)
        if not table_res.ok:
            assert table_res.error is not None
            return QdtResult.failure(table_res.error.code, table_res.error.message)
        assert table_res.value is not None
        table: EntryTable = table_res.value

        if len(table.entries) > MAX_ENTRIES:
            return QdtResult.failure(
                QDT_LIMIT_EXCEEDED,
                f"entry count {len(table.entries)} exceeds maximum of {MAX_ENTRIES}",
            )
        if manifest.entry_count != len(table.entries):
            return QdtResult.failure(
                QDT_BAD_MANIFEST,
                f"manifest entry_count ({manifest.entry_count}) does not match entries.tsv rows ({len(table.entries)})",
            )
        if not table.entries:
            return QdtResult.failure(
                QDT_MISSING_PRIMARY, "container has no payload entries"
            )

        table_by_name = {entry.name: entry for entry in table.entries}
        if manifest.primary_entry not in table_by_name:
            return QdtResult.failure(
                QDT_MISSING_PRIMARY,
                f"primary_entry {manifest.primary_entry!r} is missing from entries.tsv",
            )
        if manifest.primary_entry not in seen_zip_names:
            return QdtResult.failure(
                QDT_MISSING_PRIMARY,
                f"primary_entry {manifest.primary_entry!r} is missing from container archive",
            )
        if manifest.preview_entry:
            if manifest.preview_entry not in table_by_name or manifest.preview_entry not in seen_zip_names:
                return QdtResult.failure(
                    QDT_BAD_MANIFEST,
                    f"preview_entry {manifest.preview_entry!r} is missing from container",
                )

        # Every payload entry in entries.tsv must exist in the ZIP and match
        # both byte_size and sha256 (ORDER 54 rule 95).
        expected_zip_entries = {"qdt.json", "entries.tsv"} | set(table_by_name.keys())
        extra_zip_entries = sorted(seen_zip_names - expected_zip_entries)
        if extra_zip_entries:
            return QdtResult.failure(
                QDT_BAD_CONTAINER,
                f"unlisted archive entries found: {', '.join(extra_zip_entries)}",
            )

        payloads: Dict[str, bytes] = {}
        for entry in table.entries:
            if entry.name not in seen_zip_names:
                return QdtResult.failure(
                    QDT_BAD_CONTAINER,
                    f"entry {entry.name!r} listed in entries.tsv is missing from archive",
                )
            try:
                data = zf.read(entry.name)
            except (zipfile.BadZipFile, OSError, EOFError, RuntimeError) as exc:
                return QdtResult.failure(
                    QDT_BAD_CONTAINER, f"failed reading entry {entry.name!r}: {exc}"
                )
            if len(data) != entry.byte_size:
                return QdtResult.failure(
                    QDT_HASH_MISMATCH,
                    f"entry {entry.name!r} byte length {len(data)} does not match recorded byte_size {entry.byte_size}",
                )
            actual_hash = _sha256_hex(data)
            if actual_hash != entry.sha256:
                return QdtResult.failure(
                    QDT_HASH_MISMATCH,
                    f"entry {entry.name!r} SHA-256 mismatch (expected {entry.sha256}, actual {actual_hash})",
                )
            payloads[entry.name] = data

        read_only_reasons = []
        if manifest.has_unknown_keys:
            read_only_reasons.append(
                f"unknown manifest keys: {', '.join(manifest.unknown_keys)}"
            )
        if table.has_unknown_role:
            read_only_reasons.append("unknown entry role in entries.tsv")
        read_only = bool(read_only_reasons)

        return QdtResult.success(
            QdtDocument(
                manifest=manifest,
                entries=table.entries,
                payloads=payloads,
                read_only=read_only,
                read_only_reason="; ".join(read_only_reasons),
                source_path=target,
                version_gate="passed" if app_version is not None else "not_evaluated",
            )
        )


def _atomic_write_zip(
    target: Path,
    manifest_bytes: bytes,
    entries_tsv_bytes: bytes,
    entries: Tuple[QdtEntry, ...],
    payloads: Mapping[str, bytes],
) -> QdtResult[Path]:
    parent = target.parent
    try:
        parent.mkdir(parents=True, exist_ok=True)
    except OSError as exc:
        return QdtResult.failure(
            QDT_BAD_CONTAINER, f"cannot create target directory {parent}: {exc}"
        )

    tmp_path: Optional[Path] = None
    try:
        fd, raw_tmp = tempfile.mkstemp(
            prefix=".qdt-tmp-", suffix=".qdt", dir=str(parent)
        )
        tmp_path = Path(raw_tmp)
        with os.fdopen(fd, "wb") as handle:
            with zipfile.ZipFile(
                handle, mode="w", compression=zipfile.ZIP_STORED, allowZip64=False
            ) as zf:
                zf.comment = EOCD_COMMENT
                zf.writestr("qdt.json", manifest_bytes, compress_type=zipfile.ZIP_STORED)
                zf.writestr("entries.tsv", entries_tsv_bytes, compress_type=zipfile.ZIP_STORED)
                for entry in entries:
                    zf.writestr(
                        entry.name,
                        payloads[entry.name],
                        compress_type=zipfile.ZIP_STORED,
                    )
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_path, target)
        tmp_path = None
        return QdtResult.success(target)
    except OSError as exc:
        return QdtResult.failure(
            QDT_BAD_CONTAINER, f"atomic container write failed: {exc}"
        )
    finally:
        if tmp_path is not None:
            try:
                tmp_path.unlink(missing_ok=True)
            except OSError:
                pass


def write_container(
    path: PathLike,
    manifest: QdtManifest,
    entries: Tuple[QdtEntry, ...],
    payloads: Mapping[str, bytes],
    *,
    private: bool = False,
) -> QdtResult[Path]:
    """Validate every Stage 2 rule before writing atomically (ORDER 54 rules 103, 108, 111)."""
    target = Path(path)

    # Rule 103: private documents must never carry an auto-generated preview.
    if private and (
        manifest.preview_entry or any(e.role == "preview" for e in entries)
    ):
        return QdtResult.failure(
            QDT_BAD_MANIFEST,
            "private documents must not include a preview entry (ORDER 54 rule 103)",
        )

    if not entries:
        return QdtResult.failure(
            QDT_MISSING_PRIMARY, "writer refuses to create a container with no entries"
        )
    if len(entries) > MAX_ENTRIES:
        return QdtResult.failure(
            QDT_LIMIT_EXCEEDED,
            f"entry count {len(entries)} exceeds maximum of {MAX_ENTRIES}",
        )
    if manifest.entry_count != len(entries):
        return QdtResult.failure(
            QDT_BAD_MANIFEST,
            f"manifest entry_count ({manifest.entry_count}) must equal number of entries ({len(entries)})",
        )

    manifest_res = serialize_manifest_json(manifest)
    if not manifest_res.ok:
        assert manifest_res.error is not None
        return QdtResult.failure(manifest_res.error.code, manifest_res.error.message)
    assert manifest_res.value is not None
    manifest_bytes = manifest_res.value

    entries_res = serialize_entries_tsv(entries)
    if not entries_res.ok:
        assert entries_res.error is not None
        return QdtResult.failure(entries_res.error.code, entries_res.error.message)
    assert entries_res.value is not None
    entries_tsv_bytes = entries_res.value

    entry_names = {e.name for e in entries}
    if manifest.primary_entry not in entry_names:
        return QdtResult.failure(
            QDT_MISSING_PRIMARY,
            f"primary_entry {manifest.primary_entry!r} is missing from entries",
        )
    if manifest.preview_entry and manifest.preview_entry not in entry_names:
        return QdtResult.failure(
            QDT_BAD_MANIFEST,
            f"preview_entry {manifest.preview_entry!r} is missing from entries",
        )
    if set(payloads.keys()) != entry_names:
        return QdtResult.failure(
            QDT_BAD_CONTAINER,
            "payload map keys must match entries exactly",
        )

    total_uncompressed = len(manifest_bytes) + len(entries_tsv_bytes)
    for entry in entries:
        data = payloads[entry.name]
        if not isinstance(data, (bytes, bytearray)):
            return QdtResult.failure(
                QDT_BAD_CONTAINER, f"payload for {entry.name!r} must be bytes"
            )
        if len(data) != entry.byte_size:
            return QdtResult.failure(
                QDT_HASH_MISMATCH,
                f"payload size for {entry.name!r} ({len(data)}) does not match entry.byte_size ({entry.byte_size})",
            )
        if _sha256_hex(bytes(data)) != entry.sha256:
            return QdtResult.failure(
                QDT_HASH_MISMATCH,
                f"payload SHA-256 for {entry.name!r} does not match entry.sha256",
            )
        total_uncompressed += len(data)
        if total_uncompressed > MAX_TOTAL_UNCOMPRESSED_BYTES:
            return QdtResult.failure(
                QDT_LIMIT_EXCEEDED,
                f"total uncompressed bytes exceed {MAX_TOTAL_UNCOMPRESSED_BYTES}",
            )

    return _atomic_write_zip(
        target,
        manifest_bytes,
        entries_tsv_bytes,
        entries,
        {k: bytes(v) for k, v in payloads.items()},
    )


def save_container(
    doc: QdtDocument,
    target_path: Optional[PathLike] = None,
    *,
    private: bool = False,
) -> QdtResult[QdtDocument]:
    """Save a document in place atomically. Refuses in-place overwrite when read_only (ORDER 54 rules 98, 99, 111, 121)."""
    dest = Path(target_path) if target_path is not None else doc.source_path
    if dest is None:
        return QdtResult.failure(QDT_BAD_CONTAINER, "no target path specified for save")

    if doc.read_only:
        if doc.source_path is None or dest.resolve() == doc.source_path.resolve():
            return QdtResult.failure(
                QDT_BAD_MANIFEST,
                f"document is read-only ({doc.read_only_reason}) and cannot be overwritten in place; use save_as to write a new file",
            )

    updated_manifest = replace(
        doc.manifest,
        doc_rev=doc.manifest.doc_rev + 1,
        unknown_keys=(),
    )
    written = write_container(
        dest,
        updated_manifest,
        doc.entries,
        doc.payloads,
        private=private,
    )
    if not written.ok:
        assert written.error is not None
        return QdtResult.failure(written.error.code, written.error.message)

    return QdtResult.success(
        QdtDocument(
            manifest=updated_manifest,
            entries=doc.entries,
            payloads=dict(doc.payloads),
            read_only=False,
            read_only_reason="",
            source_path=dest,
        )
    )


def save_as_container(
    doc: QdtDocument,
    new_path: PathLike,
    *,
    private: bool = False,
    allow_overwrite_same_path: bool = False,
) -> QdtResult[QdtDocument]:
    """Save as a new file preserving doc_id and incrementing doc_rev (ORDER 54 rules 98, 112)."""
    dest = Path(new_path)
    if (
        not allow_overwrite_same_path
        and doc.source_path is not None
        and dest.resolve() == doc.source_path.resolve()
    ):
        return QdtResult.failure(
            QDT_BAD_MANIFEST,
            "save_as requires a new file path distinct from the original file",
        )
    updated_manifest = replace(
        doc.manifest,
        doc_rev=doc.manifest.doc_rev + 1,
        unknown_keys=(),
    )
    written = write_container(
        dest,
        updated_manifest,
        doc.entries,
        doc.payloads,
        private=private,
    )
    if not written.ok:
        assert written.error is not None
        return QdtResult.failure(written.error.code, written.error.message)
    return QdtResult.success(
        QdtDocument(
            manifest=updated_manifest,
            entries=doc.entries,
            payloads=dict(doc.payloads),
            read_only=False,
            read_only_reason="",
            source_path=dest,
        )
    )
