"""The nine stable named error codes of ORDER 54 rule 105 and no others."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Generic, Optional, TypeVar

QDT_TOO_NEW = "qdt_too_new"
QDT_BAD_CONTAINER = "qdt_bad_container"
QDT_BAD_MANIFEST = "qdt_bad_manifest"
QDT_BAD_ENTRY_NAME = "qdt_bad_entry_name"
QDT_HASH_MISMATCH = "qdt_hash_mismatch"
QDT_LIMIT_EXCEEDED = "qdt_limit_exceeded"
QDT_MISSING_PRIMARY = "qdt_missing_primary"
QDT_UNKNOWN_TYPE = "qdt_unknown_type"
QDT_APP_TOO_OLD = "qdt_app_too_old"

ALL_ERROR_CODES = frozenset(
    {
        QDT_TOO_NEW,
        QDT_BAD_CONTAINER,
        QDT_BAD_MANIFEST,
        QDT_BAD_ENTRY_NAME,
        QDT_HASH_MISMATCH,
        QDT_LIMIT_EXCEEDED,
        QDT_MISSING_PRIMARY,
        QDT_UNKNOWN_TYPE,
        QDT_APP_TOO_OLD,
    }
)


@dataclass(frozen=True)
class QdtError:
    code: str
    message: str

    def __post_init__(self) -> None:
        if self.code not in ALL_ERROR_CODES:
            raise ValueError(f"Unknown QDT error code: {self.code!r}")
        if not self.message:
            raise ValueError("QdtError message must be non-empty")


T = TypeVar("T")


@dataclass(frozen=True)
class QdtResult(Generic[T]):
    value: Optional[T] = None
    error: Optional[QdtError] = None

    @property
    def ok(self) -> bool:
        return self.error is None

    @classmethod
    def success(cls, value: T) -> QdtResult[T]:
        return cls(value=value, error=None)

    @classmethod
    def failure(cls, code: str, message: str) -> QdtResult[T]:
        return cls(value=None, error=QdtError(code=code, message=message))
