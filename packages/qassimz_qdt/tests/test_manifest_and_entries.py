"""Unit tests for manifest.py, entries.py, limits.py, and errors.py."""

from __future__ import annotations

import hashlib
import json
import unittest

from packages.qassimz_qdt.entries import (
    QdtEntry,
    parse_entries_tsv,
    serialize_entries_tsv,
    validate_entry_name,
)
from packages.qassimz_qdt.errors import (
    ALL_ERROR_CODES,
    QDT_APP_TOO_OLD,
    QDT_BAD_ENTRY_NAME,
    QDT_BAD_MANIFEST,
    QDT_LIMIT_EXCEEDED,
    QDT_TOO_NEW,
)
from packages.qassimz_qdt.limits import MAX_ENTRY_NAME_BYTES
from packages.qassimz_qdt.manifest import (
    QdtManifest,
    parse_manifest_json,
    serialize_manifest_json,
)


def make_valid_manifest_dict(**overrides):
    data = {
        "qdt_version": 1,
        "doc_type": "qassimz.hub.workspace",
        "doc_id": "11111111-2222-4333-8444-555555555555",
        "doc_rev": 1,
        "app_min_version": "0.3.0",
        "created_utc": "2026-12-07T12:00:00Z",
        "modified_utc": "2026-12-07T12:00:00Z",
        "created_by_app": "QASSIMZ.Host",
        "created_by_version": "0.3.0",
        "entry_count": 1,
        "primary_entry": "content/main.txt",
        "preview_entry": "",
        "flags": {},
        "signed": False,
    }
    data.update(overrides)
    return data


class TestErrorsAndManifest(unittest.TestCase):
    def test_exactly_nine_error_codes(self):
        self.assertEqual(len(ALL_ERROR_CODES), 9)

    def test_valid_manifest_round_trip(self):
        raw = json.dumps(make_valid_manifest_dict()).encode("utf-8")
        res = parse_manifest_json(raw, app_version="0.3.0")
        self.assertTrue(res.ok, res.error)
        assert res.value is not None
        self.assertFalse(res.value.has_unknown_keys)
        ser = serialize_manifest_json(res.value)
        self.assertTrue(ser.ok, ser.error)

    def test_rejects_arrays_in_manifest(self):
        raw = json.dumps(make_valid_manifest_dict(extra=[1, 2])).encode("utf-8")
        res = parse_manifest_json(raw)
        self.assertFalse(res.ok)
        assert res.error is not None
        self.assertEqual(res.error.code, QDT_BAD_MANIFEST)

    def test_version_gate_checked_first_before_other_fields(self):
        # Missing all other fields, but qdt_version is newer -> must return qdt_too_new naming both versions.
        raw = json.dumps({"qdt_version": 7}).encode("utf-8")
        res = parse_manifest_json(raw, reader_version=1)
        self.assertFalse(res.ok)
        assert res.error is not None
        self.assertEqual(res.error.code, QDT_TOO_NEW)
        self.assertIn("7", res.error.message)
        self.assertIn("1", res.error.message)

    def test_app_min_version_separate_gate(self):
        raw = json.dumps(make_valid_manifest_dict(app_min_version="2.0.0")).encode("utf-8")
        res = parse_manifest_json(raw, app_version="0.3.0")
        self.assertFalse(res.ok)
        assert res.error is not None
        self.assertEqual(res.error.code, QDT_APP_TOO_OLD)

        raw_030 = json.dumps(make_valid_manifest_dict(app_min_version="0.3.0")).encode("utf-8")
        res_low = parse_manifest_json(raw_030, app_version="0.2.9")
        self.assertFalse(res_low.ok)
        assert res_low.error is not None
        self.assertEqual(res_low.error.code, QDT_APP_TOO_OLD)

    def test_app_version_accepts_full_semver_and_compares_numeric_triple_only(self):
        raw = json.dumps(make_valid_manifest_dict(app_min_version="0.3.0")).encode("utf-8")
        for valid_app_ver in (
            "0.3.0-rc.1",
            "0.3.0-dev",
            "1.0.0+abc123",
            "1.2.3-beta.4+build.7",
        ):
            res = parse_manifest_json(raw, app_version=valid_app_ver)
            self.assertTrue(res.ok, f"{valid_app_ver}: {res.error}")

    def test_invalid_app_version_fails_with_bad_manifest(self):
        raw = json.dumps(make_valid_manifest_dict()).encode("utf-8")
        for bad_version in ("not-a-version", "0.3", "0.3.0-rc..1", "0.3.0+"):
            res = parse_manifest_json(raw, app_version=bad_version)
            self.assertFalse(res.ok, bad_version)
            assert res.error is not None
            self.assertEqual(res.error.code, QDT_BAD_MANIFEST, bad_version)

    def test_unknown_manifest_key_recorded_for_read_only(self):
        raw = json.dumps(make_valid_manifest_dict(future_flag="v2")).encode("utf-8")
        res = parse_manifest_json(raw)
        self.assertTrue(res.ok)
        assert res.value is not None
        self.assertTrue(res.value.has_unknown_keys)
        self.assertEqual(res.value.unknown_keys, ("future_flag",))


