#!/usr/bin/env python3
"""Host preparation tests; uses only fixed packaged original inputs, no live data.
Run with --input-sources path/to/candidate-sources.zip.
"""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest import mock
import zipfile

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('pack_candidate', HERE / 'prepare-continuity-assets.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

class PreparationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='candidate-pack-test-')
        self.root = Path(self.temp.name)
        self.source = self.root / 'source'
        self.source.mkdir()
        with zipfile.ZipFile(INPUTS) as archive:
            for name in archive.namelist():
                if name.startswith('upstream/'):
                    target = self.source / name.removeprefix('upstream/')
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(archive.read(name))
        self.output = self.root / 'output'
    def tearDown(self): self.temp.cleanup()
    def test_android_and_packager_share_fixed_identity(self):
        kotlin = (module.ROOT / 'apps/android/app/src/main/kotlin/stsync/android/CandidateRuntimeAssets.kt').read_text(encoding='utf-8')
        for key, value in [('BASELINE_HASH', module.BASELINE), ('MARKER_HASH', module.MARKER), ('UPSTREAM', module.COMMIT)]:
            self.assertIn(f'const val {key} = "{value}"', kotlin)
        self.assertIn(f'const val PATCH_COUNT = {module.PATCH_COUNT}', kotlin)
        self.assertIn(f'const val OUTPUT_COUNT = {module.OUTPUT_COUNT}', kotlin)
        self.assertIn('getInt("patchCount") == PATCH_COUNT', kotlin)
        self.assertIn('getInt("outputCount") == OUTPUT_COUNT', kotlin)

    def test_previous27_identity_refuses_before_output(self):
        with mock.patch.object(module, 'BASELINE', '2dab538bfa29cb456ad0e629286996523d2eea822e4e82b87c2ff9cae9d6ae46'):
            with self.assertRaisesRegex(ValueError, 'requalification'):
                module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())

    def test_wrong_count_refuses_before_output(self):
        with mock.patch.object(module, 'PATCH_COUNT', 27):
            with self.assertRaisesRegex(ValueError, 'scope'):
                module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())

    def test_fixed_outputs_and_qualification(self):
        result = module.prepare(self.source, self.output)
        self.assertEqual(result['outputCount'], 79)
        self.assertEqual(result['patchCount'], 48)
        self.assertFalse(result['productionEnabled'])
        self.assertTrue(result['partialTree'])
        with zipfile.ZipFile(self.output / 'candidate-overlay.zip') as archive:
            self.assertEqual(len(archive.namelist()), module.OUTPUT_COUNT + 1)
            self.assertEqual(hashlib.sha256(archive.read('OFFLINE_FIXTURE_ONLY.json')).hexdigest(), module.MARKER)
        with zipfile.ZipFile(self.output / 'candidate-sources.zip') as archive:
            self.assertEqual(sum(n.startswith('patches/') for n in archive.namelist()), 45)
            self.assertEqual(sum(n.startswith('upstream/') for n in archive.namelist()), 35)
            self.assertIn('LICENSE-AGPL-3.0.txt', archive.namelist())
    def test_shutdown_patch_is_included_in_sources_and_output(self):
        module.prepare(self.source, self.output)
        with zipfile.ZipFile(self.output / 'candidate-sources.zip') as archive:
            self.assertIn('patches/held-browser-custody.patch', archive.namelist())
            self.assertIn('patches/shutdown-drain.patch', archive.namelist())
            self.assertIn('patches/offline-send-entry.patch', archive.namelist())
            self.assertIn('patches/private-parent-command.patch', archive.namelist())
            self.assertIn('patches/macro-engine-profile.patch', archive.namelist())
            self.assertIn('patches/startup-listener-order.patch', archive.namelist())
            self.assertIn('patches/version-page-ticket.patch', archive.namelist())
            self.assertIn('patches/idle-chat-final-save.patch', archive.namelist())
            self.assertIn('patches/browser-state-sidecar.patch', archive.namelist())
        with zipfile.ZipFile(self.output / 'candidate-overlay.zip') as archive:
            main = archive.read('src/server-main.js').decode()
            script = archive.read('public/script.js').decode()
            self.assertIn('try { return await generateNormalForSync(); }', script)
            self.assertIn('await stsyncScopedServerDrain.stopAndDrain();', main)
            self.assertIn('process.exit(failedExit ? 1 : 0);', main)
            marker = json.loads(archive.read('OFFLINE_FIXTURE_ONLY.json'))
            self.assertFalse(marker['production_enabled'])
            self.assertFalse(marker['full_application_consistency'])
            self.assertTrue(marker['partial_tree'])
    def test_missing_shutdown_patch_refuses_before_output(self):
        isolated = self.root / 'isolated'
        integration = isolated / 'integrations/sillytavern'
        shutil.copytree(module.ROOT / 'integrations/sillytavern', integration,
                        ignore=shutil.ignore_patterns('tests', 'runtime-graph', '__pycache__'))
        (integration / 'patches/shutdown-drain.patch').unlink()
        with mock.patch.object(module, 'ROOT', isolated):
            with self.assertRaises(FileNotFoundError):
                module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())
    def test_missing_send_entry_tail_refuses_before_output(self):
        isolated = self.root / 'isolated'
        integration = isolated / 'integrations/sillytavern'
        shutil.copytree(module.ROOT / 'integrations/sillytavern', integration,
                        ignore=shutil.ignore_patterns('tests', 'runtime-graph', '__pycache__'))
        (integration / 'patches/offline-send-entry.patch').unlink()
        with mock.patch.object(module, 'ROOT', isolated):
            with self.assertRaises(FileNotFoundError):
                module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())
    def test_missing_private_parent_tail_refuses_before_output(self):
        isolated = self.root / 'isolated'
        integration = isolated / 'integrations/sillytavern'
        shutil.copytree(module.ROOT / 'integrations/sillytavern', integration,
                        ignore=shutil.ignore_patterns('tests', 'runtime-graph', '__pycache__'))
        (integration / 'patches/private-parent-command.patch').unlink()
        with mock.patch.object(module, 'ROOT', isolated):
            with self.assertRaises(FileNotFoundError):
                module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())
    def test_missing_startup_listener_order_tail_refuses_before_output(self):
        isolated = self.root / 'isolated'
        integration = isolated / 'integrations/sillytavern'
        shutil.copytree(module.ROOT / 'integrations/sillytavern', integration,
                        ignore=shutil.ignore_patterns('tests', 'runtime-graph', '__pycache__'))
        (integration / 'patches/startup-listener-order.patch').unlink()
        with mock.patch.object(module, 'ROOT', isolated):
            with self.assertRaises(FileNotFoundError):
                module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())
    def test_missing_version_page_ticket_tail_refuses_before_output(self):
        isolated = self.root / 'isolated'
        integration = isolated / 'integrations/sillytavern'
        shutil.copytree(module.ROOT / 'integrations/sillytavern', integration,
                        ignore=shutil.ignore_patterns('tests', 'runtime-graph', '__pycache__'))
        (integration / 'patches/version-page-ticket.patch').unlink()
        with mock.patch.object(module, 'ROOT', isolated):
            with self.assertRaises(FileNotFoundError):
                module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())
    def test_deterministic_archive(self):
        module.prepare(self.source, self.output)
        other = self.root / 'other'
        module.prepare(self.source, other)
        for name in ['candidate-overlay.zip', 'candidate-sources.zip', 'candidate-manifest.json']:
            self.assertEqual((self.output / name).read_bytes(), (other / name).read_bytes())
    def test_input_changed_refuses_before_output(self):
        (self.source / 'public/script.js').write_text('changed')
        with self.assertRaises(ValueError): module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())
    def test_missing_input_refuses_before_output(self):
        (self.source / 'public/script.js').unlink()
        with self.assertRaises(FileNotFoundError): module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())
    def test_input_link_refuses_before_output(self):
        file = self.source / 'public/script.js'; outside = self.root / 'outside'
        shutil.move(file, outside); file.symlink_to(outside)
        with self.assertRaises(ValueError): module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())
    def test_existing_output_preserved(self):
        self.output.mkdir(); (self.output / 'keep').write_text('keep')
        with self.assertRaises(ValueError): module.prepare(self.source, self.output)
        self.assertEqual((self.output / 'keep').read_text(), 'keep')
    def test_nested_output_refused(self):
        with self.assertRaises(ValueError): module.prepare(self.source, self.source / 'nested')
        self.assertFalse((self.source / 'nested').exists())

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input-sources', type=Path, required=True)
    args = parser.parse_args()
    INPUTS = args.input_sources.resolve(strict=True)
    unittest.main(argv=[__file__], verbosity=2)
