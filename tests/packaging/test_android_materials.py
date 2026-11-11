"""Offline tests for full/download APK source material inventories."""
import hashlib
import io
import json
import subprocess
import sys
import tarfile
import tempfile
from types import SimpleNamespace
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'packaging/scripts'))
import collect_android_license_materials as materials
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


class AndroidMaterialIdentityTests(unittest.TestCase):
    def identity(self, output):
        with patch.object(materials.subprocess, 'run', return_value=subprocess.CompletedProcess(
                [], 0, stdout=output)) as run:
            identity = materials.apk_identity(Path('candidate.apk'), Path('sdk/aapt'))
            self.assertEqual(run.call_args.args[0], ['sdk/aapt', 'dump', 'badging', 'candidate.apk'])
            return identity

    def test_actual_apk_identity_sets_filename_and_manifest(self):
        identity = self.identity("package: name='stsync.android' versionCode='8' versionName='0.1.2-alpha.1' platformBuildVersionName='15'\n")
        metadata = materials.candidate_metadata(identity, 'b' * 64, 'a' * 40)
        self.assertEqual(metadata['versionCode'], 8)
        self.assertEqual(metadata['versionName'], '0.1.2-alpha.1')
        self.assertEqual(metadata['packageName'], 'stsync.android')
        self.assertEqual(metadata['sourceCommit'], 'a' * 40)
        self.assertEqual(metadata['apkSha256'], 'b' * 64)
        self.assertEqual(materials.material_filename(identity),
                         'ST-Sync-0.1.2-alpha.1-code8-Android-source-and-notices.zip')
        self.assertFalse(metadata['dependencyMaterials']['verifiedForCandidate'])
        self.assertFalse(metadata['dependencyMaterials']['completeCorrespondingSourceVerified'])
        self.assertIn('not independently verified', metadata['apkSourceBinding'])

    def test_no_identity_or_duplicate_package_rejected(self):
        line = "package: name='stsync.android' versionCode='3' versionName='0.1.1'\n"
        for text in ('', 'application-label: ST-Sync\n', line * 2):
            with self.subTest(text=text), self.assertRaises(ValueError):
                self.identity(text)

    def test_invalid_identity_rejected(self):
        cases = [
            "name='stsync.android' versionCode='0' versionName='0.1.1'",
            "name='stsync.android' versionCode='-3' versionName='0.1.1'",
            "name='stsync.android' versionCode='2100000001' versionName='0.1.1'",
            "name='stsync.android' versionCode='03' versionName='0.1.1'",
            "name='stsync.android' versionCode='3' versionName='../old'",
            "name='stsync.android' versionCode='3' versionName='a/b'",
            "name='stsync.android' versionCode='3' versionName=''",
            "name='../app' versionCode='3' versionName='0.1.1'",
            "name='stsync.android' versionCode='3'",
            "name='stsync.android' versionCode='3' versionCode='4' versionName='0.1.1'",
        ]
        for text in cases:
            with self.subTest(text=text), self.assertRaises(ValueError):
                self.identity('package: ' + text)

    def test_aapt_failure_is_not_replaced_with_defaults(self):
        with patch.object(materials.subprocess, 'run', side_effect=subprocess.CalledProcessError(1, 'aapt')):
            with self.assertRaises(subprocess.CalledProcessError):
                materials.apk_identity(Path('candidate.apk'), Path('sdk/aapt'))

    def test_old_implicit_cli_identity_is_rejected(self):
        with patch('sys.stderr', new=io.StringIO()), self.assertRaises(SystemExit) as error:
            materials.argument_parser().parse_args([])
        self.assertEqual(error.exception.code, 2)

    def test_explicit_cli_identity_is_required(self):
        argv = ['--apk', 'build/new.apk', '--apk-sha256', 'a' * 64,
                '--source-commit', 'b' * 40, '--output', 'build/new-materials', '--aapt', 'sdk/aapt']
        args = materials.argument_parser().parse_args(argv)
        self.assertEqual(args.source_commit, 'b' * 40)
        self.assertEqual(args.aapt, 'sdk/aapt')


class AndroidMaterialSourceTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.repo = Path(self.temp.name)
        self.git('init', '-q')
        self.git('config', 'user.name', 'Offline Fixture')
        self.git('config', 'user.email', 'fixture@example.invalid')
        self.paths = []
        for source in materials.SOURCE_PATHS:
            target = self.repo / source
            if source in ('CMakeLists.txt', 'CMakePresets.json', 'LICENSE', 'NOTICE'):
                target.parent.mkdir(parents=True, exist_ok=True)
            else:
                target.mkdir(parents=True, exist_ok=True)
                target /= 'fixture.txt'
            target.write_text('first snapshot: ' + source, encoding='utf-8')
            self.paths.append(target.relative_to(self.repo).as_posix())
        self.git('add', '.')
        self.git('commit', '-qm', 'Fixture snapshot')
        self.commit = self.git('rev-parse', 'HEAD').strip()

    def git(self, *args):
        return subprocess.run(['git', *args], cwd=self.repo, check=True, capture_output=True,
                              text=True, encoding='utf-8').stdout

    def test_full_commit_is_validated_and_archived_not_head_or_worktree(self):
        material = self.repo / 'material/fixture.txt'
        material.write_text('later committed content', encoding='utf-8')
        (self.repo / 'LICENSE').write_text('later license', encoding='utf-8')
        self.git('add', '.')
        self.git('commit', '-qm', 'Later fixture snapshot')
        material.write_text('uncommitted content', encoding='utf-8')
        (self.repo / 'NOTICE').write_text('dirty notice', encoding='utf-8')
        commit = materials.validate_source_commit(self.repo, self.commit)
        target = self.repo / 'source.tar'
        materials.archive_project_sources(self.repo, commit, target)
        with tarfile.open(target) as archive:
            names = archive.getnames()
            self.assertTrue(set(self.paths).issubset(names))
            self.assertIn('material/fixture.txt', names)
            self.assertIn('tests/fixtures/fixture.txt', names)
            self.assertIn('cmake/fixture.txt', names)
            self.assertEqual(archive.extractfile('material/fixture.txt').read(), b'first snapshot: material')
            self.assertEqual(archive.pax_headers['comment'], self.commit)
        metadata = materials.candidate_metadata(
            dict(packageName='stsync.android', versionName='0.1.2-alpha.1', versionCode=9),
            'c' * 64, commit)
        self.assertEqual(metadata['sourceCommit'], archive.pax_headers['comment'])
        self.assertIn('material', metadata['sourcePaths'])
        self.assertIn('tests/fixtures', metadata['sourcePaths'])
        materials.copy_project_licenses(self.repo, commit, self.repo / 'sidecars')
        self.assertEqual((self.repo / 'sidecars/LICENSE').read_bytes(), b'first snapshot: LICENSE')
        self.assertEqual((self.repo / 'sidecars/NOTICE').read_bytes(), b'first snapshot: NOTICE')

    def test_collector_writes_candidate_manifest_and_source_bundle(self):
        # Historical dependency bytes and the SDK metadata adapter are synthetic;
        # APK hashing, embedded ZIP inspection, Git archiving and output ZIPs are real.
        closure = self.repo / 'build/evidence/license-closure-20261103'
        draft = self.repo / 'build/evidence/third-party-notices-draft-20261103'
        sources = closure / 'supplemental/android-sources'
        sources.mkdir(parents=True)
        for index in range(56):
            with zipfile.ZipFile(sources / f'{index}-sources.jar', 'w') as archive:
                archive.writestr('fixture.txt', 'synthetic source')
        artifact = self.repo / 'build/runtime-fixture.bin'
        artifact.write_bytes(b'synthetic runtime')
        inventory = [dict(file=str(artifact), sha256=materials.digest(artifact),
                          group='fixture', name=f'library-{i}', version='1') for i in range(57)]
        (closure / 'android-runtime-license-inventory.json').write_text(json.dumps(inventory), encoding='utf-8')
        fixture_files = (
            'downloads/mobile-recipe-d4aedf536d.tar.gz', 'supplemental/node-source.tar.xz',
            'supplemental/node-SHASUMS256.txt', 'android-source-copyrights.json',
            'mobile-binary-binding.json', 'mobile-recipe-binding.json',
        )
        for name in fixture_files:
            target = closure / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text('historical fixture', encoding='utf-8')
        for group in ('android-npm', 'NDK-r27', 'nodejs-mobile'):
            directory = draft / 'licenses' / group
            directory.mkdir(parents=True)
            (directory / 'LICENSE').write_text('synthetic notice', encoding='utf-8')
        (draft / 'javascript-package-metadata.json').write_text('[]', encoding='utf-8')
        apk = self.repo / 'build/misleading-code3.apk'
        npm = b'new npm archive'
        with zipfile.ZipFile(apk, 'w') as archive:
            archive.writestr('assets/npm.zip', npm)
            archive.writestr('assets/embedded-components.json', json.dumps(dict(
                distribution='download', bundleDigest='', npmDigest=hashlib.sha256(npm).hexdigest())))
            for abi in ('arm64-v8a', 'x86_64'):
                archive.writestr(f'lib/{abi}/libc++_shared.so', b'synthetic native library')
        apk_hash = materials.digest(apk)
        output = self.repo / 'build/materials'
        real_digest = materials.digest
        def fixture_digest(path):
            if path == closure / 'downloads/mobile-recipe-d4aedf536d.tar.gz':
                return '5a8c112e3077f3c78fed6559178c732c7f1660ef3338c7b64588c09ef9386b9b'
            if path == closure / 'supplemental/node-source.tar.xz':
                return '4f5379796280cdaeb0c2f358fd04b6a16cc4fb7dfa83b5a8c91a9d963b435231'
            if str(path).startswith('D:/Android/Sdk/ndk/'):
                return 'd' * 64
            return real_digest(path)
        real_run = materials.subprocess.run
        def fixture_run(argv, **kwargs):
            if argv[0] == 'synthetic-aapt':
                return subprocess.CompletedProcess(argv, 0, stdout=(
                    "package: name='stsync.android' versionCode='11' versionName='0.1.2-alpha.1'\n"))
            return real_run(argv, **kwargs)
        args = SimpleNamespace(apk=str(apk), output=str(output), apk_sha256=apk_hash,
                               source_commit=self.commit, aapt='synthetic-aapt')
        (self.repo / 'LICENSE').write_text('dirty unrelated license', encoding='utf-8')
        with patch.object(materials, 'REPO', self.repo), \
                patch.object(materials, 'isolated', side_effect=Path), \
                patch.object(materials, 'digest', side_effect=fixture_digest), \
                patch.object(materials.subprocess, 'run', side_effect=fixture_run), \
                patch('sys.stdout', new=io.StringIO()):
            materials.collect(args)
        bundle = output / 'ST-Sync-0.1.2-alpha.1-code11-Android-source-and-notices.zip'
        self.assertTrue(bundle.is_file())
        with zipfile.ZipFile(bundle) as archive:
            self.assertIsNone(archive.testzip())
            manifest = json.loads(archive.read('materials-manifest.json'))
            self.assertEqual(manifest['sourceCommit'], self.commit)
            self.assertEqual(manifest['versionCode'], 11)
            self.assertEqual(manifest['versionName'], '0.1.2-alpha.1')
            self.assertEqual(manifest['apkSha256'], apk_hash)
            self.assertFalse(manifest['dependencyMaterials']['verifiedForCandidate'])
            self.assertEqual(archive.read('project/LICENSE'), b'first snapshot: LICENSE')
            with tarfile.open(fileobj=io.BytesIO(archive.read(
                    f'sources/stsync-android-{self.commit}.tar'))) as source:
                self.assertEqual(source.pax_headers['comment'], self.commit)
                self.assertIn('material/fixture.txt', source.getnames())
                self.assertIn('tests/fixtures/fixture.txt', source.getnames())
            for row in manifest['files']:
                self.assertEqual(hashlib.sha256(archive.read(row['path'])).hexdigest(), row['sha256'])
        receipt = json.loads((output / 'bundle-receipt.json').read_text(encoding='utf-8'))
        self.assertEqual(receipt['sha256'], real_digest(bundle))
        self.assertEqual(real_digest(apk), apk_hash)

    def test_short_sha_and_moving_refs_rejected(self):
        for value in ('HEAD', 'main', self.commit[:7], '0' * 39, '--help'):
            with self.subTest(value=value), self.assertRaises(ValueError):
                materials.validate_source_commit(self.repo, value)

    def test_unknown_full_commit_rejected(self):
        with self.assertRaises(subprocess.CalledProcessError):
            materials.validate_source_commit(self.repo, '0' * 40)

    def test_annotated_tag_object_is_not_a_commit(self):
        self.git('tag', '-a', 'fixture-tag', '-m', 'Fixture tag')
        tag = self.git('rev-parse', 'fixture-tag').strip()
        with self.assertRaises(ValueError):
            materials.validate_source_commit(self.repo, tag)

    def test_missing_required_source_path_rejected(self):
        self.git('rm', '-r', 'material')
        self.git('commit', '-qm', 'Incomplete fixture')
        with self.assertRaises(subprocess.CalledProcessError):
            materials.validate_source_commit(self.repo, self.git('rev-parse', 'HEAD').strip())

    def test_android_native_and_asset_inputs_are_covered(self):
        repo = Path(__file__).resolve().parents[2]
        native = (repo / 'apps/android/app/src/main/cpp/CMakeLists.txt').read_text(encoding='utf-8')
        for name in ('core', 'protocol', 'material', 'jni'):
            self.assertIn('${STSYNC_REPO_ROOT}/' + name, native)
            self.assertIn(name, materials.SOURCE_PATHS)
        gradle = (repo / 'apps/android/app/build.gradle.kts').read_text(encoding='utf-8')
        self.assertIn('assets.srcDir("${rootProject.projectDir}/../../tests/fixtures")', gradle)
        self.assertIn('tests/fixtures', materials.SOURCE_PATHS)

if __name__ == '__main__': unittest.main()
