import base64
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import prepare_bundle_prerequisites as p


def fixture(entries=(), identity=None, root='package'):
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode='w:gz') as archive:
        data = json.dumps(identity or {'name': 'example', 'version': '1.0.0'}).encode()
        metadata = tarfile.TarInfo(root + '/package.json')
        metadata.size = len(data)
        archive.addfile(metadata, io.BytesIO(data))
        for name, kind, contents in entries:
            member = tarfile.TarInfo(name)
            member.type = kind
            member.linkname = '/outside' if kind in (tarfile.SYMTYPE, tarfile.LNKTYPE) else ''
            member.size = len(contents) if kind == tarfile.REGTYPE else 0
            archive.addfile(member, io.BytesIO(contents))
    data = output.getvalue()
    row = {'path': 'node_modules/example', 'name': 'example', 'version': '1.0.0',
           'integrity': 'sha512-' + base64.b64encode(hashlib.sha512(data).digest()).decode()}
    return data, row


class Tests(unittest.TestCase):
    def check_fixed_root_fixture(self, entries=(), root='fixed-root', identity=None):
        data, row = fixture(entries, identity, root)
        key = (row['name'], row['version'], row['integrity'])
        with patch.dict(p.FIXED_ARCHIVE_ROOTS, {key: 'fixed-root'}, clear=True):
            return p.verify_archive(data, row)

    def test_fixed_root_archive(self):
        self.assertEqual(self.check_fixed_root_fixture()['files'], 1)

    def test_unpinned_root_archive(self):
        with self.assertRaisesRegex(ValueError, 'prefix'):
            p.verify_archive(*fixture(root='fixed-root'))

    def test_fixed_root_binding(self):
        data, row = fixture(root='fixed-root')
        key = (row['name'], row['version'], row['integrity'])
        for index, replacement in ((0, 'other'), (1, '2.0.0'), (2, 'sha512-wrong')):
            wrong = list(key)
            wrong[index] = replacement
            with self.subTest(index=index), patch.dict(p.FIXED_ARCHIVE_ROOTS, {tuple(wrong): 'fixed-root'}, clear=True):
                with self.assertRaisesRegex(ValueError, 'prefix'):
                    p.verify_archive(data, row)

    def test_fixed_root_rejects_paths(self):
        for name in ('other/file', 'fixed-root-sibling/file', '../escape', '/absolute',
                     'fixed-root/../escape', 'fixed-root//double', 'fixed-root/./dot',
                     'fixed-root\\windows', 'fixed-root/C:drive', 'package/second-root'):
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.check_fixed_root_fixture([(name, tarfile.REGTYPE, b'bad')])

    def test_fixed_root_rejects_wrong_root(self):
        with self.assertRaisesRegex(ValueError, 'prefix'):
            self.check_fixed_root_fixture(root='unapproved-root')

    def test_fixed_root_rejects_special_files(self):
        for kind in (tarfile.SYMTYPE, tarfile.LNKTYPE, tarfile.FIFOTYPE, tarfile.CHRTYPE):
            with self.subTest(kind=kind), self.assertRaisesRegex(ValueError, 'special'):
                self.check_fixed_root_fixture([('fixed-root/unsafe', kind, b'')])

    def test_fixed_root_rejects_duplicate(self):
        with self.assertRaisesRegex(ValueError, 'Duplicate'):
            self.check_fixed_root_fixture([('fixed-root/package.json', tarfile.REGTYPE, b'{}')])

    def test_fixed_root_rejects_package_identity(self):
        with self.assertRaisesRegex(ValueError, 'identity'):
            self.check_fixed_root_fixture(identity={'name': 'wrong', 'version': '1.0.0'})

    @unittest.skipUnless(os.environ.get('STSYNC_NPM_ARCHIVES') and os.environ.get('STSYNC_UPSTREAM_TREE'), 'Pinned source and archive directories required')
    def test_real_fixed_root_archives(self):
        source = Path(os.environ['STSYNC_UPSTREAM_TREE'])
        plan = p.lock_plan(p.source_inputs(source, Path(__file__).with_name('source-manifest.json')))
        rows = {(row['name'], row['version'], row['integrity']): row for row in plan}
        self.assertTrue(p.FIXED_ARCHIVE_ROOTS)
        for key in p.FIXED_ARCHIVE_ROOTS:
            with self.subTest(name=key[0], version=key[1]):
                row = rows[key]
                data = p.read_file(Path(os.environ['STSYNC_NPM_ARCHIVES']) / row['archive'])
                self.assertGreater(p.verify_archive(data, row)['files'], 0)

    @unittest.skipUnless(os.environ.get('STSYNC_NPM_ARCHIVES') and os.environ.get('STSYNC_UPSTREAM_TREE'), 'Pinned source and archive directories required')
    def test_real_noncanonical_archives_remain_rejected(self):
        source = Path(os.environ['STSYNC_UPSTREAM_TREE'])
        plan = p.lock_plan(p.source_inputs(source, Path(__file__).with_name('source-manifest.json')))
        blocked = {
            ('agent-base', '7.1.3'), ('data-uri-to-buffer', '6.0.2'),
            ('degenerator', '5.0.1'), ('get-uri', '6.0.4'),
            ('http-proxy-agent', '7.0.2'), ('https-proxy-agent', '7.0.6'),
            ('pac-proxy-agent', '7.2.0'), ('pac-resolver', '7.0.1'),
            ('proxy-agent', '6.5.0'), ('socks-proxy-agent', '8.0.5'),
        }
        matched = set()
        for row in plan:
            identity = (row['name'], row['version'])
            if identity not in blocked or identity in matched:
                continue
            matched.add(identity)
            with self.subTest(identity=identity):
                data = p.read_file(Path(os.environ['STSYNC_NPM_ARCHIVES']) / row['archive'])
                with self.assertRaisesRegex(ValueError, 'Noncanonical path'):
                    p.verify_archive(data, row)
        self.assertEqual(matched, blocked)

    def test_valid_archive(self):
        self.assertEqual(p.verify_archive(*fixture())['files'], 1)

    def test_tamper(self):
        data, row = fixture()
        with self.assertRaisesRegex(ValueError, 'integrity'):
            p.verify_archive(data + b'!', row)

    def test_identity(self):
        with self.assertRaisesRegex(ValueError, 'identity'):
            p.verify_archive(*fixture(identity={'name': 'wrong', 'version': '1.0.0'}))

    def test_version(self):
        with self.assertRaisesRegex(ValueError, 'identity'):
            p.verify_archive(*fixture(identity={'name': 'example', 'version': '9.0.0'}))

    def test_archive_paths(self):
        for name in ('../escape', '/absolute', 'package/../escape', 'package//double',
                     'package/./dot', 'package\\windows', 'other/file', 'package/C:drive'):
            with self.subTest(name=name), self.assertRaises(ValueError):
                p.verify_archive(*fixture([(name, tarfile.REGTYPE, b'bad')]))

    def test_archive_special_files(self):
        for kind in (tarfile.SYMTYPE, tarfile.LNKTYPE, tarfile.FIFOTYPE, tarfile.CHRTYPE):
            with self.subTest(kind=kind), self.assertRaisesRegex(ValueError, 'special'):
                p.verify_archive(*fixture([('package/unsafe', kind, b'')]))

    def test_duplicate(self):
        with self.assertRaisesRegex(ValueError, 'Duplicate'):
            p.verify_archive(*fixture([('package/package.json', tarfile.REGTYPE, b'{}')]))

    def test_file_directory_conflict(self):
        for entries in ([('package/a', tarfile.REGTYPE, b'x'), ('package/a/b', tarfile.REGTYPE, b'y')],
                        [('package/a/b', tarfile.REGTYPE, b'y'), ('package/a', tarfile.REGTYPE, b'x')]):
            with self.assertRaisesRegex(ValueError, 'conflict'):
                p.verify_archive(*fixture(entries))

    def test_limits(self):
        data, row = fixture()
        saved = p.MAX_ARCHIVE
        try:
            p.MAX_ARCHIVE = 1
            with self.assertRaisesRegex(ValueError, 'limit'):
                p.verify_archive(data, row)
        finally:
            p.MAX_ARCHIVE = saved

    def test_archive_symlink_input(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'real').write_bytes(b'ok')
            (root / 'link').symlink_to(root / 'real')
            with self.assertRaisesRegex(ValueError, 'Symlink'):
                p.read_file(root / 'link')

    def test_ancestor_symlink_input(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'real').mkdir()
            (root / 'real/file').write_bytes(b'ok')
            (root / 'link').symlink_to(root / 'real', target_is_directory=True)
            with self.assertRaisesRegex(ValueError, 'Symlink'):
                p.read_file(root / 'link/file')

    def test_output_no_overwrite(self):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp) / 'report'
            out.write_text('sentinel')
            with self.assertRaises(FileExistsError):
                p.fresh_report(out, {}, [])
            self.assertEqual(out.read_text(), 'sentinel')

    def test_output_overlap(self):
        with tempfile.TemporaryDirectory() as temp:
            with self.assertRaisesRegex(ValueError, 'overlaps'):
                p.fresh_report(Path(temp) / 'report', {}, [temp])
            self.assertFalse((Path(temp) / 'report').exists())

    def test_output_symlink_parent(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'real').mkdir()
            (root / 'link').symlink_to(root / 'real', target_is_directory=True)
            with self.assertRaisesRegex(ValueError, 'Symlink'):
                p.fresh_report(root / 'link/report', {}, [])

    def test_manifest_tamper(self):
        with tempfile.TemporaryDirectory() as temp:
            manifest = Path(temp) / 'manifest'
            manifest.write_text('[]')
            with self.assertRaisesRegex(ValueError, 'manifest digest'):
                p.source_inputs(temp, manifest)

    def test_lock_rejects_missing_integrity(self):
        with self.assertRaisesRegex(ValueError, 'integrity'):
            p.lock_plan({'lockfileVersion': 3, 'packages': {'node_modules/example': {'resolved': 'https://registry.npmjs.org/example'}}})

    @unittest.skipUnless(os.environ.get('STSYNC_UPSTREAM_TREE'), 'STSYNC_UPSTREAM_TREE required for pinned integration')
    def test_pinned_source_missing_archives_deterministic(self):
        source = os.environ['STSYNC_UPSTREAM_TREE']
        manifest = Path(__file__).with_name('source-manifest.json')
        one = p.prepare(source, manifest)
        self.assertEqual(one, p.prepare(source, manifest))
        self.assertEqual(len(one['missingPackagePaths']), 829)
        self.assertEqual(one['uniqueArchives'], 754)
        for key in ('bundleProduced', 'toolchainExecuted', 'runtimeExecuted', 'runtimeClosureComplete', 'productionEnabled'):
            self.assertIs(one[key], False)

    @unittest.skipUnless(os.environ.get('STSYNC_UPSTREAM_TREE'), 'STSYNC_UPSTREAM_TREE required for pinned integration')
    def test_source_tamper_and_symlink(self):
        source = Path(os.environ['STSYNC_UPSTREAM_TREE'])
        manifest = Path(__file__).with_name('source-manifest.json')
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for row in json.loads(manifest.read_text()):
                out = root / row['path']
                out.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source / row['path'], out)
            target = root / 'public/lib.js'
            original = target.read_bytes()
            target.write_bytes(original + b'\n')
            with self.assertRaisesRegex(ValueError, 'Source digest'):
                p.source_inputs(root, manifest)
            target.unlink()
            target.symlink_to(source / 'public/lib.js')
            with self.assertRaisesRegex(ValueError, 'Symlink'):
                p.source_inputs(root, manifest)

if __name__ == '__main__':
    unittest.main(verbosity=2)
