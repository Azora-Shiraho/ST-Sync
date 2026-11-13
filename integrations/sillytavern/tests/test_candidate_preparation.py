import subprocess
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest import mock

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

    def assert_patch_required(self, name):
        candidate, manifest = self.candidate_tools()
        index = next(i for i, item in enumerate(manifest['patches']) if item['path'] == name)
        manifest['patches'].pop(index)
        (candidate / 'baseline.json').write_text(json.dumps(manifest))
        with mock.patch.object(module, 'ROOT', candidate):
            with self.assertRaisesRegex(ValueError, 'Patched output (hash|file set) mismatch'):
                module.prepare(self.source, self.output)

    def test_chat_import_patch_is_retained_and_missing_patch_cannot_pass_hashes(self):
        self.assert_patch_required('patches/chat-import-closure.patch')

    def test_browser_import_order_is_required_for_output_hashes(self):
        self.assert_patch_required('patches/browser-import-order.patch')

    def test_shutdown_is_required_for_output_hashes(self):
        self.assert_patch_required('patches/shutdown-drain.patch')

    def test_offline_send_tail_is_required_for_output_hashes(self):
        self.assertEqual(MANIFEST['patches'][-10]['path'], 'patches/offline-send-entry.patch')
        self.assert_patch_required('patches/offline-send-entry.patch')

    def test_private_parent_tail_is_required(self):
        self.assertEqual(MANIFEST['patches'][-9]['path'], 'patches/private-parent-command.patch')
        candidate, manifest = self.candidate_tools()
        manifest['patches'] = [p for p in manifest['patches'] if p['path'] != 'patches/private-parent-command.patch']
        (candidate / 'baseline.json').write_text(json.dumps(manifest))
        with mock.patch.object(module, 'ROOT', candidate):
            with self.assertRaises(subprocess.CalledProcessError):
                module.prepare(self.source, self.output)

    def test_macro_engine_mode_tail_is_required(self):
        self.assertEqual(MANIFEST['patches'][-8]['path'], 'patches/macro-engine-profile.patch')
        self.assert_patch_required('patches/macro-engine-profile.patch')

    def test_startup_listener_order_tail_required(self):
        self.assertEqual(MANIFEST['patches'][-7]['path'], 'patches/startup-listener-order.patch')
        self.assert_patch_required('patches/startup-listener-order.patch')

    def test_version_page_ticket_tail_required(self):
        self.assertEqual(MANIFEST['patches'][-6]['path'], 'patches/version-page-ticket.patch')
        self.assert_patch_required('patches/version-page-ticket.patch')

    def test_settings_startup_readiness_tail_required(self):
        self.assertEqual(MANIFEST['patches'][-5]['path'], 'patches/settings-startup-readiness.patch')
        self.assert_patch_required('patches/settings-startup-readiness.patch')

    def test_private_observation_tail_required(self):
        self.assertEqual(MANIFEST['patches'][-4]['path'], 'patches/private-observation-correlation.patch')
        self.assert_patch_required('patches/private-observation-correlation.patch')

    def test_explicit_private_channel_tail_required(self):
        self.assertEqual(MANIFEST['patches'][-4]['path'], 'patches/explicit-private-channel.patch')
        self.assert_patch_required('patches/explicit-private-channel.patch')

    def test_idle_chat_final_save_tail_required(self):
        self.assertEqual(MANIFEST['patches'][-2]['path'], 'patches/idle-chat-final-save.patch'
        )
        self.assertEqual(MANIFEST['patches'][-1]['path'], 'patches/browser-state-sidecar.patch')

    def test_held_browser_custody_tail_required(self):
        self.assertEqual(MANIFEST['patches'][-3]['path'], 'patches/held-browser-custody.patch')
        self.assert_patch_required('patches/held-browser-custody.patch')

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

    def candidate_tools(self):
        candidate = self.root / 'candidate-tools'
        shutil.copytree(ROOT, candidate, ignore=shutil.ignore_patterns('__pycache__'))
        return candidate, json.loads((candidate / 'baseline.json').read_text())

    def test_duplicate_file_path_rejected_before_output_creation(self):
        candidate, manifest = self.candidate_tools()
        manifest['files'].append(manifest['files'][0].copy())
        (candidate / 'baseline.json').write_text(json.dumps(manifest))
        with mock.patch.object(module, 'ROOT', candidate):
            with self.assertRaisesRegex(ValueError, 'Duplicate or reserved'):
                module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())

    def test_duplicate_patch_rejected_before_output_creation(self):
        candidate, manifest = self.candidate_tools()
        manifest['patches'].append(manifest['patches'][0].copy())
        (candidate / 'baseline.json').write_text(json.dumps(manifest))
        with mock.patch.object(module, 'ROOT', candidate):
            with self.assertRaisesRegex(ValueError, 'Duplicate patch'):
                module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())

    def test_reserved_marker_cannot_be_manifest_output(self):
        candidate, manifest = self.candidate_tools()
        manifest['files'].append({'path': 'OFFLINE_FIXTURE_ONLY.json', 'input_sha256': None})
        (candidate / 'baseline.json').write_text(json.dumps(manifest))
        with mock.patch.object(module, 'ROOT', candidate):
            with self.assertRaisesRegex(ValueError, 'Duplicate or reserved'):
                module.prepare(self.source, self.output)
        self.assertFalse(self.output.exists())

    def test_unlisted_patched_file_is_not_certified(self):
        candidate, manifest = self.candidate_tools()
        patch = candidate / 'patches/unlisted.patch'
        raw = b'--- /dev/null\n+++ b/unlisted.js\n@@ -0,0 +1 @@\n+unknown\n'
        patch.write_bytes(raw)
        manifest['patches'].append({'path': 'patches/unlisted.patch', 'sha256': hashlib.sha256(raw).hexdigest()})
        (candidate / 'baseline.json').write_text(json.dumps(manifest))
        with mock.patch.object(module, 'ROOT', candidate):
            with self.assertRaisesRegex(ValueError, 'output file set mismatch'):
                module.prepare(self.source, self.output)
        self.assertFalse((self.output / 'OFFLINE_FIXTURE_ONLY.json').exists())

    def test_applies_verified_patch_bytes_not_later_mutated_file(self):
        candidate, manifest = self.candidate_tools()
        run = module.subprocess.run
        def mutate_after_verification(*args, **kwargs):
            (candidate / manifest['patches'][0]['path']).write_text('unverified replacement')
            return run(*args, **kwargs)
        with mock.patch.object(module, 'ROOT', candidate), mock.patch.object(module.subprocess, 'run', mutate_after_verification):
            module.prepare(self.source, self.output)
        for item in manifest['files']:
            self.assertEqual(hashlib.sha256((self.output / item['path']).read_bytes()).hexdigest(), item['output_sha256'])

if __name__ == '__main__':
    unittest.main()
