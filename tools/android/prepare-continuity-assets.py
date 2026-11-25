#!/usr/bin/env python3
"""Package the fixed offline-qualified candidate for Android; never upgrade its gates.

Requires a fresh output directory and an unmodified pinned upstream tree. Output is
an overlay, the exact baseline, corresponding patch/input sources, and metadata.
It does not enable any offline runtime switch or production capability.
"""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import zipfile

BASELINE = 'c627f8783b22c87e77c922b09560b9a28f2401ad0ca8dd852f8e83462508bf3e'
MARKER = 'b9fc2007e6cf0b210267e42c9fdc142690b0fbc3397ae3cb936d4731543c0bf6'
COMMIT = '82b64a45c34facbc98ff4b9f33c067d3ccab6a17'
PATCH_COUNT = 48
OUTPUT_COUNT = 79
ROOT = Path(__file__).resolve().parents[2]

def digest(raw):
    return hashlib.sha256(raw).hexdigest()

def pack(path, entries):
    with zipfile.ZipFile(path, 'x', zipfile.ZIP_DEFLATED) as archive:
        for name, raw in sorted(entries.items()):
            info = zipfile.ZipInfo(name, (2026, 11, 12, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            archive.writestr(info, raw)

def prepare(source, output):
    integration = ROOT / 'integrations/sillytavern'
    android = integration / 'android-1.19.1'
    raw = (android / 'baseline.json').read_bytes()
    if digest(raw) != BASELINE:
        raise ValueError('Candidate baseline changed; explicit requalification required')
    baseline = json.loads(raw)
    if (baseline['commit'] != COMMIT or len(baseline['patches']) != PATCH_COUNT or
            len(baseline['files']) != OUTPUT_COUNT or baseline['status'] != 'offline-candidate-only'):
        raise ValueError('Unexpected candidate scope')
    output = Path(output).absolute()
    if output.exists() or output.is_symlink():
        raise ValueError('Output must be new')
    source = Path(source).resolve(strict=True)
    if source == output or source in output.parents or output in source.parents:
        raise ValueError('Source and output must be disjoint')
    spec = importlib.util.spec_from_file_location('prepare_candidate', integration / 'prepare_candidate.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    with tempfile.TemporaryDirectory(prefix='stsync-candidate-') as temporary:
        candidate = Path(temporary) / 'candidate'
        module.prepare(source, candidate, manifest_root=android)
        marker = (candidate / 'OFFLINE_FIXTURE_ONLY.json').read_bytes()
        if digest(marker) != MARKER:
            raise ValueError('Candidate qualification marker changed')
        entries = {item['path']: (candidate / item['path']).read_bytes() for item in baseline['files']}
        entries['OFFLINE_FIXTURE_ONLY.json'] = marker
        sources = {'baseline.json': raw, 'OFFLINE_FIXTURE_ONLY.json': marker}
        for name in ['LICENSE-AGPL-3.0.txt', 'prepare_candidate.py']:
            sources[name] = (integration / name).read_bytes()
        sources['README.md'] = (android / 'README.md').read_bytes()
        for item in baseline['patches']:
            override = android / item['path']
            data = (override if override.is_file() else integration / item['path']).read_bytes()
            if digest(data) != item['sha256']:
                raise ValueError('Patch changed')
            sources[item['path']] = data
        for item in baseline['files']:
            if item['input_sha256'] is not None:
                data = (source / item['path']).read_bytes()
                if digest(data) != item['input_sha256']:
                    raise ValueError('Input changed during packaging')
                sources['upstream/' + item['path']] = data
        sources['ANDROID-CANDIDATE-NOTICE.txt'] = (
            'SillyTavern modified-source candidate, upstream ' + COMMIT + '\n'
            f'{PATCH_COUNT} patches; {OUTPUT_COUNT} output files. Modification date: 2026-11-25.\n'
            'Upstream and derived modifications retain AGPL-3.0; see included license.\n'
            'Original fixed inputs and all patches are included. Output is in candidate-overlay.zip.\n'
            'Source: https://github.com/SillyTavern/SillyTavern/tree/' + COMMIT + '\n'
            'Offline-qualified only: production_enabled=false, partial_tree=true.\n'
            'Packaging does not grant source/export/bootstrap eligibility or enable continuity.\n'
        ).encode()
        output.mkdir(parents=True)
        (output / 'candidate-baseline.json').write_bytes(raw)
        pack(output / 'candidate-overlay.zip', entries)
        pack(output / 'candidate-sources.zip', sources)
        metadata = {'schema': 1, 'baselineDigest': BASELINE, 'markerDigest': MARKER,
                    'upstreamCommit': COMMIT, 'patchCount': PATCH_COUNT, 'outputCount': OUTPUT_COUNT,
                    'productionEnabled': False, 'partialTree': True,
                    'overlayDigest': digest((output / 'candidate-overlay.zip').read_bytes()),
                    'sourcesDigest': digest((output / 'candidate-sources.zip').read_bytes())}
        (output / 'candidate-manifest.json').write_text(json.dumps(metadata, indent=2) + '\n')
        return metadata

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-tree', type=Path, required=True)
    parser.add_argument('--output-dir', type=Path, required=True)
    args = parser.parse_args()
    prepare(args.source_tree, args.output_dir)
