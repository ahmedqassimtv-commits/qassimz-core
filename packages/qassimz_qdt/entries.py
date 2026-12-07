"""Entry table (entries.tsv) model and entry-name validator (ORDER 54 rules 90, 92, 98, 104)."""

from __future__ import annotations

import re
from dataclasses import dataclass
from typing import Iterable, List, Tuple

from .errors import (
    QDT_BAD_CONTAINER,
    QDT_BAD_ENTRY_NAME,
    QDT_BAD_MANIFEST,
    QDT_LIMIT_EXCEEDED,
    QdtError,
    QdtResult,
)
from .limits import MAX_ENTRIES, MAX_ENTRIES_TSV_BYTES, MAX_ENTRY_BYTES, MAX_ENTRY_NAME_BYTES

HEADER_LINE = "name\trole\tmedia_type\tsha256\tbyte_size"
KNOWN_ROLES = frozenset({"primary", "payload", "preview", "sidecar"})
_SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
_RESERVED_WINDOWS_NAMES = frozenset(
    {
        "CON",
        "PRN",
        "AUX",
        "NUL",
        *(f"COM{i}" for i in range(10)),
        *(f"LPT{i}" for i in range(10)),
    }
)


def validate_entry_name(name: str) -> QdtResult[str]:
    """Enforce ORDER 54 rule 92 independently on read and write."""
    if not isinstance(name, str) or not name:
        return QdtResult.failure(QDT_BAD_ENTRY_NAME, "entry name must be a non-empty string")
    encoded = name.encode("utf-8")
    if len(encoded) > MAX_ENTRY_NAME_BYTES:
        return QdtResult.failure(
            QDT_LIMIT_EXCEEDED,
            f"entry name exceeds {MAX_ENTRY_NAME_BYTES} bytes ({len(encoded)} bytes)",
        )
    if name.startswith("/") or name.endswith("/"):
        return QdtResult.failure(
            QDT_BAD_ENTRY_NAME, f"entry name must be relative without leading/trailing slash: {name!r}"
        )
    if "\\" in name:
        return QdtResult.failure(
            QDT_BAD_ENTRY_NAME, f"entry name must use forward slashes only: {name!r}"
        )
    if ":" in name:
        return QdtResult.failure(
            QDT_BAD_ENTRY_NAME, f"entry name must not contain a drive letter or colon: {name!r}"
        )
    for ch in name:
        code = ord(ch)
        if code < 0x20 or code == 0x7F:
            return QdtResult.failure(
                QDT_BAD_ENTRY_NAME, f"entry name contains a control character: {name!r}"
            )
    segments = name.split("/")
    for seg in segments:
        if not seg or seg == "." or seg == "..":
            return QdtResult.failure(
                QDT_BAD_ENTRY_NAME, f"entry name contains an illegal path segment: {name!r}"
            )
        stem = seg.split(".", 1)[0].upper()
        if stem in _RESERVED_WINDOWS_NAMES:
            return QdtResult.failure(
                QDT_BAD_ENTRY_NAME, f"entry name uses a reserved Windows device name: {name!r}"
            )
    return QdtResult.success(name)


@dataclass(frozen=True)
class QdtEntry:
    name: str
    role: str
    media_type: str
    sha256: str
    byte_size: int


@dataclass(frozen=True)
class EntryTable:
    entries: Tuple[QdtEntry, ...]
    has_unknown_role: bool = False


def validate_entry_for_write(entry: QdtEntry) -> QdtResult[QdtEntry]:
    name_res = validate_entry_name(entry.name)
    if not name_res.ok:
        assert name_res.error is not None
        return QdtResult.failure(name_res.error.code, name_res.error.message)
    if entry.role not in KNOWN_ROLES:
        return QdtResult.failure(
            QDT_BAD_MANIFEST, f"unsupported entry role for writer: {entry.role!r}"
        )
    if not entry.media_type or "\t" in entry.media_type or "\n" in entry.media_type or "\r" in entry.media_type:
        return QdtResult.failure(QDT_BAD_MANIFEST, f"invalid media_type: {entry.media_type!r}")
    if not _SHA256_RE.match(entry.sha256):
        return QdtResult.failure(
            QDT_BAD_MANIFEST, f"entry sha256 must be 64 lowercase hex characters: {entry.sha256!r}"
        )
    if not isinstance(entry.byte_size, int) or isinstance(entry.byte_size, bool) or entry.byte_size < 0:
        return QdtResult.failure(QDT_BAD_MANIFEST, "entry byte_size must be a non-negative integer")
    if entry.byte_size > MAX_ENTRY_BYTES:
        return QdtResult.failure(
            QDT_LIMIT_EXCEEDED,
            f"entry {entry.name!r} exceeds maximum entry size of {MAX_ENTRY_BYTES} bytes",
        )
    return QdtResult.success(entry)


