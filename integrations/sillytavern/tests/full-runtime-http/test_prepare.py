#!/usr/bin/env python3
"""Offline preparation safety tests. Never start a server or install dependencies."""
import contextlib
import base64
import copy
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import tarfile
import types
import unittest
from unittest import mock

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('full_runtime', HERE / 'run_full_runtime.py')
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)


class PreparationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.source = self.root / 'source'
        self.source.mkdir()

    def tiny_tree(self):
        files = {'package.json': b'{"version":"1.19.0"}', 'public/index.html': b'fixture'}
        entries = []
        for name, data in files.items():
            file = self.source / name
            file.parent.mkdir(exist_ok=True)
            file.write_bytes(data)
            entries.append({'path': name, 'type': 'blob', 'mode': '100644', 'size': len(data), 'sha': m.object_sha('blob', data)})
        child_sha = m.object_sha('tree', b'100644 index.html\0' + bytes.fromhex(entries[1]['sha']))
        root_sha = m.object_sha('tree', b'100644 package.json\0' + bytes.fromhex(entries[0]['sha']) + b'40000 public\0' + bytes.fromhex(child_sha))
        entries.append({'path': 'public', 'type': 'tree', 'mode': '040000', 'sha': child_sha})
        tree = {'sha': root_sha, 'url': 'fixture-root-url', 'truncated': False, 'tree': entries}
        commit = {'sha': m.COMMIT, 'url': m.COMMIT_URL, 'tree': {'sha': root_sha, 'url': 'fixture-root-url'}, 'verification': {'payload': 'tree ' + root_sha + '\n'}}
        return files, commit, tree

    def verify_tiny(self, commit, tree):
        with mock.patch.multiple(m, TREE=tree['sha'], TREE_URL=tree['url'], SOURCE_BLOBS=2):
            return m.verify_tree(self.source, json.dumps(commit).encode(), json.dumps(tree).encode())

    def test_default_performs_no_reads_writes_or_subprocess(self):
        with mock.patch.object(m, 'prepare') as prepare, mock.patch.object(m, 'run') as run, mock.patch.object(m, 'read') as read:
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(m.main(['--output', str(self.root / 'out')]), 0)
            prepare.assert_not_called()
            run.assert_not_called()
            read.assert_not_called()
        self.assertEqual(list(self.root.iterdir()), [self.source])

    def test_explicit_missing_input_never_prepares(self):
        with mock.patch.object(m, 'prepare') as prepare:
            with self.assertRaises(ValueError):
                m.main(['--execute'])
            prepare.assert_not_called()

    def test_execution_preparation_failure_never_runs(self):
        marker = self.source / 'keep'
        marker.write_bytes(b'unchanged')
        args = ['--execute']
        for name in ('source', 'candidate', 'archives', 'commit-json', 'tree-json', 'node', 'output'):
            args += ['--' + name, str(self.root / name)]
        with mock.patch.object(m, 'prepare', side_effect=ValueError('refused')), mock.patch.object(m, 'run') as run, mock.patch.object(m.subprocess, 'run') as spawn:
            with self.assertRaises(ValueError):
                m.main(args)
            run.assert_not_called()
            spawn.assert_not_called()
        self.assertEqual(marker.read_bytes(), b'unchanged')
        self.assertFalse((self.root / 'output').exists())

    def test_paths_reject_escape_and_alias(self):
        for name in ('../x', '/x', 'a/../x', './a', 'a//b', 'a\\b', 'a\0b', 'a/./b'):
            with self.subTest(name=name), self.assertRaises(ValueError):
                m.canonical(name)

    def test_duplicate_json_keys_rejected(self):
        with self.assertRaises(ValueError):
            m.json_data(b'{"sha":"a","sha":"b"}')

    def test_file_directory_conflict_both_orders(self):
        for first, second in (('a', 'a/b'), ('a/b', 'a')):
            p = m.TargetPlan()
            p.add(first)
            with self.assertRaises(ValueError):
                p.add(second)
        p = m.TargetPlan()
        p.add('a', True)
        with self.assertRaises(ValueError):
            p.add('a')
        p = m.TargetPlan()
        p.add('a')
        with self.assertRaises(ValueError):
            p.add('a', True)

    def test_duplicate_file_target_rejected(self):
        p = m.TargetPlan()
        p.add('a')
        with self.assertRaises(ValueError):
            p.add('a')

    def test_output_overlap_and_existing_refused(self):
        for out in (self.source, self.source / 'new', self.root):
            with self.subTest(out=out), self.assertRaises(ValueError):
                m.disjoint_output(out, [self.source])
        existing = self.root / 'existing'
        existing.mkdir()
        with self.assertRaises(ValueError):
            m.disjoint_output(existing, [])

    @unittest.skipUnless(hasattr(os, 'symlink'), 'Requires symlink support')
    def test_links_and_linked_ancestors_refused(self):
        real = self.source / 'file'
        real.write_bytes(b'content')
        link = self.root / 'link'
        link.symlink_to(self.source, target_is_directory=True)
        with self.assertRaises(ValueError):
            m.read(link / 'file')
        with self.assertRaises(ValueError):
            m.disjoint_output(link / 'out', [])
        alias = self.source / 'alias'
        alias.symlink_to(real)
        with self.assertRaises(ValueError):
            m.read(alias)

    @unittest.skipUnless(hasattr(os, 'link'), 'Requires hardlink support')
    def test_hardlinked_input_refused(self):
        real = self.source / 'file'
        real.write_bytes(b'content')
        os.link(real, self.source / 'alias')
        with self.assertRaises(ValueError):
            m.read(real)

    def test_complete_git_tree_reconstructed(self):
        files, commit, tree = self.tiny_tree()
        result = self.verify_tiny(commit, tree)
        self.assertEqual({name: row['data'] for name, row in result.items()}, files)

    def test_commit_lookup_sha_cannot_replace_root(self):
        _, commit, tree = self.tiny_tree()
        commit['tree']['sha'] = m.COMMIT
        with self.assertRaises(ValueError):
            self.verify_tiny(commit, tree)

    def test_duplicate_git_entry_rejected(self):
        _, commit, tree = self.tiny_tree()
        tree['tree'].append(copy.deepcopy(tree['tree'][0]))
        with self.assertRaises(ValueError):
            self.verify_tiny(commit, tree)

    def test_missing_package_source_refused_without_write(self):
        _, commit, tree = self.tiny_tree()
        (self.source / 'package.json').unlink()
        before = (self.source / 'public/index.html').read_bytes()
        with self.assertRaises(FileNotFoundError):
            self.verify_tiny(commit, tree)
        self.assertEqual((self.source / 'public/index.html').read_bytes(), before)

    def test_git_file_parent_conflict_rejected(self):
        _, commit, tree = self.tiny_tree()
        tree['tree'].append({'path': 'package.json/child', 'type': 'blob', 'mode': '100644', 'sha': 'a' * 40, 'size': 0})
        with self.assertRaises(ValueError):
            self.verify_tiny(commit, tree)

    def test_missing_or_changed_candidate_refused(self):
        candidate = self.root / 'candidate'
        candidate.mkdir()
        baseline = json.dumps({'schema': 2, 'commit': m.COMMIT, 'files': [{'path': 'new.js', 'input_sha256': None, 'input_git_blob': None, 'output_sha256': m.sha(b'expected')}]}).encode()
        with mock.patch.multiple(m, BASELINE_SHA256=m.sha(baseline), CANDIDATE_OUTPUTS=1):
            with self.assertRaises(FileNotFoundError):
                m.candidate_inputs(candidate, {}, baseline)
            (candidate / 'new.js').write_bytes(b'changed')
            with self.assertRaises(ValueError):
                m.candidate_inputs(candidate, {}, baseline)

    def test_candidate_marker_keeps_partial_qualification(self):
        marker = {'upstream_commit': m.COMMIT, 'production_enabled': False,
                  'partial_tree': True, 'full_application_consistency': False}
        data = (json.dumps(marker, indent=2) + '\n').encode()
        self.assertEqual(m.candidate_marker(data)['data'], data)
        marker['partial_tree'] = False
        with self.assertRaises(ValueError):
            m.candidate_marker((json.dumps(marker, indent=2) + '\n').encode())

    def test_baseline_drift_rejected(self):
        with self.assertRaises(ValueError):
            m.candidate_inputs(self.source, {}, b'{}')

    def test_environment_is_a_fresh_allowlist(self):
        poison = {'NODE_OPTIONS': '--require /bad', 'NODE_PATH': '/bad', 'NODE_USE_ENV_PROXY': '1',
                  'HTTP_PROXY': 'http://bad', 'https_proxy': 'http://bad', 'ALL_PROXY': 'bad', 'NO_PROXY': '*',
                  'LD_PRELOAD': '/bad', 'PYTHONPATH': '/bad', 'HOME': '/real', 'STSYNC_OFFLINE_SCOPED_DRAIN': 'bad'}
        with mock.patch.dict(os.environ, poison):
            env = m.clean_environment(self.root, self.root / 'bin/node')
        self.assertFalse(set(poison) - {'HOME'} & set(env))
        self.assertEqual(env['HOME'], str(self.root / 'home'))
        self.assertEqual(set(env), {'PATH', 'HOME', 'TMPDIR', 'XDG_CACHE_HOME', 'XDG_CONFIG_HOME', 'LANG', 'LC_ALL', 'TZ'})

    @unittest.skipUnless(m.SAFE_PLATFORM, 'Requires Linux private directory extraction capabilities')
    def test_unknown_extra_source_never_copied(self):
        files, commit, tree = self.tiny_tree()
        (self.source / 'untracked-secret').write_bytes(b'not in the Git tree')
        source = self.verify_tiny(commit, tree)
        out = self.root / 'out'
        plan = {'output': out, 'source': source, 'outputs': {}, 'packages': [], 'installed': []}
        m.materialize(plan)
        for variant in ('stock', 'candidate'):
            self.assertFalse((out / variant / 'untracked-secret').exists())
            for name, data in files.items():
                self.assertEqual((out / variant / name).read_bytes(), data)
        self.assertEqual((self.source / 'untracked-secret').read_bytes(), b'not in the Git tree')

    @unittest.skipUnless(m.SAFE_PLATFORM, 'Requires Linux private directory operations')
    def test_existing_output_not_reused_or_overwritten(self):
        out = self.root / 'out'
        out.mkdir()
        marker = out / 'keep'
        marker.write_bytes(b'keep')
        with self.assertRaises(FileExistsError):
            m.materialize({'output': out})
        self.assertEqual(marker.read_bytes(), b'keep')

    def test_unsupported_platform_refuses_before_read_or_start(self):
        with mock.patch.object(m, 'SAFE_PLATFORM', False), mock.patch.object(m, 'read') as read, mock.patch.object(m.subprocess, 'run') as spawn:
            with self.assertRaises(ValueError):
                m.prepare(types.SimpleNamespace())
            read.assert_not_called()
            spawn.assert_not_called()

    def test_archive_missing_package_metadata_never_creates_output(self):
        archive_root = self.root / 'archives'
        candidate = self.root / 'candidate'
        integration = self.root / 'integration'
        for folder in (archive_root, candidate, integration):
            folder.mkdir()
        stream = io.BytesIO()
        with tarfile.open(fileobj=stream, mode='w:gz') as archive:
            member = tarfile.TarInfo('package/index.js')
            member.size = 1
            archive.addfile(member, io.BytesIO(b'x'))
        raw = stream.getvalue()
        digest = hashlib.sha512(raw).digest()
        archive_file = archive_root / (digest.hex() + '.tgz')
        archive_file.write_bytes(raw)
        lock = {'lockfileVersion': 3, 'packages': {'node_modules/test-package': {
            'version': '1.0.0', 'resolved': 'https://registry.npmjs.org/test-package/-/test-package-1.0.0.tgz',
            'integrity': 'sha512-' + base64.b64encode(digest).decode()}}}
        source = {'package.json': {'data': b'{"version":"1.19.0"}', 'mode': 0o644},
                  'package-lock.json': {'data': json.dumps(lock).encode(), 'mode': 0o644}}
        node = self.root / 'node'
        node.write_bytes(b'not executed')
        commit, tree = self.root / 'commit.json', self.root / 'tree.json'
        commit.write_bytes(b'{}')
        tree.write_bytes(b'{}')
        (integration / 'baseline.json').write_bytes(b'{}')
        args = types.SimpleNamespace(source=self.source, candidate=candidate, archives=archive_root,
            commit_json=commit, tree_json=tree, node=node, output=self.root / 'output')
        extractor = m.load_extractor()
        with mock.patch.multiple(m, SAFE_PLATFORM=True, INTEGRATION=integration, NODE_SHA256=m.sha(node.read_bytes()), LOCK_PATHS=1, ARCHIVES=1), \
                mock.patch.object(m, 'verify_tree', return_value=source), \
                mock.patch.object(m, 'candidate_inputs', return_value={}), \
                mock.patch.object(m, 'load_extractor', return_value=extractor), \
                mock.patch.object(m.subprocess, 'Popen') as spawn:
            with self.assertRaisesRegex(ValueError, 'Package metadata missing'):
                m.prepare(args)
            spawn.assert_not_called()
        self.assertFalse(args.output.exists())
        self.assertEqual(archive_file.read_bytes(), raw)
        self.assertEqual(node.read_bytes(), b'not executed')

    def test_safety_checks_survive_python_optimization(self):
        code = 'import run_full_runtime as m; m.canonical("../escape")'
        result = subprocess.run([sys.executable, '-B', '-O', '-c', code], cwd=HERE, capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('ValueError', result.stderr)


if __name__ == '__main__':
    unittest.main(verbosity=2)
