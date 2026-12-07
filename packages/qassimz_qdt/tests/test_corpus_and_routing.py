"""Golden corpus tests through reader, verify, and Stage 2 PR 7 routing layer."""

from __future__ import annotations

import unittest
from pathlib import Path

from packages.qassimz_qdt.container import open_container
from packages.qassimz_qdt.errors import (
    QDT_BAD_CONTAINER,
    QDT_BAD_ENTRY_NAME,
    QDT_BAD_MANIFEST,
    QDT_HASH_MISMATCH,
    QDT_LIMIT_EXCEEDED,
    QDT_MISSING_PRIMARY,
    QDT_TOO_NEW,
    QDT_UNKNOWN_TYPE,
)
from packages.qassimz_qdt.routing import route_qdt
from packages.qassimz_qdt.verify import format_verify_report, verify_container

CORPUS_DIR = Path(__file__).parent / "corpus"


class TestGoldenCorpusAndRouting(unittest.TestCase):
    def test_corpus_has_at_least_twelve_files_and_readme(self):
        files = sorted(CORPUS_DIR.glob("*.qdt"))
        self.assertGreaterEqual(len(files), 12)
        readme = (CORPUS_DIR / "README.md").read_text(encoding="utf-8")
        for f in files:
            self.assertIn(f.name, readme, f"corpus README missing {f.name}")

    def test_valid_corpus_files_open_verify_and_route(self):
        for name in ("01_valid_minimal.qdt", "02_valid_with_preview.qdt"):
            path = CORPUS_DIR / name
            opened = open_container(path)
            self.assertTrue(opened.ok, f"{name}: {opened.error}")
            assert opened.value is not None
            self.assertFalse(opened.value.read_only, name)

            rep = verify_container(path)
            self.assertTrue(rep.intact_and_readable, name)
            self.assertNotIn("trusted", format_verify_report(rep).lower())

            routed = route_qdt(path)
            self.assertTrue(routed.ok, f"{name}: {routed.error}")
            assert routed.value is not None
            self.assertEqual(routed.value.qdt_version, 1)
            self.assertEqual(routed.value.doc_type, "qassimz.hub.workspace")
            self.assertEqual(routed.value.target_app, "QASSIMZ.Host")
            self.assertFalse(routed.value.read_only)

    def test_read_only_corpus_files_open_and_route_read_only(self):
        for name in ("05_unknown_manifest_key.qdt", "06_unknown_entry_role.qdt"):
            path = CORPUS_DIR / name
            opened = open_container(path)
            self.assertTrue(opened.ok, f"{name}: {opened.error}")
            assert opened.value is not None
            self.assertTrue(opened.value.read_only, name)

            routed = route_qdt(path)
            self.assertTrue(routed.ok, f"{name}: {routed.error}")
            assert routed.value is not None
            self.assertTrue(routed.value.read_only, name)

    def test_refused_corpus_files_match_exact_error_codes_and_plain_messages(self):
        expected = {
            "03_newer_qdt_version.qdt": (QDT_TOO_NEW, ("99", "1")),
            "04_older_qdt_version.qdt": (QDT_BAD_MANIFEST, ("0",)),
            "07_bad_entry_traversal.qdt": (QDT_BAD_ENTRY_NAME, ("..",)),
            "08_bad_entry_reserved_device.qdt": (QDT_BAD_ENTRY_NAME, ("CON",)),
            "09_hash_mismatch.qdt": (QDT_HASH_MISMATCH, ("SHA-256",)),
            "10_oversized_entry_count.qdt": (QDT_LIMIT_EXCEEDED, ("512",)),
            "11_missing_manifest.qdt": (QDT_BAD_MANIFEST, ("qdt.json",)),
            "12_missing_primary_entry.qdt": (QDT_MISSING_PRIMARY, ("primary_entry",)),
            "13_truncated_archive.qdt": (QDT_BAD_CONTAINER, ("ZIP",)),
            "14_wrong_eocd_comment.qdt": (QDT_BAD_CONTAINER, ("QDT/1",)),
        }
        for name, (code, substrings) in expected.items():
            path = CORPUS_DIR / name
            routed = route_qdt(path)
            self.assertFalse(routed.ok, f"{name} should have been refused")
            assert routed.error is not None
            self.assertEqual(routed.error.code, code, f"{name}: got {routed.error}")
            for sub in substrings:
                self.assertIn(
                    sub,
                    routed.error.message,
                    f"{name}: expected {sub!r} in {routed.error.message!r}",
                )

    def test_routing_refuses_unknown_doc_type(self):
        path = CORPUS_DIR / "01_valid_minimal.qdt"
        routed = route_qdt(path, route_table={})
        self.assertFalse(routed.ok)
        assert routed.error is not None
        self.assertEqual(routed.error.code, QDT_UNKNOWN_TYPE)
        self.assertIn("qassimz.hub.workspace", routed.error.message)


if __name__ == "__main__":
    unittest.main()
