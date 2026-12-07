"""Container read/write, writer-refuses-invalid-file (PR 5 gate), and Rules 119-121 tests (PR 6 gate)."""

from __future__ import annotations

import contextlib
import hashlib
import io
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path

from packages.qassimz_qdt.container import (
    open_container,
    save_as_container,
    save_container,
    write_container,
)
from packages.qassimz_qdt.entries import QdtEntry
from packages.qassimz_qdt.errors import (
    QDT_APP_TOO_OLD,
    QDT_BAD_CONTAINER,
    QDT_BAD_ENTRY_NAME,
    QDT_BAD_MANIFEST,
    QDT_HASH_MISMATCH,
    QDT_MISSING_PRIMARY,
)
from packages.qassimz_qdt.manifest import QdtManifest
from packages.qassimz_qdt.verify import (
    format_verify_report,
    main as verify_main,
    verify_container,
)


def make_valid_doc_parts():
    payload = b"hello qassimz v1\n"
    entry = QdtEntry(
        name="content/main.txt",
        role="primary",
        media_type="text/plain",
        sha256=hashlib.sha256(payload).hexdigest(),
        byte_size=len(payload),
    )
    manifest = QdtManifest(
        qdt_version=1,
        doc_type="qassimz.hub.workspace",
        doc_id="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
        doc_rev=1,
        app_min_version="0.3.0",
        created_utc="2026-12-07T12:00:00Z",
        modified_utc="2026-12-07T12:00:00Z",
        created_by_app="QASSIMZ.Host",
        created_by_version="0.3.0",
        entry_count=1,
        primary_entry="content/main.txt",
        preview_entry="",
        flags={},
        signed=False,
    )
    return manifest, (entry,), {"content/main.txt": payload}


