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
from prepare_offline_html import EXPECTED as HTML_SHA256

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
    html_source = args.source_tree / 'public/index.html'
    if html_source.is_symlink() or hashlib.sha256(html_source.read_bytes()).hexdigest() != HTML_SHA256:
        raise RuntimeError('Pinned HTML source mismatch')
    candidate = evidence / 'patched-fixture'
    manifest = prepare(args.source_tree, candidate)
    env = dict(os.environ, STSYNC_PATCHED_TREE=str(candidate), STSYNC_UPSTREAM_TREE=str(args.source_tree.resolve()))
    graph = ROOT / 'runtime-graph'
    graph_command = ['node', str(graph / 'verify-browser-source-graph.cjs'), str(args.source_tree.resolve()), str(graph / 'source-manifest.json')]
    overlay_command = ['node', str(graph / 'verify-candidate-overlay-graph.cjs'), str(args.source_tree.resolve()), str(candidate), str(ROOT / 'baseline.json'), str(graph / 'source-manifest.json')]
    linkage_command = ['node', '--experimental-vm-modules', str(graph / 'verify-candidate-esm-linkage.cjs'), str(args.source_tree.resolve()), str(candidate), str(ROOT / 'baseline.json'), str(graph / 'source-manifest.json')]
    checks = [
        ('offline-html', [sys.executable, str(ROOT / 'prepare_offline_html.py'), str(html_source), str(evidence / 'offline-index.html')]),
        ('candidate-esm-before', linkage_command + [str(evidence / 'candidate-esm-before.json')]),
        ('candidate-esm-regressions', ['node', '--experimental-vm-modules', '--test', str(graph / 'test-candidate-esm-linkage.cjs')]),
        ('browser-import-order', ['node', '--experimental-vm-modules', str(ROOT / 'tests/browser-import-order.mjs'), str(args.source_tree.resolve()), str(candidate)]),
        ('candidate-graph-before', overlay_command + [str(evidence / 'candidate-graph-before.json')]),
        ('candidate-graph-regressions', ['node', str(graph / 'test-candidate-overlay-graph.cjs')]),
        ('source-graph-before', graph_command + [str(evidence / 'source-graph-before.json')]),
        ('source-graph-regressions', ['node', str(graph / 'test-browser-source-graph.cjs')]),
        ('preparation', [sys.executable, '-m', 'unittest', 'discover', '-s', str(ROOT / 'tests'), '-p', 'test_*.py', '-v']),
        ('bundle-prerequisite-regressions', [sys.executable, '-m', 'unittest', 'discover', '-s', str(graph), '-p', 'test_prepare_bundle_prerequisites.py', '-v']),
        ('node-tests', ['node', '--experimental-vm-modules', '--test', *[str(path) for path in sorted((ROOT / 'tests').glob('*.test.mjs'))]]),
    ]
    checks += [(f'syntax-{i}', ['node', '--check', str(candidate / item['path'])]) for i, item in enumerate(manifest['files'])]
    checks += [(f'auth-http-syntax-{name}', ['node', '--check', str(ROOT / 'tests/real-auth-http' / name)]) for name in ['http-worker.mjs', 'verify-fixture.mjs', 'prepare-csrf.mjs', 'real-auth-http.test.mjs']]
    checks += [('auth-http-wrapper-syntax', ['node', '--check', str(ROOT / 'tests/real-auth-http.test.mjs')])]
    checks += [('barrier-syntax', ['node', '--check', str(ROOT / 'src/write-barrier.mjs')])]
    checks += [('controller-syntax', ['node', '--check', str(ROOT / 'src/scoped-continuity-controller.mjs')])]
    checks += [('graph-verifier-syntax', ['node', '--check', str(graph / 'verify-browser-source-graph.cjs')]), ('graph-regressions-syntax', ['node', '--check', str(graph / 'test-browser-source-graph.cjs')])]
    checks += [('source-graph-after', graph_command + [str(evidence / 'source-graph-after.json')]), ('source-graph-compare', ['node', str(graph / 'verify-browser-source-graph.cjs'), '--compare', str(evidence / 'source-graph-before.json'), str(evidence / 'source-graph-after.json')])]
    checks += [('overlay-verifier-syntax', ['node', '--check', str(graph / 'verify-candidate-overlay-graph.cjs')]), ('overlay-regressions-syntax', ['node', '--check', str(graph / 'test-candidate-overlay-graph.cjs')]), ('candidate-graph-after', overlay_command + [str(evidence / 'candidate-graph-after.json')])]
    checks += [(f'esm-syntax-{name}', ['node', '--check', str(graph / name)]) for name in ['verify-candidate-esm-linkage.cjs', 'check-fixed-binding-scope.cjs', 'test-candidate-esm-linkage.cjs']]
    checks += [('candidate-esm-after', linkage_command + [str(evidence / 'candidate-esm-after.json')])]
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
    if hashlib.sha256(html_source.read_bytes()).hexdigest() != HTML_SHA256:
        raise RuntimeError('Pinned HTML source changed during checks')
    overlay_before = json.loads((evidence / 'candidate-graph-before.json').read_text())
    overlay_after = json.loads((evidence / 'candidate-graph-after.json').read_text())
    if overlay_before != overlay_after:
        raise RuntimeError('Candidate source graph changed during checks')
    if hashlib.sha256((evidence / 'offline-index.html').read_bytes()).hexdigest() != overlay_after['htmlTransform']['transformedSha256']:
        raise RuntimeError('Independent HTML transformations differ')
    linkage_before = json.loads((evidence / 'candidate-esm-before.json').read_text())
    linkage_after = json.loads((evidence / 'candidate-esm-after.json').read_text())
    if linkage_before != linkage_after:
        raise RuntimeError('Candidate ESM linkage changed during checks')
    summary['candidate_esm_linkage_unchanged'] = True
    summary['candidate_esm_linkage_scope'] = 'V8 link-only; fixed binding free-reference check; no module evaluation or initialization-order proof'
    summary['candidate_graph_unchanged'] = True
    summary['html_fixture_input'] = {'path': 'public/index.html', 'sha256': HTML_SHA256, 'production_html_modified': False}
    summary['source_unchanged'] = True
    summary['scope'] = 'fixed core browser storage and private save participants; actual per-boot password/session authorization host with scoped account revocation; real-source multipart, bounded authorization polling and nine server scopes including heartbeat and access-log callback/migration; four non-multipart chat mutation handlers with retained failures and write-time closure checks; two owned multipart chat imports with admission before real parser staging, actual handler outcome retention and identity-checked cleanup; Express dispatch and write-file-atomic remain fixture boundaries; actual signed-cookie and CSRF source HTTP fixtures with explicit routing/drain doubles; V8 source linkage only; no production/source/export authority and no whole-browser/writer closure'
    (evidence / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    print(json.dumps(summary, indent=2))
    return 0

if __name__ == '__main__':
    raise SystemExit(main())
