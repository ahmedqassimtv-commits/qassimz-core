"""qdt.json manifest model, version gate, and validation (ORDER 54 rules 87-89, 97-101)."""

from __future__ import annotations

import json
import re
import uuid
from dataclasses import dataclass
from datetime import datetime, timezone
from typing import Any, Dict, Optional, Tuple

from .entries import validate_entry_name
from .errors import (
    QDT_APP_TOO_OLD,
    QDT_BAD_MANIFEST,
    QDT_LIMIT_EXCEEDED,
    QDT_TOO_NEW,
    QdtResult,
)
from .limits import CURRENT_QDT_VERSION, MAX_ENTRIES, MAX_MANIFEST_BYTES

REQUIRED_V1_FIELDS = frozenset(
    {
        "qdt_version",
        "doc_type",
        "doc_id",
        "doc_rev",
        "app_min_version",
        "created_utc",
        "modified_utc",
        "created_by_app",
        "created_by_version",
        "entry_count",
        "primary_entry",
        "preview_entry",
        "flags",
        "signed",
    }
)

_DOC_TYPE_RE = re.compile(r"^[a-z0-9]+(\.[a-z0-9]+){2,5}$")
_SEMVER3_RE = re.compile(r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$")
_APP_VERSION_RE = re.compile(
    r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)"
    r"(?:-[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?"
    r"(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?\Z"
)
_ISO_UTC_RE = re.compile(r"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(\.\d{1,3})?Z$")


def is_valid_doc_type(doc_type: str) -> bool:
    return isinstance(doc_type, str) and len(doc_type) <= 96 and bool(_DOC_TYPE_RE.match(doc_type))


def parse_semver3(version: str) -> Optional[Tuple[int, int, int]]:
    if not isinstance(version, str):
        return None
    m = _SEMVER3_RE.match(version)
    if not m:
        return None
    return (int(m.group(1)), int(m.group(2)), int(m.group(3)))


def parse_app_version(version: str) -> Optional[Tuple[int, int, int]]:
    """Parse full SemVer (MAJOR.MINOR.PATCH[-prerelease][+build]) and return the numeric triple."""
    if not isinstance(version, str):
        return None
    m = _APP_VERSION_RE.match(version)
    if not m:
        return None
    return (int(m.group(1)), int(m.group(2)), int(m.group(3)))


def is_valid_iso_utc(value: str) -> bool:
    if not isinstance(value, str) or not _ISO_UTC_RE.match(value):
        return False
    try:
        normalized = value[:-1] + "+00:00"
        dt = datetime.fromisoformat(normalized)
        return dt.tzinfo == timezone.utc
    except ValueError:
        return False


def is_valid_uuid(value: str) -> bool:
    if not isinstance(value, str):
        return False
    try:
        parsed = uuid.UUID(value)
        return str(parsed) == value.lower()
    except ValueError:
        return False


def _contains_array(obj: Any) -> bool:
    if isinstance(obj, list):
        return True
    if isinstance(obj, dict):
        return any(_contains_array(v) for v in obj.values())
    return False


@dataclass(frozen=True)
class QdtManifest:
    qdt_version: int
    doc_type: str
    doc_id: str
    doc_rev: int
    app_min_version: str
    created_utc: str
    modified_utc: str
    created_by_app: str
    created_by_version: str
    entry_count: int
    primary_entry: str
    preview_entry: str
    flags: Dict[str, Any]
    signed: bool
    unknown_keys: Tuple[str, ...] = ()

    @property
    def has_unknown_keys(self) -> bool:
        return len(self.unknown_keys) > 0


