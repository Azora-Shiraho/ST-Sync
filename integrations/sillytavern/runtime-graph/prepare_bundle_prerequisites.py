#!/usr/bin/env python3
"""Offline archive/source preflight only. Never install, execute packages or claim a bundle."""
import argparse
import base64
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import stat
import sys
import tarfile

COMMIT = '06bde939fb1e9c4c8d8641d810f0a916b5bce127'
MANIFEST_SHA256 = 'be8b6ffced2a2c3932a2a3dd7ba787e3c2e783c5a26da35cecad7a76b9091bf6'
MAX_ARCHIVE = 128 * 1024 * 1024
MAX_UNPACKED = 512 * 1024 * 1024


def require(condition, message):
    if not condition:
        raise ValueError(message)


def canonical(name):
    require(isinstance(name, str) and name and not re.search(r'[\\\x00-\x1f\x7f:?#%]', name), 'Unsafe path')
    require(not name.startswith('/') and all(p not in ('', '.', '..') for p in name.split('/')), 'Noncanonical path')
    return name


def checked(path, directory=False):
    # Explicitly reject symlinks in every existing ancestor, including the root argument.
    path = Path(os.path.abspath(path))
    for component in reversed((path, *path.parents)):
        mode = component.lstat().st_mode
        require(not stat.S_ISLNK(mode), 'Symlink forbidden: ' + str(component))
    mode = path.stat().st_mode
    require(stat.S_ISDIR(mode) if directory else stat.S_ISREG(mode), 'Wrong file type: ' + str(path))
    return path


def read_file(path, limit=MAX_ARCHIVE):
    path = checked(path)
    require(path.stat().st_size <= limit, 'File exceeds limit')
    with path.open('rb') as stream:
        data = stream.read(limit + 1)
    require(len(data) <= limit, 'File exceeds limit')
    return data


def source_inputs(root, manifest_path):
    root = checked(root, True)
    raw = read_file(manifest_path)
    require(hashlib.sha256(raw).hexdigest() == MANIFEST_SHA256, 'Pinned manifest digest mismatch')
    rows = json.loads(raw)
    require(len(rows) == 204, 'Source count mismatch')
    selected = {}
    for row in rows:
        name = canonical(row['path'])
        require(row['url'] == f'https://github.com/SillyTavern/SillyTavern/blob/{COMMIT}/{name}', 'Source URL mismatch')
        data = read_file(root / name)
        require(len(data) == row['bytes'] and hashlib.sha256(data).hexdigest() == row['sha256'], 'Source digest mismatch: ' + name)
        require(hashlib.sha1(b'blob ' + str(len(data)).encode() + b'\0' + data).hexdigest() == row['git_blob_sha'], 'Git identity mismatch')
        if name in ('package-lock.json', 'package.json'):
            selected[name] = json.loads(data)
    require(selected['package.json']['version'] == '1.19.0', 'Unexpected application version')
    return selected['package-lock.json']


def lock_plan(lock):
    require(lock['lockfileVersion'] == 3, 'Unexpected lock version')
    plan = []
    for name, row in sorted(lock['packages'].items()):
        if not name:
            continue
        canonical(name)
        require(name.startswith('node_modules/'), 'Unexpected lock path')
        require(not row.get('link'), 'Linked package forbidden')
        require(row.get('resolved', '').startswith('https://registry.npmjs.org/'), 'Nonregistry dependency')
        integrity = row.get('integrity', '')
        require(re.fullmatch(r'sha512-[A-Za-z0-9+/]{86}==', integrity), 'Unsupported integrity')
        digest = base64.b64decode(integrity[7:], validate=True)
        require(len(digest) == 64, 'Bad integrity length')
        package_name = row.get('name') or name.rsplit('node_modules/', 1)[1]
        plan.append({'path': name, 'name': package_name, 'version': row['version'],
                     'resolved': row['resolved'], 'integrity': integrity,
                     'archive': digest.hex() + '.tgz'})
    return plan


