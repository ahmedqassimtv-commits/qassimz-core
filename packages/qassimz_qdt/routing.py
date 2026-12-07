"""Stage 2 PR 7 routing layer over real .Qdt containers (ORDER 54 rules 59-60).

Implements the same document_router contract as the Stage 1 C++ stub in
apps/qassimz-host/src/document_router.hpp, reading qdt_version and doc_type
from a validated .Qdt container and returning a route decision or a clear
plain-language refusal.

Note: the Hub binary lives outside this repository; the C++ stub in
apps/qassimz-host stays in place until the Hub exists, and the switch-over
there is recorded as owed.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Mapping, Optional

from .container import PathLike, open_container
from .errors import QDT_UNKNOWN_TYPE, QdtResult
from .limits import CURRENT_QDT_VERSION

DEFAULT_ROUTE_TABLE: Mapping[str, str] = {
    "qassimz.hub.workspace": "QASSIMZ.Host",
    "com.qassimz.document": "QASSIMZ.Host",
}


@dataclass(frozen=True)
class RouteDecision:
    qdt_version: int
    doc_type: str
    target_app: str
    read_only: bool = False
    read_only_reason: str = ""


def route_qdt(
    path: PathLike,
    *,
    route_table: Optional[Mapping[str, str]] = None,
    reader_version: int = CURRENT_QDT_VERSION,
    app_version: Optional[str] = None,
) -> QdtResult[RouteDecision]:
    opened = open_container(
        path, reader_version=reader_version, app_version=app_version
    )
    if not opened.ok:
        assert opened.error is not None
        return QdtResult.failure(opened.error.code, opened.error.message)
    assert opened.value is not None
    doc = opened.value
    table = DEFAULT_ROUTE_TABLE if route_table is None else route_table
    target = table.get(doc.manifest.doc_type)
    if not target:
        return QdtResult.failure(
            QDT_UNKNOWN_TYPE,
            f"document type '{doc.manifest.doc_type}' has no registered application",
        )
    return QdtResult.success(
        RouteDecision(
            qdt_version=doc.manifest.qdt_version,
            doc_type=doc.manifest.doc_type,
            target_app=target,
            read_only=doc.read_only,
            read_only_reason=doc.read_only_reason,
        )
    )
