import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from firmware import FirmwareCatalog


class FirmwareTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.image = b"x" * 288
        (self.root / "1.10.0.bin").write_bytes(self.image)
        self.release = {"enabled": True, "devices": ["11:22:33:44:55:66"], "manifest": {
            "schema": 1, "version": "1.10.0", "board": "desk_companion_s3", "chip": "esp32s3",
            "assets_version": 1, "size": len(self.image), "sha256": hashlib.sha256(self.image).hexdigest()}}
        self.catalog = FirmwareCatalog(self.root, "https://example.test:9443")
        self.save()

    def save(self):
        (self.root / "current.json").write_text(json.dumps(self.release))

    def select(self, **changes):
        args = dict(device="11:22:33:44:55:66", board="desk_companion_s3", chip="esp32s3", assets_version=1, current="1.9.0")
        args.update(changes)
        return self.catalog.select(**args)

    def test_matching_device_and_numeric_version(self):
        manifest = self.select()
        self.assertEqual(manifest["url"], "https://example.test:9443/xiaozhi/hybrid/firmware/1.10.0.bin")
        for changes in [dict(device="00:00:00:00:00:00"), dict(board="generic"), dict(chip="esp32"),
                        dict(assets_version=2), dict(current="1.10.0"), dict(current="2.0.0"), dict(current="git-dirty")]:
            self.assertIsNone(self.select(**changes))

    def test_disabled_invalid_catalog_and_corrupted_file(self):
        self.release["enabled"] = False
        self.save()
        self.assertIsNone(self.select())
        (self.root / "current.json").write_text("[]")
        self.assertIsNone(self.select())
        self.release["enabled"] = True
        self.save()
        (self.root / "1.10.0.bin").write_bytes(b"y" * 288)
        self.assertIsNone(self.select())

    def test_traversal_rejected_and_report_contract(self):
        with self.assertRaises(ValueError):
            self.catalog.path("../../private")
        body = {"application": {"name": "esp32_xiaozhi_ai", "version": "1.9.0"},
                "board": {"type": "desk_companion_s3", "name": "esp32s3"},
                "ota": {"manifest_schema": 1, "assets_version": 1}}
        self.assertIsNotNone(self.catalog.for_report("11:22:33:44:55:66", body))
        body["application"]["name"] = "another_project"
        self.assertIsNone(self.catalog.for_report("11:22:33:44:55:66", body))


if __name__ == "__main__":
    unittest.main()
