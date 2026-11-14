"""Small synthetic package checks; no real binaries are executed or packaged."""
import argparse
import hashlib
import json
from pathlib import Path
import tempfile
import unittest
import zipfile

import create_windows_beta_variants as package
from create_windows_variants import REPO, digest


class VariantTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='variant-test-', dir=REPO / 'build')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.source = self.root / 'source.zip'
        self.commit = '1' * 40
        self.app, self.helper = b'synthetic-app', b'synthetic-helper'
        self.args = argparse.Namespace(version='0.2.0-beta.1', source=str(self.source),
            output=str(self.root/'output'), code_commit=self.commit,
            exe_sha256=hashlib.sha256(self.app).hexdigest(),
            helper_sha256=hashlib.sha256(self.helper).hexdigest(),
            source_provenance=None, source_provenance_sha256=None)
        materials = self.root/'materials.json'
        materials.write_text(json.dumps({'files': [], 'releaseNotes': 'ST-Sync/docs/release.md'}))
        self.args.materials=str(materials)
        self.args.materials_sha256=digest(materials)
        self.write_source()

    def write_source(self, commit=True):
        files = {name: b'synthetic-component' for name in package.REQUIRED}
        files[package.APP]=self.app
        files[package.HELPER]=self.helper
        files['ST-Sync/docs/release.md']=b'Isolated fixture only.'
        for index in range(10):
            files[f'ST-Sync/licenses/Qt/fixture-{index}.txt']=b'fixture-license'
        inventory=dict(version=self.args.version, components=[
            dict(name=name.split('/')[-1], bytes=len(files[name]), sha256=hashlib.sha256(files[name]).hexdigest())
            for name in (package.APP, package.HELPER)])
        if commit:
            inventory['codeCommit']=self.commit
        files['ST-Sync/capture-components.json']=json.dumps(inventory).encode()
        with zipfile.ZipFile(self.source,'w') as archive:
            for name,data in files.items():
                archive.writestr(name,data)
        self.args.source_sha256=digest(self.source)

    def test_two_variants_preserve_binaries_and_runtime_difference(self):
        variants=package.build(self.args)
        self.assertEqual(len(variants),2)
        for variant in variants:
            with zipfile.ZipFile(Path(self.args.output)/variant['path']) as archive:
                self.assertEqual(archive.read(package.APP),self.app)
                self.assertEqual(archive.read(package.HELPER),self.helper)
                self.assertIn('ST-Sync/Qt6Core.dll',archive.namelist())
                self.assertEqual('ST-Sync/runtime/nodejs/node.exe' in archive.namelist(),variant['includesNode'])
                self.assertEqual(json.loads(archive.read('ST-Sync/package-info.json'))['codeCommit'],self.commit)
        self.assertEqual(digest(self.source),self.args.source_sha256)
        self.assertTrue((Path(self.args.output)/'SHA256SUMS.txt').is_file())

    def test_wrong_source_binary_and_commit_rejected_before_output(self):
        for key in ('source_sha256','exe_sha256','helper_sha256','code_commit'):
            original=getattr(self.args,key)
            setattr(self.args,key,'0'*len(original))
            with self.assertRaises(ValueError):
                package.build(self.args)
            self.assertFalse(Path(self.args.output).exists())
            setattr(self.args,key,original)

    def test_missing_commit_requires_pinned_external_attestation(self):
        self.write_source(commit=False)
        with self.assertRaises(ValueError):
            package.build(self.args)
        proof=self.root/'provenance.json'
        proof.write_text(json.dumps(dict(codeCommit=self.commit, sourceArchiveSha256=self.args.source_sha256,
            executableSha256=self.args.exe_sha256, helperSha256=self.args.helper_sha256)))
        self.args.source_provenance=str(proof)
        self.args.source_provenance_sha256=digest(proof)
        variants=package.build(self.args)
        self.assertTrue(all(v['codeCommitProvenance']=='external-build-attestation' for v in variants))


if __name__ == '__main__':
    unittest.main()
