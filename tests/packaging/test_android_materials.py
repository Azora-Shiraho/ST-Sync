"""Offline tests for full/download APK source material inventories."""
import hashlib
import io
import json
import sys
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'packaging/scripts'))
from collect_android_license_materials import embedded_sources

class AndroidMaterialsTests(unittest.TestCase):
    def archive(self, bundled=False, **changes):
        npm, tavern = b'fixed npm', b'fixed tavern'
        manifest = dict(distribution='bundled' if bundled else 'download',
                        npmDigest=hashlib.sha256(npm).hexdigest(),
                        bundleDigest=hashlib.sha256(tavern).hexdigest() if bundled else '')
        manifest.update(changes)
        stream = io.BytesIO()
        with zipfile.ZipFile(stream, 'w') as archive:
            archive.writestr('assets/embedded-components.json', json.dumps(manifest))
            archive.writestr('assets/npm.zip', npm)
            if bundled:
                archive.writestr('assets/embedded-tavern.zip', tavern)
        stream.seek(0)
        return zipfile.ZipFile(stream)

    def test_download_keeps_only_npm(self):
        with self.archive() as archive:
            _, bundled, rows = embedded_sources(archive)
            self.assertFalse(bundled)
            self.assertEqual([r[0] for r in rows], ['sources/npm.zip'])

    def test_bundled_keeps_both(self):
        with self.archive(True) as archive:
            _, bundled, rows = embedded_sources(archive)
            self.assertTrue(bundled)
            self.assertEqual(len(rows), 2)

    def test_missing_bundle_rejected(self):
        with self.archive(distribution='bundled') as archive:
            with self.assertRaises(ValueError): embedded_sources(archive)

    def test_stale_bundle_digest_rejected(self):
        with self.archive(bundleDigest='stale') as archive:
            with self.assertRaises(ValueError): embedded_sources(archive)

    def test_corrupt_npm_rejected(self):
        with self.archive(npmDigest='0' * 64) as archive:
            with self.assertRaises(ValueError): embedded_sources(archive)

    def test_corrupt_tavern_rejected(self):
        with self.archive(True, bundleDigest='0' * 64) as archive:
            with self.assertRaises(ValueError): embedded_sources(archive)

if __name__ == '__main__': unittest.main()