def parse_manifest_json(
    raw: bytes,
    *,
    reader_version: int = CURRENT_QDT_VERSION,
    app_version: Optional[str] = None,
) -> QdtResult[QdtManifest]:
    """Parse and validate qdt.json. qdt_version is checked FIRST (ORDER 54 rule 97)."""
    if len(raw) > MAX_MANIFEST_BYTES:
        return QdtResult.failure(
            QDT_LIMIT_EXCEEDED,
            f"qdt.json exceeds maximum size of {MAX_MANIFEST_BYTES} bytes",
        )
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        return QdtResult.failure(QDT_BAD_MANIFEST, f"qdt.json is not valid UTF-8: {exc}")

    try:
        parsed = json.loads(text)
    except json.JSONDecodeError as exc:
        return QdtResult.failure(QDT_BAD_MANIFEST, f"qdt.json is malformed JSON: {exc.msg}")

    if not isinstance(parsed, dict):
        return QdtResult.failure(QDT_BAD_MANIFEST, "qdt.json root must be a flat JSON object")
    if _contains_array(parsed):
        return QdtResult.failure(
            QDT_BAD_MANIFEST, "qdt.json must not contain JSON arrays (ORDER 54 rule 87)"
        )

    # Rule 97: qdt_version is checked FIRST, before any other field is trusted.
    if "qdt_version" not in parsed:
        return QdtResult.failure(QDT_BAD_MANIFEST, "qdt.json is missing required field 'qdt_version'")
    qdt_version = parsed["qdt_version"]
    if not isinstance(qdt_version, int) or isinstance(qdt_version, bool) or qdt_version < 0:
        return QdtResult.failure(QDT_BAD_MANIFEST, "'qdt_version' must be a non-negative integer")
    if qdt_version > reader_version:
        return QdtResult.failure(
            QDT_TOO_NEW,
            f"container qdt_version {qdt_version} is newer than reader version {reader_version}",
        )
    if qdt_version < 1:
        return QdtResult.failure(
            QDT_BAD_MANIFEST,
            f"container qdt_version {qdt_version} is not a supported version (minimum 1)",
        )

    missing = sorted(REQUIRED_V1_FIELDS - set(parsed.keys()))
    if missing:
        return QdtResult.failure(
            QDT_BAD_MANIFEST, f"qdt.json is missing required fields: {', '.join(missing)}"
        )

    unknown_keys = tuple(sorted(set(parsed.keys()) - REQUIRED_V1_FIELDS))

    doc_type = parsed["doc_type"]
    if not is_valid_doc_type(doc_type):
        return QdtResult.failure(QDT_BAD_MANIFEST, f"invalid doc_type: {doc_type!r}")

    doc_id = parsed["doc_id"]
    if not is_valid_uuid(doc_id):
        return QdtResult.failure(QDT_BAD_MANIFEST, f"doc_id must be a valid UUID string: {doc_id!r}")

    doc_rev = parsed["doc_rev"]
    if not isinstance(doc_rev, int) or isinstance(doc_rev, bool) or doc_rev < 0:
        return QdtResult.failure(QDT_BAD_MANIFEST, "doc_rev must be a non-negative integer")

    app_min_version = parsed["app_min_version"]
    parsed_min = parse_semver3(app_min_version)
    if parsed_min is None:
        return QdtResult.failure(
            QDT_BAD_MANIFEST,
            f"app_min_version must be a three-part version string: {app_min_version!r}",
        )
    if app_version is not None:
        parsed_app = parse_app_version(app_version)
        if parsed_app is None:
            return QdtResult.failure(
                QDT_BAD_MANIFEST,
                f"running app_version must be a valid SemVer string: {app_version!r}",
            )
        if parsed_app < parsed_min:
            return QdtResult.failure(
                QDT_APP_TOO_OLD,
                f"document requires app version {app_min_version}, but running app is {app_version}",
            )

    created_utc = parsed["created_utc"]
    modified_utc = parsed["modified_utc"]
    if not is_valid_iso_utc(created_utc):
        return QdtResult.failure(QDT_BAD_MANIFEST, f"invalid created_utc: {created_utc!r}")
    if not is_valid_iso_utc(modified_utc):
        return QdtResult.failure(QDT_BAD_MANIFEST, f"invalid modified_utc: {modified_utc!r}")

    created_by_app = parsed["created_by_app"]
    created_by_version = parsed["created_by_version"]
    if not isinstance(created_by_app, str) or not created_by_app:
        return QdtResult.failure(QDT_BAD_MANIFEST, "created_by_app must be a non-empty string")
    if not isinstance(created_by_version, str) or not created_by_version:
        return QdtResult.failure(QDT_BAD_MANIFEST, "created_by_version must be a non-empty string")

    entry_count = parsed["entry_count"]
    if not isinstance(entry_count, int) or isinstance(entry_count, bool) or entry_count < 0:
        return QdtResult.failure(QDT_BAD_MANIFEST, "entry_count must be a non-negative integer")
    if entry_count > MAX_ENTRIES:
        return QdtResult.failure(
            QDT_LIMIT_EXCEEDED,
            f"manifest entry_count {entry_count} exceeds maximum of {MAX_ENTRIES}",
        )

    primary_entry = parsed["primary_entry"]
    primary_check = validate_entry_name(primary_entry)
    if not primary_check.ok:
        assert primary_check.error is not None
        return QdtResult.failure(primary_check.error.code, primary_check.error.message)

    preview_entry = parsed["preview_entry"]
    if not isinstance(preview_entry, str):
        return QdtResult.failure(QDT_BAD_MANIFEST, "preview_entry must be a string")
    if preview_entry:
        preview_check = validate_entry_name(preview_entry)
        if not preview_check.ok:
            assert preview_check.error is not None
            return QdtResult.failure(preview_check.error.code, preview_check.error.message)

    flags = parsed["flags"]
    if not isinstance(flags, dict):
        return QdtResult.failure(QDT_BAD_MANIFEST, "flags must be a JSON object")
    if qdt_version == 1 and flags != {}:
        return QdtResult.failure(QDT_BAD_MANIFEST, "flags must be an empty object in version 1")

    signed = parsed["signed"]
    if signed is not False:
        return QdtResult.failure(QDT_BAD_MANIFEST, "signed must be boolean false in version 1")

    return QdtResult.success(
        QdtManifest(
            qdt_version=qdt_version,
            doc_type=doc_type,
            doc_id=doc_id,
            doc_rev=doc_rev,
            app_min_version=app_min_version,
            created_utc=created_utc,
            modified_utc=modified_utc,
            created_by_app=created_by_app,
            created_by_version=created_by_version,
            entry_count=entry_count,
            primary_entry=primary_entry,
            preview_entry=preview_entry,
            flags=dict(flags),
            signed=signed,
            unknown_keys=unknown_keys,
        )
    )