class TestWriterCannotEmitInvalidFile(unittest.TestCase):
    """ORDER 54 rule 108 / PR 5 gate: writer refuses every invalid manifest or entry table."""

    def test_writer_refuses_invalid_inputs_without_creating_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            manifest, entries, payloads = make_valid_doc_parts()

            cases = [
                ("bad_version", replace(manifest, qdt_version=2), entries, payloads, QDT_BAD_MANIFEST),
                ("bad_doc_type", replace(manifest, doc_type="NotValid"), entries, payloads, QDT_BAD_MANIFEST),
                ("bad_signed", replace(manifest, signed=True), entries, payloads, QDT_BAD_MANIFEST),
                ("bad_flags", replace(manifest, flags={"k": 1}), entries, payloads, QDT_BAD_MANIFEST),
                ("count_mismatch", replace(manifest, entry_count=2), entries, payloads, QDT_BAD_MANIFEST),
                ("missing_primary", replace(manifest, primary_entry="content/nope.txt"), entries, payloads, QDT_MISSING_PRIMARY),
                ("empty_entries", replace(manifest, entry_count=0), (), {}, QDT_MISSING_PRIMARY),
                ("bad_entry_name", replace(manifest, primary_entry="../bad.txt"), (replace(entries[0], name="../bad.txt"),), {"../bad.txt": payloads["content/main.txt"]}, QDT_BAD_ENTRY_NAME),
                ("hash_mismatch", manifest, (replace(entries[0], sha256="0" * 64),), payloads, QDT_HASH_MISMATCH),
                ("size_mismatch", manifest, (replace(entries[0], byte_size=999),), payloads, QDT_HASH_MISMATCH),
                ("unknown_key", replace(manifest, unknown_keys=("x",)), entries, payloads, QDT_BAD_MANIFEST),
            ]

            for label, m, ents, pays, expected_code in cases:
                target = base / f"{label}.qdt"
                res = write_container(target, m, ents, pays)
                self.assertFalse(res.ok, f"writer unexpectedly accepted case {label}")
                assert res.error is not None
                self.assertEqual(res.error.code, expected_code, label)
                self.assertFalse(target.exists(), f"writer left partial file on disk for {label}")

    def test_private_document_refuses_preview(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest, entries, payloads = make_valid_doc_parts()
            preview = b"\x89PNG\r\n\x1a\n"
            prev_entry = QdtEntry(
                name="preview.png",
                role="preview",
                media_type="image/png",
                sha256=hashlib.sha256(preview).hexdigest(),
                byte_size=len(preview),
            )
            m_prev = replace(manifest, entry_count=2, preview_entry="preview.png")
            target = Path(tmp) / "private.qdt"
            res = write_container(
                target,
                m_prev,
                (entries[0], prev_entry),
                {**payloads, "preview.png": preview},
                private=True,
            )
            self.assertFalse(res.ok)
            self.assertFalse(target.exists())


class TestSaveAtomicityVerifyAndRules119To121(unittest.TestCase):
    def test_rule_119_deliberately_corrupted_container_leaves_original_untouched(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "doc.qdt"
            manifest, entries, payloads = make_valid_doc_parts()
            self.assertTrue(write_container(target, manifest, entries, payloads).ok)

            # Corrupt a byte inside the payload in place.
            corrupted = bytearray(target.read_bytes())
            idx = corrupted.find(b"hello qassimz v1")
            self.assertGreaterEqual(idx, 0)
            corrupted[idx] ^= 0xFF
            target.write_bytes(bytes(corrupted))
            before_bytes = target.read_bytes()

            opened = open_container(target)
            self.assertFalse(opened.ok)
            self.assertIsNone(opened.value)
            assert opened.error is not None
            self.assertIn(opened.error.code, (QDT_BAD_CONTAINER, QDT_HASH_MISMATCH))
            self.assertEqual(target.read_bytes(), before_bytes)

    def test_rule_121_unknown_field_marks_read_only_and_refuses_in_place_overwrite(self):
        corpus_unknown = Path(__file__).parent / "corpus" / "05_unknown_manifest_key.qdt"
        with tempfile.TemporaryDirectory() as tmp:
            copy_path = Path(tmp) / "unknown_field.qdt"
            copy_path.write_bytes(corpus_unknown.read_bytes())
            original_bytes = copy_path.read_bytes()

            opened = open_container(copy_path)
            self.assertTrue(opened.ok, opened.error)
            assert opened.value is not None
            doc = opened.value
            self.assertTrue(doc.read_only)

            # In-place save MUST be refused and original file untouched.
            in_place = save_container(doc)
            self.assertFalse(in_place.ok)
            self.assertEqual(copy_path.read_bytes(), original_bytes)

            # Save-as to a new path succeeds, preserves doc_id, increments doc_rev.
            new_path = Path(tmp) / "saved_copy.qdt"
            saved_as = save_as_container(doc, new_path)
            self.assertTrue(saved_as.ok, saved_as.error)
            assert saved_as.value is not None
            self.assertEqual(saved_as.value.manifest.doc_id, doc.manifest.doc_id)
            self.assertEqual(saved_as.value.manifest.doc_rev, doc.manifest.doc_rev + 1)
            self.assertFalse(saved_as.value.read_only)

    def test_atomic_save_preserves_doc_id_and_increments_rev(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "work.qdt"
            manifest, entries, payloads = make_valid_doc_parts()
            self.assertTrue(write_container(target, manifest, entries, payloads).ok)

            opened = open_container(target)
            self.assertTrue(opened.ok)
            assert opened.value is not None
            saved = save_container(opened.value)
            self.assertTrue(saved.ok, saved.error)
            assert saved.value is not None
            self.assertEqual(saved.value.manifest.doc_id, manifest.doc_id)
            self.assertEqual(saved.value.manifest.doc_rev, 2)

            # No leftover temp files beside target.
            leftovers = [p.name for p in Path(tmp).iterdir() if p.name.startswith(".qdt-tmp-")]
            self.assertEqual(leftovers, [])

    def test_verify_command_output_never_contains_word_trusted(self):
        corpus_valid = Path(__file__).parent / "corpus" / "01_valid_minimal.qdt"
        report = verify_container(corpus_valid)
        self.assertTrue(report.intact_and_readable)
        self.assertEqual(report.version_gate, "not_evaluated")
        self.assertFalse(report.read_only)
        text = format_verify_report(report)
        self.assertIn("doc_type: qassimz.hub.workspace", text)
        self.assertIn("doc_id: 11111111-2222-4333-8444-555555555555", text)
        self.assertIn("revision: 1", text)
        self.assertIn("owning_app: QASSIMZ.Host", text)
        self.assertIn("version_gate: not_evaluated", text)
        self.assertIn("read_only: false", text)
        self.assertNotIn("version_gate: ok", text)
        self.assertNotIn("trusted", text.lower())

    def test_verify_cli_refuses_when_app_min_version_exceeds_app_version(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "needs_newer.qdt"
            manifest, entries, payloads = make_valid_doc_parts()
            manifest_newer = replace(manifest, app_min_version="2.0.0")
            self.assertTrue(write_container(target, manifest_newer, entries, payloads).ok)

            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = verify_main([str(target), "--app-version", "1.9.9"])
            out = buf.getvalue()
            self.assertEqual(rc, 1)
            self.assertIn(f"error_code: {QDT_APP_TOO_OLD}", out)
            self.assertIn(f"version_gate: refused:{QDT_APP_TOO_OLD}", out)
            self.assertNotIn("trusted", out.lower())

    def test_verify_cli_passes_when_app_version_meets_or_exceeds_min(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "doc.qdt"
            manifest, entries, payloads = make_valid_doc_parts()
            self.assertTrue(write_container(target, manifest, entries, payloads).ok)

            for app_ver in ("0.3.0", "0.3.0-rc.1", "1.0.0+build.1"):
                buf = io.StringIO()
                with contextlib.redirect_stdout(buf):
                    rc = verify_main([str(target), "--app-version", app_ver])
                out = buf.getvalue()
                self.assertEqual(rc, 0, f"{app_ver}: {out}")
                self.assertIn("version_gate: passed", out)
                self.assertIn("read_only: false", out)
                self.assertNotIn("version_gate: ok", out)

                opened = open_container(target, app_version=app_ver)
                self.assertTrue(opened.ok, opened.error)
                assert opened.value is not None
                self.assertEqual(opened.value.version_gate, "passed")

    def test_verify_cli_and_api_report_not_evaluated_without_app_version(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "high_min.qdt"
            manifest, entries, payloads = make_valid_doc_parts()
            # Even when app_min_version > package __version__ ("1.0.0"), omitting
            # --app-version must NOT substitute __version__ and must report not_evaluated.
            manifest_high = replace(manifest, app_min_version="9.9.9")
            self.assertTrue(write_container(target, manifest_high, entries, payloads).ok)

            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = verify_main([str(target)])
            out = buf.getvalue()
            self.assertEqual(rc, 0, out)
            self.assertIn("version_gate: not_evaluated", out)
            self.assertNotIn("version_gate: ok", out)
            self.assertNotIn("version_gate: passed", out)

            opened = open_container(target)
            self.assertTrue(opened.ok, opened.error)
            assert opened.value is not None
            self.assertEqual(opened.value.version_gate, "not_evaluated")

    def test_verify_unknown_key_reports_read_only_separately_without_polluting_version_gate(self):
        corpus_unknown = Path(__file__).parent / "corpus" / "05_unknown_manifest_key.qdt"

        # With explicit --app-version: version_gate is strictly "passed", read_only is separate.
        buf_with_ver = io.StringIO()
        with contextlib.redirect_stdout(buf_with_ver):
            rc = verify_main([str(corpus_unknown), "--app-version", "0.3.0"])
        out_with_ver = buf_with_ver.getvalue()
        self.assertEqual(rc, 0, out_with_ver)
        lines_with_ver = out_with_ver.splitlines()
        self.assertIn("version_gate: passed", lines_with_ver)
        self.assertTrue(
            any(line.startswith("read_only: true (") and "unknown manifest keys" in line for line in lines_with_ver),
            out_with_ver,
        )

        # Without --app-version: version_gate is strictly "not_evaluated", read_only is separate.
        report_no_ver = verify_container(corpus_unknown)
        self.assertTrue(report_no_ver.intact_and_readable)
        self.assertEqual(report_no_ver.version_gate, "not_evaluated")
        self.assertTrue(report_no_ver.read_only)
        self.assertIn("unknown manifest keys", report_no_ver.read_only_reason)
        lines_no_ver = format_verify_report(report_no_ver).splitlines()
        self.assertIn("version_gate: not_evaluated", lines_no_ver)
        self.assertTrue(
            any(line.startswith("read_only: true (") and "unknown manifest keys" in line for line in lines_no_ver),
            lines_no_ver,
        )


if __name__ == "__main__":
    unittest.main()
