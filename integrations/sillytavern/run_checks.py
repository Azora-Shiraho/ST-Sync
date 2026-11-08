#!/usr/bin/env python3
"""Run offline candidate checks with pinned source input and new evidence output.

python integrations/sillytavern/run_checks.py --source-tree PINNED_TREE --evidence-dir build/continuity-checks
No network, package installation, deployment, CMake target, or production entry is used.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from prepare_candidate import prepare

ROOT = Path(__file__).resolve().parent

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-tree', type=Path, required=True)
    parser.add_argument('--evidence-dir', type=Path, required=True)
    args = parser.parse_args()
    evidence = args.evidence_dir.absolute()
    build = (ROOT.parents[1] / 'build').resolve()
    if evidence.exists() or not evidence.resolve().is_relative_to(build):
        parser.error('Evidence must be a new directory under this repository build directory')
    evidence.mkdir(parents=True)
    candidate = evidence / 'patched-fixture'
    manifest = prepare(args.source_tree, candidate)
    env = dict(os.environ, STSYNC_PATCHED_TREE=str(candidate), STSYNC_UPSTREAM_TREE=str(args.source_tree.resolve()))
    checks = [
        ('preparation', [sys.executable, '-m', 'unittest', 'discover', '-s', str(ROOT / 'tests'), '-p', 'test_*.py', '-v']),
        ('node-tests', ['node', '--experimental-vm-modules', '--test', *[str(path) for path in sorted((ROOT / 'tests').glob('*.test.mjs'))]]),
    ]
    checks += [(f'syntax-{i}', ['node', '--check', str(candidate / item['path'])]) for i, item in enumerate(manifest['files'])]
    checks += [('barrier-syntax', ['node', '--check', str(ROOT / 'src/write-barrier.mjs')])]
    summary = {'upstream_commit': manifest['commit'], 'production_enabled': False, 'checks': []}
    for name, command in checks:
        completed = subprocess.run(command, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (evidence / f'{name}.log').write_text(completed.stdout)
        summary['checks'].append({'name': name, 'exit_code': completed.returncode})
        print(completed.stdout, end='')
        if completed.returncode:
            (evidence / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
            return completed.returncode
    # Verify source bytes after all checks, not just before preparation.
    for item in manifest['files']:
        if item['input_sha256']:
            actual = hashlib.sha256((args.source_tree / item['path']).read_bytes()).hexdigest()
            if actual != item['input_sha256']:
                raise RuntimeError(f'Input changed during checks: {item["path"]}')
    summary['source_unchanged'] = True
    summary['scope'] = 'actual shared core listener/ended/edit prerequisites and six partial server scopes; isolated module/HTTP/files/DOM/storage boundaries, not complete browser/server startup'
    (evidence / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    print(json.dumps(summary, indent=2))
    return 0

if __name__ == '__main__':
    raise SystemExit(main())
