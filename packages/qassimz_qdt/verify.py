"""Verify command for .Qdt v1 containers (ORDER 54 rule 110).

Answers one question: is this file intact and readable by this app?
Prints doc_type, doc_id, revision, owning app, and version-gate result.
Never prints the word "trusted".
"""

from __future__ import annotations

import sys
from dataclasses import dataclass
from typing import Optional

from .container import PathLike, open_container
from .limits import CURRENT_QDT_VERSION


@dataclass(frozen=True)
class VerifyReport:
    intact_and_readable: bool
    doc_type: str
    doc_id: str
    revision: Optional[int]
    owning_app: str
    version_gate: str
    read_only: bool = False
    error_code: str = ""
    error_message: str = ""


def verify_container(
    path: PathLike,
    *,
    reader_version: int = CURRENT_QDT_VERSION,
    app_version: Optional[str] = None,
) -> VerifyReport:
    res = open_container(
        path, reader_version=reader_version, app_version=app_version
    )
    if not res.ok:
        assert res.error is not None
        return VerifyReport(
            intact_and_readable=False,
            doc_type="",
            doc_id="",
            revision=None,
            owning_app="",
            version_gate=f"refused ({res.error.code})",
            read_only=False,
            error_code=res.error.code,
            error_message=res.error.message,
        )
    assert res.value is not None
    doc = res.value
    gate = (
        f"ok (read-only: {doc.read_only_reason})"
        if doc.read_only
        else "ok"
    )
    return VerifyReport(
        intact_and_readable=True,
        doc_type=doc.manifest.doc_type,
        doc_id=doc.manifest.doc_id,
        revision=doc.manifest.doc_rev,
        owning_app=doc.manifest.created_by_app,
        version_gate=gate,
        read_only=doc.read_only,
    )


def format_verify_report(report: VerifyReport) -> str:
    if not report.intact_and_readable:
        return (
            f"status: invalid\n"
            f"error_code: {report.error_code}\n"
            f"message: {report.error_message}\n"
            f"version_gate: {report.version_gate}"
        )
    return (
        f"status: intact_and_readable\n"
        f"doc_type: {report.doc_type}\n"
        f"doc_id: {report.doc_id}\n"
        f"revision: {report.revision}\n"
        f"owning_app: {report.owning_app}\n"
        f"version_gate: {report.version_gate}"
    )


def main(argv: Optional[list[str]] = None) -> int:
    args = sys.argv[1:] if argv is None else argv
    if len(args) != 1:
        print("usage: python -m packages.qassimz_qdt.verify <path.qdt>", file=sys.stderr)
        return 2
    report = verify_container(args[0])
    print(format_verify_report(report))
    return 0 if report.intact_and_readable else 1


if __name__ == "__main__":
    raise SystemExit(main())
