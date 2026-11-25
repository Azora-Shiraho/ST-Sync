#!/usr/bin/env python3
"""Create an offline, partial patched fixture, never patch an existing installation.

Usage: python prepare_candidate.py --source-tree PINNED_READ_ONLY_TREE --output-tree NEW_FIXTURE_DIR
The new fixture contains only the hash-verified files listed in baseline.json.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parent

def manifest_path(value):
    if not isinstance(value, str) or not value:
        raise ValueError('Unsafe manifest path')
    relative = Path(value)
    if (relative.is_absolute() or '..' in relative.parts or
            relative.as_posix() != value or not relative.parts):
        raise ValueError('Unsafe manifest path')
    return relative

def prepare(source, output, *, manifest_root=ROOT):
    source = Path(source).resolve(strict=True)
    output = Path(output).absolute()
    if output.exists() or output.is_symlink():
        raise ValueError('Output must be a new offline fixture directory')
    # Never place generated code inside the source installation or its ancestors.
    resolved_output = output.resolve()
    if source == resolved_output or source in resolved_output.parents or resolved_output in source.parents:
        raise ValueError('Source and output trees must be disjoint')
    manifest = json.loads((manifest_root / 'baseline.json').read_text())
    if manifest.get('schema') != 2 or not manifest.get('patches') or not manifest.get('files'):
        raise ValueError('Unsupported candidate manifest')
    patches = []
    patch_paths = set()
    for item in manifest['patches']:
        relative = manifest_path(item['path'])
        if relative in patch_paths:
            raise ValueError('Duplicate patch path')
        patch_paths.add(relative)
        patch_root = manifest_root if (manifest_root / relative).exists() else ROOT
        patch = patch_root / relative
        if patch.is_symlink() or not patch.resolve().is_relative_to(patch_root.resolve()):
            raise ValueError('Patch escapes candidate directory')
        raw = patch.read_bytes()
        if hashlib.sha256(raw).hexdigest() != item['sha256']:
            raise ValueError('Patch hash mismatch')
        patches.append(raw)
    files = {}
    expected = set()
    for item in manifest['files']:
        relative = manifest_path(item['path'])
        if relative in expected or relative == Path('OFFLINE_FIXTURE_ONLY.json'):
            raise ValueError('Duplicate or reserved manifest path')
        expected.add(relative)
        target = source / relative
        if item['input_sha256'] is None:
            if target.exists() or target.is_symlink():
                raise ValueError(f'Unexpected existing candidate file: {relative}')
            continue
        ancestors = [target, *target.parents]
        inside = ancestors[:ancestors.index(source)]
        if target.resolve().is_relative_to(source) is False or any(item.is_symlink() for item in inside):
            raise ValueError(f'Input escapes pinned tree: {relative}')
        raw = target.read_bytes()
        if hashlib.sha256(raw).hexdigest() != item['input_sha256']:
            raise ValueError(f'Pinned input hash mismatch: {relative}')
        files[relative] = raw
    if not shutil.which('patch'):
        raise ValueError('The standard patch tool is required')
    # Copy only already-verified bytes, not live files after validation.
    output.mkdir(parents=False)
    for relative, raw in files.items():
        target = output / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(raw)
    # The Android rebase has exact hashes but expected line offsets in older patches.
    for raw in patches:
        subprocess.run(['patch', '--batch', '--forward', '--fuzz=0', '--no-backup-if-mismatch', '--strip=1',
                        '--directory', str(output)], input=raw, check=True)
    actual = set()
    for path in output.rglob('*'):
        if path.is_symlink():
            raise ValueError('Unexpected output symlink')
        if path.is_file():
            actual.add(path.relative_to(output))
    if actual != expected:
        raise ValueError('Patched output file set mismatch')
    for item in manifest['files']:
        if hashlib.sha256((output / item['path']).read_bytes()).hexdigest() != item['output_sha256']:
            raise ValueError(f'Patched output hash mismatch: {item["path"]}')
    (output / 'OFFLINE_FIXTURE_ONLY.json').write_text(json.dumps({
        'upstream_commit': manifest['commit'], 'production_enabled': False,
        'partial_tree': True, 'full_application_consistency': False,
    }, indent=2) + '\n', encoding='utf-8', newline='\n')
    return manifest

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-tree', type=Path, required=True)
    parser.add_argument('--output-tree', type=Path, required=True)
    args = parser.parse_args()
    prepare(args.source_tree, args.output_tree)
