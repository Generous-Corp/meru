#!/usr/bin/env python3
"""Regression tests for exact-head Beadsy format receipt verification."""
from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
_spec = importlib.util.spec_from_file_location("verify_format_receipt", ROOT / "scripts" / "verify_format_receipt.py")
assert _spec and _spec.loader
_verify = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_verify)


class FormatReceiptTests(unittest.TestCase):
    def _source_fixture(self, root: Path) -> Path:
        source = root / "source"
        source.mkdir()
        run = lambda *args: subprocess.run(
            args, cwd=source, check=True,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        run("git", "init", "-q")
        run("git", "config", "user.email", "beadsy-tests@example.invalid")
        run("git", "config", "user.name", "Beadsy tests")
        tracked = source / "tracked.txt"
        tracked.write_text("committed\n", encoding="utf-8")
        run("git", "add", "tracked.txt")
        run("git", "commit", "-qm", "fixture")
        return source

    def _receipt(self, root: Path, source_head: str | None = None,
                 source: Path | None = None) -> tuple[Path, Path]:
        build = root / "build"
        artifact = build / "VST3" / "Beadsy.vst3" / "Contents" / "MacOS" / "Beadsy"
        artifact.parent.mkdir(parents=True)
        artifact.write_bytes(b"known artifact")
        source = source or ROOT
        receipt = {
            "schema": "beadsy.format-status.v1",
            "source": {"path": str(source),
                       "git_head": source_head or _verify.current_head(source)},
            "build": {"path": str(build)},
            "formats": [{
                "format": "VST3", "status": "supported",
                "evidence": {"artifact": {
                    "path": "VST3/Beadsy.vst3/Contents/MacOS/Beadsy",
                    "exists": True, "is_file": True,
                    "bytes": artifact.stat().st_size,
                    "sha256": _verify.sha256(artifact),
                }},
            }, {
                "format": "AAX", "status": "blocked",
                "evidence": {"artifact": {
                    "path": "AAX/Beadsy.aaxplugin/Contents/MacOS/Beadsy",
                    "exists": False, "is_file": False,
                }},
            }],
        }
        path = root / "receipt.json"
        path.write_text(json.dumps(receipt), encoding="utf-8")
        return path, build

    def test_current_head_and_hashes_pass(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = self._source_fixture(root)
            receipt, build = self._receipt(root, source=source)
            self.assertEqual([], _verify.verify(receipt, source, build))

    def test_stale_head_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = self._source_fixture(root)
            receipt, build = self._receipt(root, "0" * 40, source=source)
            errors = _verify.verify(receipt, source, build)
            self.assertTrue(any("stale source head" in error for error in errors))

    def test_sha256_head_is_accepted(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = self._source_fixture(root)
            sha256_head = "a" * 64
            receipt, build = self._receipt(root, sha256_head, source=source)
            with mock.patch.object(_verify, "current_head", return_value=sha256_head):
                self.assertEqual([], _verify.verify(receipt, source, build))

    def test_sha1_prefix_of_sha256_head_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = self._source_fixture(root)
            sha256_head = "b" * 64
            receipt, build = self._receipt(root, sha256_head[:40], source=source)
            with mock.patch.object(_verify, "current_head", return_value=sha256_head):
                errors = _verify.verify(receipt, source, build)
            self.assertTrue(any("stale source head" in error for error in errors))

    def test_malformed_receipt_ids_are_rejected_explicitly(self) -> None:
        malformed_ids = (
            "a" * 41,
            "a" * 63,
            "A" * 40,
            "A" * 64,
            "g" * 40,
            "g" * 64,
        )
        for malformed_id in malformed_ids:
            with self.subTest(malformed_id=malformed_id), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                source = self._source_fixture(root)
                receipt, build = self._receipt(root, malformed_id, source=source)
                errors = _verify.verify(receipt, source, build)
                self.assertIn(
                    "receipt source.git_head must be a complete lowercase SHA-1 or SHA-256 object ID",
                    errors,
                )

    def test_malformed_current_head_is_rejected_explicitly(self) -> None:
        malformed_ids = ("d" * 41, "D" * 40, "h" * 64)
        for malformed_current_head in malformed_ids:
            with self.subTest(malformed_current_head=malformed_current_head), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                source = self._source_fixture(root)
                receipt, build = self._receipt(root, "c" * 40, source=source)
                with mock.patch.object(_verify, "current_head", return_value=malformed_current_head):
                    errors = _verify.verify(receipt, source, build)
                self.assertIn(
                    "current source git head is not a complete lowercase SHA-1 or SHA-256 object ID",
                    errors,
                )

    def test_artifact_hash_change_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = self._source_fixture(root)
            receipt, build = self._receipt(root, source=source)
            artifact = build / "VST3" / "Beadsy.vst3" / "Contents" / "MacOS" / "Beadsy"
            artifact.write_bytes(b"changed artifact")
            errors = _verify.verify(receipt, source, build)
            self.assertTrue(any("SHA-256 changed" in error for error in errors))

    def test_path_escape_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = self._source_fixture(root)
            receipt, build = self._receipt(root, source=source)
            payload = json.loads(receipt.read_text(encoding="utf-8"))
            payload["formats"][0]["evidence"]["artifact"]["path"] = "../../outside"
            receipt.write_text(json.dumps(payload), encoding="utf-8")
            errors = _verify.verify(receipt, source, build)
            self.assertTrue(any("escapes build directory" in error for error in errors))

    def test_tracked_source_changes_are_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = self._source_fixture(root)
            tracked = source / "tracked.txt"
            receipt, build = self._receipt(root, source=source)
            tracked.write_text("modified\n", encoding="utf-8")
            errors = _verify.verify(receipt, source, build)
            self.assertTrue(any("tracked changes" in error for error in errors))


if __name__ == "__main__":
    unittest.main()
