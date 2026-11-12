import gzip
import importlib.util
import io
import json
from pathlib import Path
import unittest
import zipfile

spec = importlib.util.spec_from_file_location('closure', Path(__file__).with_name('verify-candidate-asset-closure.py'))
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

def encoded(value):
    return json.dumps(value).encode()

def zipped(entries):
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, 'w') as archive:
        for name, raw in entries.items():
            archive.writestr(name, raw)
    return stream.getvalue()

class ClosureTests(unittest.TestCase):
    def setUp(self):
        h = module.digest
        self.overlay = {'src/a.js': b'fixed', 'OFFLINE_FIXTURE_ONLY.json': b'{}'}
        self.baseline = encoded({'status':'offline-candidate-only','commit':'pinned','patches':[{'path':'patches/a.patch','sha256':h(b'patch')}], 'files':[{'path':'src/a.js','output_sha256':h(b'fixed')}]})
        self.assets = {'candidate-baseline.json':self.baseline, 'candidate-overlay.zip':zipped(self.overlay), 'candidate-sources.zip':zipped({'baseline.json':self.baseline,'OFFLINE_FIXTURE_ONLY.json':b'{}','patches/a.patch':b'patch'})}
        self.meta = {'sourceCommit':'pinned','candidate':{'schema':1,'productionEnabled':False,'partialTree':True,'baselineDigest':h(self.baseline),'upstreamCommit':'pinned','patchCount':1,'outputCount':1,'markerDigest':h(b'{}'),'overlayDigest':h(self.assets['candidate-overlay.zip']),'sourcesDigest':h(self.assets['candidate-sources.zip'])}}
        self.manifest = {'schema':1,'upstreamCommit':'pinned','baselineDigest':h(self.baseline),'files':[{'path':name,'size':len(raw),'sha256':h(raw)} for name,raw in self.overlay.items()],'totalBytes':7}
    def run_check(self):
        self.assets['embedded-components.json'] = encoded(self.meta)
        self.assets['diagnostic-runtime-manifest.bin'] = gzip.compress(encoded(self.manifest))
        return module.check(self.assets.__getitem__, self.baseline)
    def test_valid_never_grants_runtime_or_production(self):
        result = self.run_check()
        self.assertTrue(result['candidateAssetClosure'])
        self.assertFalse(result['runtimeVerified'])
        self.assertFalse(result['productionEligible'])
    def test_stale_baseline(self):
        self.assets['candidate-baseline.json'] = b'old'
        with self.assertRaisesRegex(ValueError, 'differs'): self.run_check()
    def test_stale_counts(self):
        self.meta['candidate']['patchCount'] = 0
        with self.assertRaisesRegex(ValueError, 'counts'): self.run_check()
    def test_stale_diagnostic_manifest(self):
        self.manifest['baselineDigest'] = 'old'
        with self.assertRaisesRegex(ValueError, 'manifest identity'): self.run_check()
    def test_stale_diagnostic_output(self):
        self.manifest['files'][0]['sha256'] = 'old'
        with self.assertRaisesRegex(ValueError, 'output mismatch'): self.run_check()
    def test_missing_diagnostic_output(self):
        self.manifest['files'].pop(0);self.manifest['totalBytes'] = 2
        with self.assertRaisesRegex(ValueError, 'output mismatch'): self.run_check()
    def test_duplicate_diagnostic_path(self):
        self.manifest['files'].append(self.manifest['files'][0])
        with self.assertRaisesRegex(ValueError, 'duplicate diagnostic'): self.run_check()
    def test_wrong_diagnostic_size(self):
        self.manifest['files'][0]['size'] += 1;self.manifest['totalBytes'] += 1
        with self.assertRaisesRegex(ValueError, 'output mismatch'): self.run_check()
    def test_tampered_archive(self):
        self.assets['candidate-overlay.zip'] += b'changed'
        with self.assertRaisesRegex(ValueError, 'archive digest'): self.run_check()
    def test_production_claim_rejected(self):
        self.meta['candidate']['productionEnabled'] = True
        with self.assertRaisesRegex(ValueError, 'qualification'): self.run_check()
    def test_extra_overlay_even_with_matching_archive_digest(self):
        self.overlay['extra'] = b'x';raw = zipped(self.overlay)
        self.assets['candidate-overlay.zip'] = raw;self.meta['candidate']['overlayDigest'] = module.digest(raw)
        with self.assertRaisesRegex(ValueError, 'overlay paths'): self.run_check()
    def test_source_patch_tamper_even_with_matching_archive_digest(self):
        raw = zipped({'baseline.json':self.baseline,'OFFLINE_FIXTURE_ONLY.json':b'{}','patches/a.patch':b'bad'})
        self.assets['candidate-sources.zip'] = raw;self.meta['candidate']['sourcesDigest'] = module.digest(raw)
        with self.assertRaisesRegex(ValueError, 'patch digest'): self.run_check()

if __name__ == '__main__': unittest.main()
