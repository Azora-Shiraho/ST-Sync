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

def prepare(source, output):
    source = Path(source).resolve(strict=True)
    output = Path(output).absolute()
    if output.exists() or output.is_symlink():
        raise ValueError('Output must be a new offline fixture directory')
    # Never place generated code inside the source installation or its ancestors.
    resolved_output = output.resolve()
    if source == resolved_output or source in resolved_output.parents or resolved_output in source.parents:
        raise ValueError('Source and output trees must be disjoint')
    manifest = json.loads((ROOT / 'baseline.json').read_text())
    if manifest.get('schema') != 2 or not manifest.get('patches'):
        raise ValueError('Unsupported candidate manifest')
    patches = []
    for item in manifest['patches']:
        relative = Path(item['path'])
        if relative.is_absolute() or '..' in relative.parts:
            raise ValueError('Unsafe patch path')
        patch = ROOT / relative
        if patch.is_symlink() or not patch.resolve().is_relative_to(ROOT.resolve()):
            raise ValueError('Patch escapes candidate directory')
        if hashlib.sha256(patch.read_bytes()).hexdigest() != item['sha256']:
            raise ValueError('Patch hash mismatch')
        patches.append(patch)
    files = {}
    for item in manifest['files']:
        relative = Path(item['path'])
        if relative.is_absolute() or '..' in relative.parts:
            raise ValueError('Unsafe manifest path')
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
    for patch in patches:
        subprocess.run(['patch', '--batch', '--forward', '--fuzz=0', '--strip=1',
                        '--directory', str(output), '--input', str(patch)], check=True)
    for item in manifest['files']:
        if hashlib.sha256((output / item['path']).read_bytes()).hexdigest() != item['output_sha256']:
            raise ValueError(f'Patched output hash mismatch: {item["path"]}')
    (output / 'OFFLINE_FIXTURE_ONLY.json').write_text(json.dumps({
        'upstream_commit': manifest['commit'], 'production_enabled': False,
        'partial_tree': True, 'full_application_consistency': False,
    }, indent=2) + '\n')
    return manifest

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-tree', type=Path, required=True)
    parser.add_argument('--output-tree', type=Path, required=True)
    args = parser.parse_args()
    prepare(args.source_tree, args.output_tree)
