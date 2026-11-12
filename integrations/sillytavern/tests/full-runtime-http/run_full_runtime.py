#!/usr/bin/env python3
"""Explicit Linux full-server HTTP acceptance; no download or npm scripts.

Run --help for the external, read-only input contract. Without --execute this
program does not inspect inputs, extract archives, create outputs or run Node.
An owned, new 0700 output and no concurrent same-UID/privileged writers are
required. Hashes establish identity, not permission to execute supplied code.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import secrets
import signal
import stat
import subprocess
import sys

HERE = Path(__file__).resolve().parent
INTEGRATION = HERE.parents[1]
COMMIT = '06bde939fb1e9c4c8d8641d810f0a916b5bce127'
TREE = '9218207b1e3bfe78224afe10e71ece3b8e79f572'
COMMIT_URL = f'https://api.github.com/repos/SillyTavern/SillyTavern/git/commits/{COMMIT}'
TREE_URL = f'https://api.github.com/repos/SillyTavern/SillyTavern/git/trees/{TREE}'
BASELINE_SHA256 = '91ab40e83993362f18a90651b72cee6f128f2518db2e86c841e088c3ce42a934'
EXTRACTOR_SHA256 = '42795ec817dfbef31e0ceaaf4532fe454f8d0e272badc1bab8a451b7521ebc17'
NODE_VERSION = 'v24.22.1'
NODE_SHA256 = '61ab14cd750fc24d5db53490ec5fc40f756e4b6e136b78cf7004265471d9bd1d'
HTML_SHA256 = '4ce87fc52e35f364e8dc0ee5cdb786fb8cb93d74497b177f718e8f9bf9ba611a'
MARKER_SHA256 = '4d220f1b3b1489afc4c2ea2ee4e122a16f0d7696c0df47c0a36f5796c797778c'
BUNDLE_SHA256 = '2d5fb1eedcbefe7062421e8ca54b90a23312f64df8d480c16538714c5157e0bf'
SOURCE_BLOBS = 1010
CANDIDATE_OUTPUTS = 69
LOCK_PATHS = 829
ARCHIVES = 754
INSTALLED_FILES = 24245
MAX_FILE = 128 * 1024 * 1024
MAX_SOURCE = 256 * 1024 * 1024
MAX_UNPACKED = 512 * 1024 * 1024
SAFE_PLATFORM = (sys.platform == 'linux' and hasattr(os, 'O_NOFOLLOW')
                 and hasattr(os, 'O_DIRECTORY') and hasattr(os, 'geteuid')
                 and all(fn in os.supports_dir_fd for fn in (os.open, os.mkdir, os.stat)))


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def object_sha(kind, data):
    return hashlib.sha1(kind.encode() + b' ' + str(len(data)).encode() + b'\0' + data).hexdigest()


def canonical(name):
    require(isinstance(name, str) and name and not re.search(r'[\\\x00-\x1f\x7f:?#%]', name), 'Unsafe relative path')
    require(not name.startswith('/') and all(x not in ('', '.', '..') for x in name.split('/')), 'Noncanonical relative path')
    return name


def checked(path, directory=False):
    path = Path(os.path.abspath(path))
    for item in reversed((path, *path.parents)):
        require(not stat.S_ISLNK(item.lstat().st_mode), 'Input/output path contains a link')
    status = path.stat()
    require(stat.S_ISDIR(status.st_mode) if directory else stat.S_ISREG(status.st_mode), 'Unexpected file type')
    if not directory:
        require(status.st_nlink == 1, 'Hardlinked file forbidden')
    return path


def read(path, limit=MAX_FILE):
    path = checked(path)
    require(path.stat().st_size <= limit, 'Input exceeds size budget')
    with path.open('rb') as stream:
        data = stream.read(limit + 1)
    require(len(data) <= limit, 'Input exceeds size budget')
    return data


def json_data(data):
    def pairs(items):
        result = {}
        for key, value in items:
            require(key not in result, 'Duplicate JSON key')
            result[key] = value
        return result
    return json.loads(data, object_pairs_hook=pairs)


def disjoint_output(output, inputs):
    output = Path(os.path.abspath(output))
    checked(output.parent, True)
    require(not os.path.lexists(output), 'Output must not already exist')
    for path in inputs:
        path = Path(os.path.abspath(path))
        require(output != path and output not in path.parents and path not in output.parents,
                'Output overlaps read-only input')
    return output


class TargetPlan:
    """Resolve all directory/file conflicts before creating any output."""
    def __init__(self):
        self.files = set()
        self.directories = set()

    def add(self, name, directory=False):
        canonical(name)
        parts = name.split('/')
        for count in range(1, len(parts)):
            parent = '/'.join(parts[:count])
            require(parent not in self.files, 'File is an ancestor of a target')
            self.directories.add(parent)
        if directory:
            require(name not in self.files, 'Directory/file conflict')
            self.directories.add(name)
        else:
            require(name not in self.files and name not in self.directories, 'Duplicate/file-directory target')
            self.files.add(name)


def verify_tree(root, commit_data, tree_data):
    commit, tree = json_data(commit_data), json_data(tree_data)
    require(commit.get('sha') == COMMIT and commit.get('url') == COMMIT_URL, 'Unexpected commit object')
    require(commit.get('tree', {}).get('sha') == TREE and commit['tree'].get('url') == TREE_URL,
            'Commit does not identify the pinned root tree')
    # This is a saved official Git commit API record, not a connector lookup SHA.
    # The GitHub verification claim is recorded, not independently PGP-verified.
    require(commit.get('verification', {}).get('payload', '').startswith('tree ' + TREE + '\n'),
            'Commit payload root mismatch')
    require(tree.get('sha') == TREE and tree.get('url') == TREE_URL and tree.get('truncated') is False,
            'Unexpected/incomplete Git tree')
    rows, source, nested, plan, total = {}, {}, {}, TargetPlan(), 0
    for row in tree['tree']:
        name = canonical(row['path'])
        require(name not in rows, 'Duplicate Git tree path')
        require(re.fullmatch('[0-9a-f]{40}', row['sha']) is not None, 'Invalid Git SHA')
        require((row['type'], row['mode']) in (('tree', '040000'), ('blob', '100644'), ('blob', '100755')),
                'Git links/submodules/special modes forbidden')
        rows[name] = row
        plan.add(name, row['type'] == 'tree')
    for name, row in rows.items():
        for parent in Path(name).parents:
            if str(parent) != '.':
                require(str(parent) in rows and rows[str(parent)]['type'] == 'tree', 'Missing Git parent directory')
        if row['type'] == 'tree':
            continue
        data = read(root / name)
        total += len(data)
        require(total <= MAX_SOURCE, 'Complete source exceeds budget')
        require(len(data) == row['size'] and object_sha('blob', data) == row['sha'], 'Git blob mismatch: ' + name)
        source[name] = {'data': data, 'mode': 0o755 if row['mode'] == '100755' else 0o644}
        node = nested
        for part in name.split('/')[:-1]:
            node = node.setdefault(part, {})
        node[name.split('/')[-1]] = (row['mode'], row['sha'])
    computed_dirs = set()
    def digest(node, prefix=''):
        body = b''
        for name, item in sorted(node.items(), key=lambda kv: (kv[0] + ('/' if isinstance(kv[1], dict) else '')).encode()):
            if isinstance(item, dict):
                mode, value = '40000', digest(item, prefix + name + '/')
            else:
                mode, value = item
            body += mode.encode() + b' ' + name.encode() + b'\0' + bytes.fromhex(value)
        value = object_sha('tree', body)
        if prefix:
            computed_dirs.add(prefix[:-1])
            require(rows[prefix[:-1]]['sha'] == value, 'Git subtree mismatch')
        return value
    require(digest(nested) == TREE, 'Reconstructed Git root mismatch')
    require(computed_dirs == {name for name, row in rows.items() if row['type'] == 'tree'}, 'Unrepresented Git directories')
    require(len(source) == SOURCE_BLOBS, 'Fixed Git blob count mismatch')
    return source


def candidate_marker(data):
    marker = json_data(data)
    require(marker == {'upstream_commit': COMMIT, 'production_enabled': False,
                       'partial_tree': True, 'full_application_consistency': False},
            'Offline fixture qualification marker mismatch')
    require(sha(data) == MARKER_SHA256, 'Pinned offline fixture marker changed')
    return {'data': data, 'mode': 0o644}


def candidate_inputs(root, source, baseline_data):
    require(sha(baseline_data) == BASELINE_SHA256, 'Pinned baseline mismatch')
    baseline = json_data(baseline_data)
    require(baseline['schema'] == 2 and baseline['commit'] == COMMIT and len(baseline['files']) == CANDIDATE_OUTPUTS,
            'Pinned candidate contract mismatch')
    outputs, plan = {}, TargetPlan()
    for row in baseline['files']:
        name = canonical(row['path'])
        plan.add(name)
        if row['input_sha256'] is not None:
            require(name in source and sha(source[name]['data']) == row['input_sha256']
                    and object_sha('blob', source[name]['data']) == row['input_git_blob'], 'Candidate source mismatch')
        else:
            require(name not in source, 'New candidate file replaces stock')
        data = read(root / name)
        require(sha(data) == row['output_sha256'], 'Candidate output mismatch: ' + name)
        outputs[name] = {'data': data, 'mode': source.get(name, {}).get('mode', 0o644)}
    html = source['public/index.html']['data'].decode('utf-8')
    anchor = '    <base href="/">'
    require(html.count(anchor) == 1, 'HTML base anchor mismatch')
    html = html.replace(anchor, anchor + '\n    <script src="scripts/stsync-input-fence-early.js"></script>')
    scripts = ['lib/structured-clone/monkey-patch.js', 'lib/swiped-events.js', 'lib/eventemitter.js', 'scripts/i18n.js', 'script.js']
    for index, script in enumerate(scripts):
        tag = f'<script type="module" src="{script}"></script>'
        require(html.count(tag) == 1, 'HTML module anchor mismatch')
        html = html.replace(tag, '<script type="module" src="scripts/stsync-offline-entry.js"></script>' if index == 0 else '')
    require(sha(html.encode()) == HTML_SHA256, 'Offline HTML mismatch')
    outputs['public/index.html'] = {'data': html.encode(), 'mode': 0o644}
    outputs['OFFLINE_FIXTURE_ONLY.json'] = candidate_marker(read(root / 'OFFLINE_FIXTURE_ONLY.json'))
    return outputs


def load_extractor():
    path = INTEGRATION / 'runtime-graph/prepare_bundle_prerequisites.py'
    require(sha(read(path)) == EXTRACTOR_SHA256, 'Reviewed extractor changed')
    spec = importlib.util.spec_from_file_location('fixed_archive_extractor', path)
    module = importlib.util.module_from_spec(spec)
    # Prevent an import from writing bytecode into the read-only source checkout.
    previous = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        spec.loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = previous
    return module


def prepare(args):
    require(SAFE_PLATFORM, 'Requires Linux with directory-relative NOFOLLOW support')
    roots = [checked(getattr(args, key), True) for key in ('source', 'candidate', 'archives')]
    require(all(a != b and a not in b.parents and b not in a.parents for i, a in enumerate(roots) for b in roots[i + 1:]),
            'Source/candidate/archive roots overlap')
    source_root, candidate_root, archives = roots
    commit_file, tree_file, node = (checked(getattr(args, key)) for key in ('commit_json', 'tree_json', 'node'))
    baseline_path = INTEGRATION / 'baseline.json'
    output = disjoint_output(args.output, [*roots, commit_file, tree_file, node, INTEGRATION])
    require(sha(read(node)) == NODE_SHA256, 'Node binary is not the fixed reviewed cloud runtime')
    source = verify_tree(source_root, read(commit_file), read(tree_file))
    outputs = candidate_inputs(candidate_root, source, read(baseline_path))
    extractor = load_extractor()
    lock = json_data(source['package-lock.json']['data'])
    require(json_data(source['package.json']['data'])['version'] == '1.19.0', 'Unexpected stock version')
    packages = extractor.lock_plan(lock)
    require(len(packages) == LOCK_PATHS and len({r['archive'] for r in packages}) == ARCHIVES, 'Fixed lock counts mismatch')
    layout = TargetPlan()
    for name in set(source) | set(outputs):
        layout.add(name)
    installed, audits, skipped, raw_size = [], [], [], 0
    for row in sorted(packages, key=lambda r: (r['path'].count('/'), r['path'])):
        data = read(archives / row['archive'])
        metadata, entries = extractor.verified_archive_entries(data, row)
        raw_size += metadata['unpackedBytes']
        require(raw_size <= MAX_UNPACKED, 'Full lock expansion budget exceeded')
        layout.add(row['path'], True)
        for entry in entries:
            name = canonical(row['path'] + '/' + entry['path'])
            layout.add(name, entry['directory'])
            if not entry['directory']:
                installed.append({'path': name, 'sha256': sha(entry['data']), 'bytes': len(entry['data']), 'mode': 0o755 if entry['mode'] & 0o111 else 0o644})
                if entry['path'] == 'package.json':
                    package = json_data(entry['data'])
                    for hook in ('preinstall', 'install', 'postinstall'):
                        if hook in package.get('scripts', {}):
                            skipped.append({'package': row['name'], 'version': row['version'], 'hook': hook, 'executed': False})
        audits.append({**row, **metadata})
    require(len(installed) == INSTALLED_FILES, 'Fixed extracted file count mismatch')
    return {'source': source, 'outputs': outputs, 'packages': packages, 'installed': installed,
            'audits': audits, 'skipped': skipped, 'raw_size': raw_size, 'extractor': extractor,
            'source_root': source_root, 'candidate_root': candidate_root, 'archives': archives,
            'node': node, 'output': output, 'commit_file': commit_file, 'tree_file': tree_file,
            'entry_digests': {'python': sha(read(HERE / 'run_full_runtime.py')), 'nodeHarness': sha(read(HERE / 'run_http_checks.mjs'))},
            'input_digests': {'commit': sha(read(commit_file)), 'tree': sha(read(tree_file)), 'baseline': BASELINE_SHA256}}


def ensure_directory(path):
    if not path.exists():
        ensure_directory(path.parent)
        path.mkdir(mode=0o700)
    checked(path, True)
    require(path.stat().st_uid == os.geteuid() and stat.S_IMODE(path.stat().st_mode) == 0o700,
            'Runtime parents must be owned private 0700 directories')


def write_new(path, data, mode=0o600):
    ensure_directory(path.parent)
    fd = os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY | os.O_NOFOLLOW, mode)
    with os.fdopen(fd, 'wb') as stream:
        stream.write(data)


def clean_environment(output, node):
    # Deliberate allowlist: no NODE_*, STSYNC_*, proxies, loader injection, npm,
    # SSL overrides, inherited HOME, PATH, XDG or temporary directory settings.
    return {'PATH': str(node.parent), 'HOME': str(output / 'home'), 'TMPDIR': str(output / 'tmp'),
            'XDG_CACHE_HOME': str(output / 'cache'), 'XDG_CONFIG_HOME': str(output / 'config'),
            'LANG': 'C.UTF-8', 'LC_ALL': 'C.UTF-8', 'TZ': 'UTC'}


def file_rows(files):
    return [{'path': name, 'sha256': sha(row['data']), 'bytes': len(row['data']), 'mode': row['mode']}
            for name, row in sorted(files.items())]


def verify_materialized(root, rows):
    for row in rows:
        data = read(root / row['path'])
        require(len(data) == row['bytes'] and sha(data) == row['sha256'], 'Materialized/input bytes changed: ' + row['path'])


def materialize(plan):
    output = plan['output']
    # The caller controls this parent and guarantees no concurrent writers.
    checked(output.parent, True)
    output.mkdir(mode=0o700)
    require(stat.S_IMODE(output.stat().st_mode) == 0o700 and output.stat().st_uid == os.geteuid(), 'Private output required')
    for name in ('home', 'tmp', 'cache', 'config', 'evidence', 'stock', 'candidate'):
        (output / name).mkdir(mode=0o700)
    for variant in ('stock', 'candidate'):
        files = dict(plan['source'])
        if variant == 'candidate':
            files.update(plan['outputs'])
        for name, row in files.items():
            write_new(output / variant / name, row['data'], row['mode'])
    # Only explicit, reviewed extraction API; no lifecycle script or npm command.
    for row in sorted(plan['packages'], key=lambda r: (r['path'].count('/'), r['path'])):
        target = output / 'stock' / row['path']
        ensure_directory(target.parent)
        plan['extractor'].extract_verified_archive(read(plan['archives'] / row['archive']), row, target)
    verify_materialized(output / 'stock', plan['installed'])
    # Copy only enumerated verified files, never arbitrary tree contents.
    for row in plan['installed']:
        data = read(output / 'stock' / row['path'])
        require(sha(data) == row['sha256'], 'Installed bytes changed during candidate copy')
        write_new(output / 'candidate' / row['path'], data, row['mode'])
    verify_materialized(output / 'candidate', plan['installed'])
    return output


def run(plan):
    output = materialize(plan)
    token = secrets.token_bytes(32)
    variants = {v: file_rows({**plan['source'], **(plan['outputs'] if v == 'candidate' else {})}) for v in ('stock', 'candidate')}
    manifest = {'schema': 1, 'scope': 'fixed-full-server-loopback-http', 'root': str(output), 'parentPid': os.getpid(),
                'launchTokenSha256': sha(token), 'sourceCommit': COMMIT, 'gitRootTree': TREE,
                'baselineSha256': BASELINE_SHA256, 'nodeVersion': NODE_VERSION, 'nodeSha256': NODE_SHA256,
                'bundleSha256': BUNDLE_SHA256, 'variants': variants, 'installedFiles': plan['installed'],
                'dependencies': {'lockedPaths': 829, 'uniqueArchives': 754, 'rawUnpackedBytes': plan['raw_size'],
                                 'skippedLifecycleScripts': plan['skipped']},
                'inputDigests': plan['input_digests'], 'entryDigests': plan['entry_digests'], 'productionEnabled': False, 'sourceQualified': False,
                'exportReady': False, 'instanceBootstrap': False}
    prepared = json.dumps(manifest, indent=2).encode() + b'\n'
    write_new(output / 'prepared.json', prepared)
    summary = {'schema': 1, 'success': False, 'sourceCommit': COMMIT, 'gitRootTree': TREE,
               'browserExecuted': False, 'fullDomainDrainVerified': False, 'productionEnabled': False,
               'sourceQualified': False, 'exportReady': False, 'instanceBootstrap': False}
    try:
        require(sha(read(HERE / 'run_full_runtime.py')) == plan['entry_digests']['python']
                and sha(read(HERE / 'run_http_checks.mjs')) == plan['entry_digests']['nodeHarness'], 'Entry changed during preparation')
        command = [str(plan['node']), str(HERE / 'run_http_checks.mjs'), '--execute',
                   str(output / 'prepared.json'), sha(prepared)]
        child = subprocess.Popen(command, stdin=subprocess.PIPE,
                                 env=clean_environment(output, plan['node']), cwd=output)
        try:
            child.communicate(token)
        except BaseException:
            # Forward cancellation only to the harness we created. It closes its
            # own ChildProcess handles; do not kill listeners or a process group.
            if child.poll() is None:
                child.terminate()
                child.wait(timeout=90)
            raise
        require(child.returncode == 0, 'HTTP harness failed; inspect structured results')
        report = json_data(read(output / 'evidence/http-results.json'))
        require(report.get('success') is True, 'HTTP harness did not complete cleanup')
        for variant in ('stock', 'candidate'):
            verify_materialized(output / variant, variants[variant])
            verify_materialized(output / variant, plan['installed'])
        # Recheck read-only source/candidate/metadata, and every archive SRI.
        verify_materialized(plan['source_root'], file_rows(plan['source']))
        verify_materialized(plan['candidate_root'], [r for r in variants['candidate'] if r['path'] in plan['outputs']
                                                    and r['path'] != 'public/index.html'])
        require(sha(read(plan['commit_file'])) == plan['input_digests']['commit']
                and sha(read(plan['tree_file'])) == plan['input_digests']['tree'], 'Source metadata changed')
        for row in plan['packages']:
            require(hashlib.sha512(read(plan['archives'] / row['archive'])).hexdigest() + '.tgz' == row['archive'], 'Archive changed')
        require(sha(read(plan['node'])) == NODE_SHA256 and sha(read(INTEGRATION / 'baseline.json')) == BASELINE_SHA256,
                'Node/baseline changed')
        summary.update(success=True, inputsReverified=True, runtimeFilesReverified=True,
                       dependencies=manifest['dependencies'], entryDigests=plan['entry_digests'], server=report,
                       node={'version': NODE_VERSION, 'sha256': NODE_SHA256,
                             'provenance': 'existing authorized cloud runtime; official archive comparison not performed by this entry'})
    except BaseException as error:
        summary['failureType'] = type(error).__name__
        raise
    finally:
        write_new(output / 'evidence/final-summary.json', json.dumps(summary, indent=2).encode() + b'\n')
    return summary


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--execute', action='store_true', help='Explicitly prepare and run the authorized cloud fixture')
    for name in ('source', 'candidate', 'archives', 'commit-json', 'tree-json', 'node', 'output'):
        parser.add_argument('--' + name, type=Path, help='Read-only input' if name != 'output' else 'New, absent private run directory')
    args = parser.parse_args(argv)
    if not args.execute:
        print('Not executed. No input reads, extraction, output creation or subprocess; use --help for the explicit contract.')
        return 0
    require(all(getattr(args, name) is not None for name in ('source', 'candidate', 'archives', 'commit_json', 'tree_json', 'node', 'output')),
            'Every explicit input and output is required')
    def cancel(_signal, _frame):
        raise KeyboardInterrupt('Explicit fixture cancelled')
    signal.signal(signal.SIGTERM, cancel)
    run(prepare(args))
    print('Complete fixed runtime: stock 13 + candidate-default 13 + candidate 24 + private-parent 20 HTTP checks and cleanup passed.')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, OSError, KeyError, TypeError) as error:
        print('Full runtime refused/failed: ' + str(error), file=sys.stderr)
        sys.exit(1)
