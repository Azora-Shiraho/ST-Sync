"""Qt-free strict checks of the actual flat-source policy, not native acceptance.

Usage: python3 apps/desktop/tests/run_windows_flat_source_checks.py --output NEW_DIR
Optional: --cxx g++ --sanitizers (caller controls ASAN_OPTIONS).
The real Windows branch requires the explicit CMake native probe and Windows.
"""
import argparse
import json
from pathlib import Path
import shlex
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--cxx', default='g++')
    parser.add_argument('--sanitizers', action='store_true')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    flags = [args.cxx, '-std=c++20', '-Wall', '-Wextra', '-Wpedantic', '-Werror',
             '-O1' if args.sanitizers else '-O2', '-g', '-Iapps/desktop/tests', '-Itests/unit']
    if args.sanitizers:
        flags += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']

    def run(name, command, success=True, diagnostic=None):
        result = subprocess.run(command, cwd=root, capture_output=True, text=True, encoding='utf-8', timeout=180)
        (out / (name + '.log')).write_text(shlex.join(command) + '\n' + result.stdout + result.stderr, encoding='utf-8')
        if (result.returncode == 0) != success or (diagnostic and diagnostic not in result.stderr):
            raise RuntimeError(name + ' failed; inspect its saved log')
        return result.stdout

    fixture = flags + ['-DSTSYNC_BOOTSTRAP_TEST_BUILD=1']
    executable = out / 'windows-flat-source'
    sources = ['apps/desktop/tests/windows_flat_source.cpp', 'apps/desktop/tests/windows_flat_source_native.cpp',
               'apps/desktop/tests/windows_source_inspection.cpp', 'apps/desktop/tests/windows_flat_source_tests.cpp',
               'apps/desktop/tests/windows_flat_records_tests.cpp',
               'tests/unit/test_main.cpp']
    run('build', fixture + sources + ['-o', str(executable)])
    result = run('tests', [str(executable)])
    counts = [int(line.split()[0]) for line in result.splitlines() if line.endswith(' case(s) executed')]
    if len(counts) != 1 or counts[0] <= 0:
        raise RuntimeError('No verified policy cases executed')
    header = out / 'header.cpp'
    header.write_text('#include "windows_flat_source.hpp"\nint main() {}\n', encoding='utf-8')
    run('header-fixture', fixture + ['-fsyntax-only', str(header)])
    for name, definitions in (('none', []), ('production', ['-DSTSYNC_BOOTSTRAP_PRODUCTION_BUILD=1'])):
        run('header-' + name, flags + definitions + ['-fsyntax-only', str(header)], False,
            'Flat Windows source requires the isolated fixture build')
    run('header-mixed', fixture + ['-DSTSYNC_BOOTSTRAP_PRODUCTION_BUILD=1', '-fsyntax-only', str(header)], False,
        'Production and fixture bootstrap definitions must not be combined')
    summary = {'platform': sys.platform, 'scope': 'host policy only; not Windows acceptance',
               'cases': counts[0], 'header_checks': 4, 'sanitizers': args.sanitizers, 'copier_integration': False}
    (out / 'result.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(summary))


if __name__ == '__main__':
    main()
