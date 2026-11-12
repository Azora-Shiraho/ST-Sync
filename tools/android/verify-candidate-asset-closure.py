#!/usr/bin/env python3
"""Read-only APK candidate consistency preflight, not runtime or signing proof."""
import argparse
import gzip
import hashlib
import io
import json
from pathlib import Path
import zipfile

LIMIT = 16 * 1024 * 1024

def digest(raw):
    return hashlib.sha256(raw).hexdigest()

def require(value, reason):
    if not value:
        raise ValueError(reason)

def read_zip(raw, limit=LIMIT):
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        rows = archive.infolist()
        require(len(rows) <= 30000, 'archive entry limit')
        names = [row.filename for row in rows]
        require(len(set(names)) == len(names), 'duplicate archive entry')
        require(all(not row.is_dir() and row.file_size <= limit for row in rows), 'invalid archive entry')
        require(sum(row.file_size for row in rows) <= limit, 'expanded archive limit')
        return {row.filename: archive.read(row) for row in rows}

def check(read, expected_baseline):
    baseline_raw = read('candidate-baseline.json')
    require(baseline_raw == expected_baseline, 'candidate baseline differs from expected source')
    baseline = json.loads(baseline_raw)
    metadata = json.loads(read('embedded-components.json'))
    candidate = metadata['candidate']
    require(baseline['status'] == 'offline-candidate-only', 'baseline scope')
    require(candidate['schema'] == 1 and candidate['productionEnabled'] is False and candidate['partialTree'] is True, 'candidate qualification')
    require(candidate['baselineDigest'] == digest(baseline_raw), 'candidate baseline digest')
    require(candidate['upstreamCommit'] == baseline['commit'] == metadata['sourceCommit'], 'candidate upstream identity')
    require(candidate['patchCount'] == len(baseline['patches']) and candidate['outputCount'] == len(baseline['files']), 'candidate counts')
    outputs = {row['path']: row['output_sha256'] for row in baseline['files']}
    require(len(outputs) == len(baseline['files']), 'duplicate candidate path')
    marker = 'OFFLINE_FIXTURE_ONLY.json'
    require(marker not in outputs, 'reserved candidate path')
    expected = dict(outputs, **{marker: candidate['markerDigest']})
    overlay_raw, sources_raw = read('candidate-overlay.zip'), read('candidate-sources.zip')
    require(digest(overlay_raw) == candidate['overlayDigest'] and digest(sources_raw) == candidate['sourcesDigest'], 'candidate archive digest')
    overlay, sources = read_zip(overlay_raw), read_zip(sources_raw)
    require(set(overlay) == set(expected), 'candidate overlay paths')
    require(all(digest(overlay[name]) == value for name, value in expected.items()), 'candidate output digest')
    require(sources['baseline.json'] == baseline_raw and sources[marker] == overlay[marker], 'candidate source identity')
    for patch in baseline['patches']:
        require(digest(sources[patch['path']]) == patch['sha256'], 'candidate patch digest')
    packed = read('diagnostic-runtime-manifest.bin')
    require(len(packed) <= 4 * 1024 * 1024, 'compressed diagnostic manifest limit')
    with gzip.GzipFile(fileobj=io.BytesIO(packed)) as stream:
        raw = stream.read(8 * 1024 * 1024 + 1)
    require(len(raw) <= 8 * 1024 * 1024, 'expanded diagnostic manifest limit')
    manifest = json.loads(raw)
    require(manifest['schema'] == 1 and manifest['upstreamCommit'] == baseline['commit'] and manifest['baselineDigest'] == candidate['baselineDigest'], 'diagnostic manifest identity')
    entries = manifest['files']
    roster = {row['path']: row for row in entries}
    require(len(roster) == len(entries), 'duplicate diagnostic path')
    require(all(isinstance(row['size'], int) and row['size'] >= 0 for row in entries), 'diagnostic sizes')
    require(sum(row['size'] for row in entries) == manifest['totalBytes'], 'diagnostic total size')
    for name, value in expected.items():
        row = roster.get(name)
        require(row is not None and row['sha256'] == value and row['size'] == len(overlay[name]), 'diagnostic candidate output mismatch: ' + name)
    return {'patchCount': len(baseline['patches']), 'outputCount': len(outputs), 'baselineDigest': digest(baseline_raw), 'candidateAssetClosure': True, 'scope': 'candidate-payload-to-diagnostic-manifest', 'runtimeVerified': False, 'productionEligible': False}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--apk', type=Path, required=True)
    parser.add_argument('--baseline', type=Path, required=True)
    args = parser.parse_args()
    with zipfile.ZipFile(args.apk) as apk:
        names = apk.namelist()
        require(len(names) == len(set(names)), 'duplicate APK entry')
        def read(name):
            row = apk.getinfo('assets/' + name)
            require(row.file_size <= LIMIT, 'asset size limit: ' + name)
            return apk.read(row)
        print(json.dumps(check(read, args.baseline.read_bytes()), indent=2))

if __name__ == '__main__':
    main()