def verify_archive(data, row):
    require(len(data) <= MAX_ARCHIVE, 'Archive exceeds limit')
    actual = 'sha512-' + base64.b64encode(hashlib.sha512(data).digest()).decode()
    require(actual == row['integrity'], 'Archive integrity mismatch: ' + row['path'])
    total = 0
    seen = set()
    files = set()
    directories = set()
    package = None
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as archive:
        for member in archive:
            require(len(seen) < 50000, 'Too many archive entries')
            name = canonical(member.name.rstrip('/') if member.isdir() else member.name)
            require(name == 'package' or name.startswith('package/'), 'Archive prefix escape')
            require(name not in seen, 'Duplicate archive path')
            seen.add(name)
            require(member.isdir() or member.isfile(), 'Archive special file/link forbidden')
            require(not member.mode & 0o6000, 'Archive set-id bits forbidden')
            ancestors = list(PurePosixPath(name).parents)[:-1]
            require(not any(str(p) in files for p in ancestors), 'Archive file/directory conflict')
            directories.update(str(p) for p in ancestors)
            if member.isfile():
                require(name not in directories, 'Archive file/directory conflict')
                files.add(name)
                total += member.size
                require(0 <= member.size and total <= MAX_UNPACKED, 'Expanded archive exceeds limit')
                # Consume every payload to detect truncation before accepting metadata.
                stream = archive.extractfile(member)
                length = 0
                chunks = []
                if name == 'package/package.json':
                    require(member.size < 1024 * 1024, 'Package metadata exceeds limit')
                while True:
                    chunk = stream.read(65536)
                    if not chunk:
                        break
                    length += len(chunk)
                    if name == 'package/package.json':
                        chunks.append(chunk)
                require(length == member.size, 'Truncated archive file')
                if name == 'package/package.json':
                    package = json.loads(b''.join(chunks))
            else:
                directories.add(name)
    require(package is not None, 'Package metadata missing')
    require(package.get('name') == row['name'] and package.get('version') == row['version'], 'Package identity mismatch')
    return {'files': len(files), 'unpackedBytes': total}


def fresh_report(output, report, protected):
    output = Path(os.path.abspath(output))
    checked(output.parent, True)
    for root in protected:
        root = Path(os.path.abspath(root))
        require(output != root and root not in output.parents, 'Output overlaps protected input')
    with output.open('x', encoding='utf-8') as stream:
        json.dump(report, stream, ensure_ascii=False, sort_keys=True, indent=2)
        stream.write('\n')


def prepare(source, manifest, archives=None):
    plan = lock_plan(source_inputs(source, manifest))
    require(len(plan) == 829, 'Pinned lock package count mismatch')
    archive_root = checked(archives, True) if archives else None
    verified, missing = [], []
    for row in plan:
        candidate = archive_root / row['archive'] if archive_root else None
        if candidate is None or not os.path.lexists(candidate):
            missing.append(row['path'])
        else:
            metadata = verify_archive(read_file(candidate), row)
            verified.append({'path': row['path'], **metadata})
    return {'schemaVersion': 1, 'commit': COMMIT, 'applicationVersion': '1.19.0',
            'verifiedSourceFiles': 204, 'scope': 'conservative-full-lock-archive-preflight',
            'lockedPackagePaths': len(plan), 'uniqueArchives': len({r['archive'] for r in plan}),
            'plan': plan, 'verifiedArchives': verified, 'missingPackagePaths': missing,
            'status': 'missing-archives' if missing else 'archives-verified-build-not-performed',
            'blockers': ['No verified installed dependency tree or actual webpack toolchain execution.',
                         'Source manifest covers 204 files, not a complete official build checkout.',
                         'Official config/server utility import closure must be verified before executing the unchanged config.',
                         'Archive readiness does not validate peer/platform/native/postinstall behavior.',
                         'Generated bundle, output graph and browser execution remain unverified.'],
            'bundleProduced': False, 'toolchainExecuted': False, 'runtimeExecuted': False,
            'runtimeClosureComplete': False, 'productionEnabled': False}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', required=True)
    parser.add_argument('--manifest', default=str(Path(__file__).with_name('source-manifest.json')))
    parser.add_argument('--archives', help='Existing offline tgz directory; filenames are SHA-512 hex plus .tgz')
    parser.add_argument('--report', required=True, help='New file outside all input trees; existing parent required')
    args = parser.parse_args()
    protected = [args.source, args.manifest] + ([args.archives] if args.archives else [])
    report = prepare(args.source, args.manifest, args.archives)
    fresh_report(args.report, report, protected)
    print(json.dumps({k: report[k] for k in ('status', 'lockedPackagePaths', 'uniqueArchives', 'bundleProduced')}))
    return 2 if report['missingPackagePaths'] else 3

if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, OSError, KeyError, tarfile.TarError) as error:
        print('Prerequisite verification failed: ' + str(error), file=sys.stderr)
        sys.exit(1)