def parse_entries_tsv(raw: bytes) -> QdtResult[EntryTable]:
    """Parse entries.tsv per ORDER 54 rules 90, 92, 98, 104."""
    if len(raw) > MAX_ENTRIES_TSV_BYTES:
        return QdtResult.failure(
            QDT_LIMIT_EXCEEDED,
            f"entries.tsv exceeds maximum size of {MAX_ENTRIES_TSV_BYTES} bytes",
        )
    if raw.startswith(b"\xef\xbb\xbf"):
        return QdtResult.failure(QDT_BAD_MANIFEST, "entries.tsv must not carry a UTF-8 BOM")
    if b"\r" in raw:
        return QdtResult.failure(QDT_BAD_MANIFEST, "entries.tsv must use LF line endings only")
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        return QdtResult.failure(QDT_BAD_MANIFEST, f"entries.tsv is not valid UTF-8: {exc}")
    if not text.endswith("\n"):
        return QdtResult.failure(QDT_BAD_MANIFEST, "entries.tsv must end with LF")

    lines = text.split("\n")[:-1]
    if not lines or lines[0] != HEADER_LINE:
        return QdtResult.failure(
            QDT_BAD_MANIFEST, f"entries.tsv header must be exactly {HEADER_LINE!r}"
        )

    data_lines = lines[1:]
    if len(data_lines) > MAX_ENTRIES:
        return QdtResult.failure(
            QDT_LIMIT_EXCEEDED,
            f"entries.tsv has {len(data_lines)} entries, exceeding limit of {MAX_ENTRIES}",
        )

    entries: List[QdtEntry] = []
    seen_names = set()
    has_unknown_role = False

    for idx, line in enumerate(data_lines, start=2):
        fields = line.split("\t")
        if len(fields) != 5:
            return QdtResult.failure(
                QDT_BAD_MANIFEST, f"entries.tsv line {idx} must have exactly 5 TAB-separated fields"
            )
        name, role, media_type, sha256, size_text = fields
        name_res = validate_entry_name(name)
        if not name_res.ok:
            assert name_res.error is not None
            return QdtResult.failure(name_res.error.code, name_res.error.message)
        if name in seen_names:
            return QdtResult.failure(QDT_BAD_MANIFEST, f"duplicate entry name in entries.tsv: {name!r}")
        seen_names.add(name)
        if not role:
            return QdtResult.failure(QDT_BAD_MANIFEST, f"entries.tsv line {idx} has empty role")
        if role not in KNOWN_ROLES:
            has_unknown_role = True
        if not media_type:
            return QdtResult.failure(QDT_BAD_MANIFEST, f"entries.tsv line {idx} has empty media_type")
        if not _SHA256_RE.match(sha256):
            return QdtResult.failure(
                QDT_BAD_MANIFEST, f"entries.tsv line {idx} has invalid sha256: {sha256!r}"
            )
        if not (size_text.isascii() and size_text.isdigit()):
            return QdtResult.failure(
                QDT_BAD_MANIFEST, f"entries.tsv line {idx} has non-decimal byte_size: {size_text!r}"
            )
        byte_size = int(size_text)
        if byte_size > MAX_ENTRY_BYTES:
            return QdtResult.failure(
                QDT_LIMIT_EXCEEDED,
                f"entries.tsv line {idx} byte_size exceeds limit of {MAX_ENTRY_BYTES}",
            )
        entries.append(
            QdtEntry(
                name=name,
                role=role,
                media_type=media_type,
                sha256=sha256,
                byte_size=byte_size,
            )
        )

    return QdtResult.success(EntryTable(entries=tuple(entries), has_unknown_role=has_unknown_role))


def serialize_entries_tsv(entries: Iterable[QdtEntry]) -> QdtResult[bytes]:
    entry_list = list(entries)
    if len(entry_list) > MAX_ENTRIES:
        return QdtResult.failure(
            QDT_LIMIT_EXCEEDED,
            f"entry count {len(entry_list)} exceeds maximum of {MAX_ENTRIES}",
        )
    lines = [HEADER_LINE]
    seen = set()
    for entry in entry_list:
        checked = validate_entry_for_write(entry)
        if not checked.ok:
            assert checked.error is not None
            return QdtResult.failure(checked.error.code, checked.error.message)
        if entry.name in seen:
            return QdtResult.failure(
                QDT_BAD_CONTAINER, f"duplicate entry name cannot be written: {entry.name!r}"
            )
        seen.add(entry.name)
        lines.append(
            f"{entry.name}\t{entry.role}\t{entry.media_type}\t{entry.sha256}\t{entry.byte_size}"
        )
    encoded = ("\n".join(lines) + "\n").encode("utf-8")
    if len(encoded) > MAX_ENTRIES_TSV_BYTES:
        return QdtResult.failure(
            QDT_LIMIT_EXCEEDED,
            f"serialized entries.tsv exceeds {MAX_ENTRIES_TSV_BYTES} bytes",
        )
    return QdtResult.success(encoded)