def serialize_manifest_json(manifest: QdtManifest) -> QdtResult[bytes]:
    """Serialize a validated v1 manifest; refuses any invalid or non-v1 manifest."""
    if manifest.unknown_keys:
        return QdtResult.failure(
            QDT_BAD_MANIFEST, "writer refuses to emit unknown manifest keys in version 1"
        )
    if manifest.qdt_version != CURRENT_QDT_VERSION:
        return QdtResult.failure(
            QDT_BAD_MANIFEST,
            f"writer only emits qdt_version {CURRENT_QDT_VERSION}, got {manifest.qdt_version}",
        )
    payload: Dict[str, Any] = {
        "qdt_version": manifest.qdt_version,
        "doc_type": manifest.doc_type,
        "doc_id": manifest.doc_id,
        "doc_rev": manifest.doc_rev,
        "app_min_version": manifest.app_min_version,
        "created_utc": manifest.created_utc,
        "modified_utc": manifest.modified_utc,
        "created_by_app": manifest.created_by_app,
        "created_by_version": manifest.created_by_version,
        "entry_count": manifest.entry_count,
        "primary_entry": manifest.primary_entry,
        "preview_entry": manifest.preview_entry,
        "flags": manifest.flags,
        "signed": manifest.signed,
    }
    raw = json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    # Self-check through parser so writer can never emit an invalid manifest.
    check = parse_manifest_json(raw)
    if not check.ok:
        assert check.error is not None
        return QdtResult.failure(check.error.code, check.error.message)
    return QdtResult.success(raw)
