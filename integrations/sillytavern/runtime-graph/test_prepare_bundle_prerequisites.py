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

SAFE_EXTRACTION_SUPPORTED = (
    hasattr(os, 'O_NOFOLLOW') and hasattr(os, 'O_DIRECTORY') and hasattr(os, 'geteuid')
    and all(fn in os.supports_dir_fd for fn in (os.open, os.mkdir, os.stat))
)


def fixture(entries=(), identity=None, root='package'):
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode='w:gz') as archive:
        data = json.dumps(identity or {'name': 'example', 'version': '1.0.0'}).encode()
        metadata = tarfile.TarInfo(root + '/package.json')
        metadata.size = len(data)
        archive.addfile(metadata, io.BytesIO(data))
        for entry in entries:
            name, kind, contents = entry[:3]
            member = tarfile.TarInfo(name)
            member.type = kind
            member.linkname = '/outside' if kind in (tarfile.SYMTYPE, tarfile.LNKTYPE) else ''
            member.size = len(contents) if kind == tarfile.REGTYPE else 0
            for key, value in (entry[3] if len(entry) == 4 else {}).items():
                setattr(member, key, value)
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
    def test_real_audited_alias_archives(self):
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
                self.assertEqual(p.verify_archive(data, row)['coalescedAliasGroups'], 1)
                metadata, entries = p.verified_archive_entries(data, row)
                self.assertEqual(metadata['coalescedAliasGroups'], 1)
                self.assertEqual(sum(entry['path'] == 'dist/index.js' for entry in entries), 1)
        self.assertEqual(matched, blocked)

    def alias_fixture(self, entries=None, spec_changes=None, binding_change=None):
        payload = b'fixed'
        pair = ('package/./dist/index.js', 'package/dist/index.js')
        if entries is None:
            entries = [(name, tarfile.REGTYPE, payload) for name in pair]
        data, row = fixture(entries)
        spec = {'raw_names': pair, 'target': pair[1], 'type': tarfile.REGTYPE,
                'mode': 0o644, 'size': len(payload), 'sha256': hashlib.sha256(payload).hexdigest()}
        spec.update(spec_changes or {})
        key = (row['name'], row['version'], row['integrity'])
        if binding_change:
            key = tuple(binding_change.get(i, value) for i, value in enumerate(key))
        return data, row, key, spec

    def check_alias_fixture(self, *args, **kwargs):
        data, row, key, spec = self.alias_fixture(*args, **kwargs)
        with patch.dict(p.FIXED_PATH_ALIASES, {key: spec}, clear=True):
            return p.verified_archive_entries(data, row)

    def test_exact_alias_plan(self):
        metadata, entries = self.check_alias_fixture()
        self.assertEqual(metadata['coalescedAliasGroups'], 1)
        self.assertEqual(metadata['files'], 2)
        selected = [entry for entry in entries if entry['path'] == 'dist/index.js']
        self.assertEqual(len(selected), 1)
        self.assertEqual(selected[0]['data'], b'fixed')
        self.assertEqual(selected[0]['mode'], 0o644)
        for entry in entries:
            self.assertEqual(p.canonical(entry['path']), entry['path'])

    def test_alias_reverse_order(self):
        pair = [('package/dist/index.js', tarfile.REGTYPE, b'fixed'),
                ('package/./dist/index.js', tarfile.REGTYPE, b'fixed')]
        self.assertEqual(self.check_alias_fixture(pair)[0]['coalescedAliasGroups'], 1)

    def test_alias_requires_both_members(self):
        for name in ('package/./dist/index.js', 'package/dist/index.js'):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, 'alias pair'):
                self.check_alias_fixture([(name, tarfile.REGTYPE, b'fixed')])
        with self.assertRaisesRegex(ValueError, 'alias pair'):
            self.check_alias_fixture([])

    def test_alias_binding_name_version_and_integrity(self):
        for change in ({0: 'wrong'}, {1: '2.0.0'}, {2: 'sha512-wrong'}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, 'Noncanonical'):
                self.check_alias_fixture(binding_change=change)

    def test_alias_rejects_changed_payload_or_metadata(self):
        for changes in ({'mode': 0o755}, {'size': 6}, {'sha256': '0' * 64}, {'type': tarfile.AREGTYPE}):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                self.check_alias_fixture(spec_changes=changes)
        for altered in [('package/./dist/index.js', tarfile.REGTYPE, b'other'),
                        ('package/./dist/index.js', tarfile.REGTYPE, b'fixed', {'mode': 0o755}),
                        ('package/./dist/index.js', tarfile.SYMTYPE, b''),
                        ('package/./dist/index.js', tarfile.LNKTYPE, b'')]:
            with self.subTest(altered=altered), self.assertRaises(ValueError):
                self.check_alias_fixture([altered, ('package/dist/index.js', tarfile.REGTYPE, b'fixed')])

    def test_alias_rejects_any_third_member_or_escape(self):
        pair = [('package/./dist/index.js', tarfile.REGTYPE, b'fixed'),
                ('package/dist/index.js', tarfile.REGTYPE, b'fixed')]
        for name in ('package/./dist/index.js', 'package/dist/index.js', 'package/dist/./index.js',
                     'package/dist/index.js/child', '../escape', '/absolute', 'other/file'):
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.check_alias_fixture(pair + [(name, tarfile.REGTYPE, b'fixed')])

    def test_alias_budget_counts_both_payloads(self):
        data, row, key, spec = self.alias_fixture()
        with patch.dict(p.FIXED_PATH_ALIASES, {key: spec}, clear=True):
            metadata = p.verify_archive(data, row)
            with patch.object(p, 'MAX_UNPACKED', metadata['unpackedBytes'] - 1):
                with self.assertRaisesRegex(ValueError, 'limit'):
                    p.verify_archive(data, row)

    def test_alias_entry_budget_counts_both_members(self):
        data, row, key, spec = self.alias_fixture()
        with patch.dict(p.FIXED_PATH_ALIASES, {key: spec}, clear=True), patch.object(p, 'MAX_ENTRIES', 2):
            with self.assertRaisesRegex(ValueError, 'Too many'):
                p.verify_archive(data, row)

    def test_alias_ancestor_conflict_both_orders(self):
        pair = [('package/./dist/index.js', tarfile.REGTYPE, b'fixed'),
                ('package/dist/index.js', tarfile.REGTYPE, b'fixed')]
        for conflict in [('package/dist', tarfile.REGTYPE, b'ancestor'),
                         ('package/dist/index.js/child', tarfile.REGTYPE, b'child'),
                         ('package/dist/index.js', tarfile.DIRTYPE, b'')]:
            for entries in (pair + [conflict], [conflict] + pair):
                with self.subTest(conflict=conflict, first=entries[0]), self.assertRaises(ValueError):
                    self.check_alias_fixture(entries)

    def test_alias_rejects_link_metadata_and_sparse_type(self):
        pair = [('package/./dist/index.js', tarfile.REGTYPE, b'fixed', {'linkname': 'other'}),
                ('package/dist/index.js', tarfile.REGTYPE, b'fixed')]
        with self.assertRaisesRegex(ValueError, 'special'):
            self.check_alias_fixture(pair)
        with self.assertRaises(ValueError):
            self.check_alias_fixture(spec_changes={'type': tarfile.GNUTYPE_SPARSE})

    @unittest.skipUnless(SAFE_EXTRACTION_SUPPORTED, 'Safe directory-relative extraction is unavailable')
    def test_safe_extract_alias_plan(self):
        data, row, key, spec = self.alias_fixture()
        with tempfile.TemporaryDirectory() as temp, patch.dict(p.FIXED_PATH_ALIASES, {key: spec}, clear=True):
            target = Path(temp) / 'new'
            result = p.extract_verified_archive(data, row, target)
            self.assertEqual(result['coalescedAliasGroups'], 1)
            self.assertEqual((target / 'dist/index.js').read_bytes(), b'fixed')
            self.assertEqual(sorted(str(x.relative_to(target)) for x in target.rglob('*') if x.is_file()),
                             ['dist/index.js', 'package.json'])

    @unittest.skipUnless(SAFE_EXTRACTION_SUPPORTED, 'Safe directory-relative extraction is unavailable')
    def test_extract_rejects_existing_targets(self):
        data, row = fixture()
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'directory').mkdir()
            (root / 'file').write_bytes(b'sentinel')
            (root / 'link').symlink_to(root / 'directory', target_is_directory=True)
            for name in ('directory', 'file', 'link'):
                with self.subTest(name=name), self.assertRaises(FileExistsError):
                    p.extract_verified_archive(data, row, root / name)
            self.assertEqual((root / 'file').read_bytes(), b'sentinel')
            self.assertFalse(list((root / 'directory').iterdir()))

    @unittest.skipUnless(SAFE_EXTRACTION_SUPPORTED, 'Safe directory-relative extraction is unavailable')
    def test_extract_rejects_parent_symlink_before_creation(self):
        data, row = fixture()
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'outside').mkdir()
            (root / 'outside/sentinel').write_bytes(b'kept')
            (root / 'link').symlink_to(root / 'outside', target_is_directory=True)
            with self.assertRaises(OSError):
                p.extract_verified_archive(data, row, root / 'link/new')
            self.assertEqual([x.name for x in (root / 'outside').iterdir()], ['sentinel'])

    def test_extract_rejects_invalid_archive_before_creation(self):
        data, row = fixture([('package/./unsafe', tarfile.REGTYPE, b'bad')])
        with tempfile.TemporaryDirectory() as temp:
            target = Path(temp) / 'new'
            with self.assertRaises(ValueError):
                p.extract_verified_archive(data, row, target)
            self.assertFalse(target.exists())

    @unittest.skipUnless(SAFE_EXTRACTION_SUPPORTED, 'Safe directory-relative extraction is unavailable')
    def test_extract_rejects_directory_symlink_race(self):
        data, row = fixture([('package/dist/file', tarfile.REGTYPE, b'payload')])
        real_mkdir = os.mkdir
        supports = os.supports_dir_fd
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            outside = root / 'outside'
            outside.mkdir()
            (outside / 'sentinel').write_bytes(b'kept')
            def injected(name, mode=0o777, *, dir_fd=None):
                result = real_mkdir(name, mode, dir_fd=dir_fd)
                if name == 'dist' and dir_fd is not None:
                    os.rmdir(name, dir_fd=dir_fd)
                    os.symlink(str(outside), name, dir_fd=dir_fd)
                return result
            with patch.object(os, 'mkdir', injected), patch.object(os, 'supports_dir_fd', supports | {injected}):
                with self.assertRaises(OSError):
                    p.extract_verified_archive(data, row, root / 'new')
            self.assertEqual([x.name for x in outside.iterdir()], ['sentinel'])
            self.assertEqual((outside / 'sentinel').read_bytes(), b'kept')

    @unittest.skipUnless(SAFE_EXTRACTION_SUPPORTED, 'Safe directory-relative extraction is unavailable')
    def test_extract_rejects_existing_directory_race(self):
        data, row = fixture([('package/dist/file', tarfile.REGTYPE, b'payload')])
        real_mkdir = os.mkdir
        supports = os.supports_dir_fd
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            replacement = root / 'replacement'
            replacement.mkdir()
            (replacement / 'unverified.js').write_bytes(b'sentinel')
            def injected(name, mode=0o777, *, dir_fd=None):
                result = real_mkdir(name, mode, dir_fd=dir_fd)
                if name == 'dist' and dir_fd is not None:
                    os.rmdir(name, dir_fd=dir_fd)
                    os.rename(str(replacement), name, dst_dir_fd=dir_fd)
                return result
            with patch.object(os, 'mkdir', injected), patch.object(os, 'supports_dir_fd', supports | {injected}):
                with self.assertRaisesRegex(ValueError, 'not empty'):
                    p.extract_verified_archive(data, row, root / 'new')
            self.assertEqual((root / 'new/dist/unverified.js').read_bytes(), b'sentinel')
            self.assertFalse((root / 'new/dist/file').exists())

    @unittest.skipUnless(SAFE_EXTRACTION_SUPPORTED, 'Safe directory-relative extraction is unavailable')
    def test_extract_rejects_unplanned_file_after_empty_check(self):
        data, row = fixture([('package/owned', tarfile.REGTYPE, b'payload')])
        real_open = os.open
        supports = os.supports_dir_fd
        with tempfile.TemporaryDirectory() as temp:
            target = Path(temp) / 'new'
            def injected(name, flags, mode=0o777, *, dir_fd=None):
                if name == 'owned' and flags & os.O_WRONLY:
                    fd = real_open('unexpected', os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600, dir_fd=dir_fd)
                    os.write(fd, b'sentinel')
                    os.close(fd)
                return real_open(name, flags, mode, dir_fd=dir_fd)
            with patch.object(os, 'open', injected), patch.object(os, 'supports_dir_fd', supports | {injected}):
                with self.assertRaisesRegex(ValueError, 'unexpected entries'):
                    p.extract_verified_archive(data, row, target)
            self.assertEqual((target / 'unexpected').read_bytes(), b'sentinel')

    @unittest.skipUnless(SAFE_EXTRACTION_SUPPORTED, 'Safe directory-relative extraction is unavailable')
    def test_extract_never_overwrites_racing_file(self):
        data, row = fixture([('package/owned', tarfile.REGTYPE, b'payload')])
        real_open = os.open
        supports = os.supports_dir_fd
        with tempfile.TemporaryDirectory() as temp:
            target = Path(temp) / 'new'
            def injected(name, flags, mode=0o777, *, dir_fd=None):
                if name == 'owned' and flags & os.O_WRONLY:
                    fd = real_open(name, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600, dir_fd=dir_fd)
                    os.write(fd, b'sentinel')
                    os.close(fd)
                return real_open(name, flags, mode, dir_fd=dir_fd)
            with patch.object(os, 'open', injected), patch.object(os, 'supports_dir_fd', supports | {injected}):
                with self.assertRaises(FileExistsError):
                    p.extract_verified_archive(data, row, target)
            self.assertEqual((target / 'owned').read_bytes(), b'sentinel')

    @unittest.skipUnless(SAFE_EXTRACTION_SUPPORTED, 'Safe directory-relative extraction is unavailable')
    def test_extract_requires_private_parent(self):
        data, row = fixture()
        with tempfile.TemporaryDirectory() as temp:
            parent = Path(temp) / 'public-parent'
            parent.mkdir(mode=0o755)
            parent.chmod(0o755)
            with self.assertRaisesRegex(ValueError, 'private 0700 parent'):
                p.extract_verified_archive(data, row, parent / 'new')
            self.assertFalse((parent / 'new').exists())

    def test_extract_requires_safe_platform(self):
        data, row = fixture()
        with tempfile.TemporaryDirectory() as temp, patch.object(os, 'supports_dir_fd', set()):
            target = Path(temp) / 'new'
            with self.assertRaisesRegex(ValueError, 'unavailable'):
                p.extract_verified_archive(data, row, target)
            self.assertFalse(target.exists())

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
