"""qassimz_qdt: shared standard-library-only .Qdt v1 container package (ORDER 54 Stage 2)."""

from .container import (
    QdtDocument,
    open_container,
    save_as_container,
    save_container,
    write_container,
)
from .entries import EntryTable, QdtEntry, parse_entries_tsv, serialize_entries_tsv, validate_entry_name
from .errors import (
    QDT_APP_TOO_OLD,
    QDT_BAD_CONTAINER,
    QDT_BAD_ENTRY_NAME,
    QDT_BAD_MANIFEST,
    QDT_HASH_MISMATCH,
    QDT_LIMIT_EXCEEDED,
    QDT_MISSING_PRIMARY,
    QDT_TOO_NEW,
    QDT_UNKNOWN_TYPE,
    QdtError,
    QdtResult,
)
from .limits import (
    CURRENT_QDT_VERSION,
    EOCD_COMMENT,
    MAX_ENTRIES,
    MAX_ENTRIES_TSV_BYTES,
    MAX_ENTRY_BYTES,
    MAX_ENTRY_NAME_BYTES,
    MAX_MANIFEST_BYTES,
    MAX_TOTAL_UNCOMPRESSED_BYTES,
)
from .manifest import QdtManifest, parse_manifest_json, serialize_manifest_json
from .routing import RouteDecision, route_qdt
from .verify import VerifyReport, format_verify_report, verify_container

__version__ = "1.0.0"

__all__ = [
    "__version__",
    "CURRENT_QDT_VERSION",
    "EOCD_COMMENT",
    "MAX_ENTRIES",
    "MAX_ENTRIES_TSV_BYTES",
    "MAX_ENTRY_BYTES",
    "MAX_ENTRY_NAME_BYTES",
    "MAX_MANIFEST_BYTES",
    "MAX_TOTAL_UNCOMPRESSED_BYTES",
    "QDT_APP_TOO_OLD",
    "QDT_BAD_CONTAINER",
    "QDT_BAD_ENTRY_NAME",
    "QDT_BAD_MANIFEST",
    "QDT_HASH_MISMATCH",
    "QDT_LIMIT_EXCEEDED",
    "QDT_MISSING_PRIMARY",
    "QDT_TOO_NEW",
    "QDT_UNKNOWN_TYPE",
    "QdtError",
    "QdtResult",
    "QdtManifest",
    "parse_manifest_json",
    "serialize_manifest_json",
    "QdtEntry",
    "EntryTable",
    "validate_entry_name",
    "parse_entries_tsv",
    "serialize_entries_tsv",
    "QdtDocument",
    "open_container",
    "write_container",
    "save_container",
    "save_as_container",
    "VerifyReport",
    "verify_container",
    "format_verify_report",
    "RouteDecision",
    "route_qdt",
]
