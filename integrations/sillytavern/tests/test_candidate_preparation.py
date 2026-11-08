import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('prepare_candidate', ROOT / 'prepare_candidate.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
SOURCE = Path(os.environ['STSYNC_UPSTREAM_TREE'])
MANIFEST = json.loads((ROOT / 'baseline.json').read_text())

class PreparationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='stsync-candidate-')
        self.root = Path(self.temp.name)
        self.source = self.root / 'input'
        self.source.mkdir()
        for item in MANIFEST['files']:
            if item['input_sha256']:
                target = self.source / item['path']
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(SOURCE / item['path'], target)
        self.output = self.root / 'offline-fixture'

    def tearDown(self):
        self.temp.cleanup()

    def test_pinned_copy_does_not_modify_source(self):
        module.prepare(self.source, self.output)
        for item in MANIFEST['files']:
            path = self.source / item['path']
            if item['input_sha256']:
                self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), item['input_sha256'])
            else:
                self.assertFalse(path.exists())
            self.assertEqual(hashlib.sha256((self.output / item['path']).read_bytes()).hexdigest(), item['output_sha256'])
        marker = json.loads((self.output / 'OFFLINE_FIXTURE_ONLY.json').read_text())
        self.assertFalse(marker['production_enabled'])
        self.assertFalse(marker['full_application_consistency'])
        self.assertTrue(marker['partial_tree'])

    def test_modified_input_rejected_before_output_creation(self):
        target = self.source / MANIFEST['files'][0]['path']
        target.write_bytes(target.read_bytes() + b'\n// unknown patch\n')
        with self.assertRaisesRegex(ValueError, 'hash mismatch'):
            module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())

    def test_existing_destination_is_never_overwritten(self):
        self.output.mkdir()
        marker = self.output / 'user-file'
        marker.write_text('preserve')
        with self.assertRaisesRegex(ValueError, 'new offline fixture'):
            module.prepare(self.source, self.output)
        self.assertEqual(marker.read_text(), 'preserve')

    def test_source_descendant_rejected(self):
        with self.assertRaisesRegex(ValueError, 'disjoint'):
            module.prepare(self.source, self.source / 'candidate')
        self.assertFalse((self.source / 'candidate').exists())

    def test_symlink_input_rejected(self):
        target = self.source / MANIFEST['files'][0]['path']
        external = self.root / 'external.js'
        target.replace(external)
        target.symlink_to(external)
        with self.assertRaisesRegex(ValueError, 'escapes pinned tree'):
            module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())

    def test_internal_directory_symlink_rejected(self):
        public = self.source / 'public'
        public.rename(self.source / 'public-real')
        public.symlink_to('public-real', target_is_directory=True)
        with self.assertRaisesRegex(ValueError, 'escapes pinned tree'):
            module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())

    def test_unexpected_integration_file_rejected(self):
        path = self.source / next(item['path'] for item in MANIFEST['files'] if item['input_sha256'] is None)
        path.write_text('pre-existing integration')
        with self.assertRaisesRegex(ValueError, 'Unexpected existing'):
            module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())

    def test_modified_patch_rejected_before_output_creation(self):
        candidate = self.root / 'candidate-tools'
        shutil.copytree(ROOT, candidate, ignore=shutil.ignore_patterns('__pycache__'))
        patch = candidate / MANIFEST['patches'][1]['path']
        patch.write_bytes(patch.read_bytes() + b'\nmodified')
        old_root = module.ROOT
        try:
            module.ROOT = candidate
            with self.assertRaisesRegex(ValueError, 'Patch hash mismatch'):
                module.prepare(self.source, self.output)
            self.assertFalse(self.output.exists())
        finally:
            module.ROOT = old_root

    def test_existing_destination_symlink_rejected(self):
        self.output.symlink_to(self.source)
        with self.assertRaisesRegex(ValueError, 'new offline fixture'):
            module.prepare(self.source, self.output)

if __name__ == '__main__':
    unittest.main()