class TestEntryNamesAndTable(unittest.TestCase):
    def test_entry_name_rules_rule_92(self):
        self.assertTrue(validate_entry_name("content/main.txt").ok)
        self.assertEqual(validate_entry_name("/abs.txt").error.code, QDT_BAD_ENTRY_NAME)
        self.assertEqual(validate_entry_name("a\\b.txt").error.code, QDT_BAD_ENTRY_NAME)
        self.assertEqual(validate_entry_name("C:file.txt").error.code, QDT_BAD_ENTRY_NAME)
        self.assertEqual(validate_entry_name("../up.txt").error.code, QDT_BAD_ENTRY_NAME)
        self.assertEqual(validate_entry_name("dir/NUL.bin").error.code, QDT_BAD_ENTRY_NAME)
        self.assertEqual(validate_entry_name("COM9").error.code, QDT_BAD_ENTRY_NAME)
        self.assertEqual(validate_entry_name("LPT0.dat").error.code, QDT_BAD_ENTRY_NAME)
        self.assertEqual(validate_entry_name("bad\x01name").error.code, QDT_BAD_ENTRY_NAME)
        too_long = "a" * (MAX_ENTRY_NAME_BYTES + 1)
        self.assertEqual(validate_entry_name(too_long).error.code, QDT_LIMIT_EXCEEDED)

    def test_entries_tsv_strict_format_and_unknown_role(self):
        digest = hashlib.sha256(b"abc").hexdigest()
        good = f"name\trole\tmedia_type\tsha256\tbyte_size\ncontent/a.txt\tprimary\ttext/plain\t{digest}\t3\n".encode("utf-8")
        res = parse_entries_tsv(good)
        self.assertTrue(res.ok, res.error)
        assert res.value is not None
        self.assertFalse(res.value.has_unknown_role)

        # Reject BOM, CRLF, and non-ASCII Unicode superscript digits (never raise ValueError).
        self.assertFalse(parse_entries_tsv(b"\xef\xbb\xbf" + good).ok)
        self.assertFalse(parse_entries_tsv(good.replace(b"\n", b"\r\n")).ok)
        unicode_digit = f"name\trole\tmedia_type\tsha256\tbyte_size\ncontent/a.txt\tprimary\ttext/plain\t{digest}\t²\n".encode("utf-8")
        ud_res = parse_entries_tsv(unicode_digit)
        self.assertFalse(ud_res.ok)
        assert ud_res.error is not None
        self.assertEqual(ud_res.error.code, QDT_BAD_MANIFEST)

        # Unknown role parses and sets has_unknown_role=True.
        unk = f"name\trole\tmedia_type\tsha256\tbyte_size\ncontent/a.txt\tfuture_role\ttext/plain\t{digest}\t3\n".encode("utf-8")
        unk_res = parse_entries_tsv(unk)
        self.assertTrue(unk_res.ok)
        assert unk_res.value is not None
        self.assertTrue(unk_res.value.has_unknown_role)

        # Writer refuses unknown role.
        bad_entry = QdtEntry("content/a.txt", "future_role", "text/plain", digest, 3)
        self.assertFalse(serialize_entries_tsv([bad_entry]).ok)


if __name__ == "__main__":
    unittest.main()
