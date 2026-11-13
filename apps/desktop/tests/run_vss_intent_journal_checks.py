"""Compile production journal primitive; real subprocess crash/file fixtures only.
No VSS call, machine setting change, snapshot creation or device access.
"""
import argparse
import json
import pathlib
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--output', required=True)
    parser.add_argument('--cxx', default='g++')
    args = parser.parse_args()
    root = pathlib.Path(__file__).resolve().parents[3]
    out = pathlib.Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=False)
    msvc = pathlib.Path(args.cxx).name.lower() in ('cl', 'cl.exe')
    exe = out / ('journal.exe' if msvc else 'journal')
    sources = [root/'apps/desktop/tests/vss_intent_journal_probe.cpp']
    if msvc:
        command = [args.cxx, '/nologo', '/utf-8', '/std:c++20', '/EHsc', '/W4', '/WX',
                   '/I'+str(root/'apps/desktop/src'), *map(str, sources), '/Fe:'+str(exe), '/link', 'VssApi.lib', 'Ole32.lib']
    else:
        command = [args.cxx, '-std=c++20', '-Wall', '-Wextra', '-Wpedantic', '-Werror',
                   '-I'+str(root/'apps/desktop/src'), *map(str, sources), '-o', str(exe)]
    subprocess.run(command, cwd=out, check=True)
    cases = []
    def run(action, path, expected):
        result = subprocess.run([str(exe), action, str(path)], cwd=out, timeout=15)
        assert result.returncode == expected, (action, result.returncode, expected)
    with tempfile.TemporaryDirectory(prefix='journal-', dir=out) as tmp:
        d = pathlib.Path(tmp)
        p = d/'complete'
        run('clean', p, 0); run('inspect', p, 0)
        complete = p.read_bytes()
        cases.append('confirmed-absence-terminal-and-repeat-finalize-denied')
        run('clean', p, 4); assert p.read_bytes() == complete
        cases.append('existing-complete-record-not-overwritten-or-reused')
        p = d/'crashed'
        run('crash', p, 19); run('inspect', p, 3)
        before = p.read_bytes(); run('clean', p, 4); assert p.read_bytes() == before
        cases.append('abrupt-process-exit-persists-pending-and-refuses-reuse')
        p = d/'cancelled'
        run('cancel', p, 0); run('inspect', p, 3)
        cases.append('cancellation-is-not-cleanup')
        p = d/'invalid'
        run('invalid', p, 4); assert not p.exists()
        cases.append('invalid-identities-have-no-file-side-effect')
        run('clean', d/'absent'/'intent', 4)
        cases.append('missing-parent-fails-before-creation')
        run('clean', pathlib.Path('relative-intent'), 4)
        assert not (out/'relative-intent').exists()
        cases.append('relative-path-rejected')
        p = d/'malformed'
        for length in range(len(complete)):
            p.write_bytes(complete[:length]); run('inspect', p, 3)
        for changed in (complete+b'junk', complete.replace(b'PENDING', b'CLEANED'), complete.replace(b'11111111', b'GGGGGGGG'), complete.replace(b'01000000', b'00000000')):
            p.write_bytes(changed); run('inspect', p, 3)
        cases.append('all-truncations-and-invalid-terminal-records-rejected')
        p = d/'empty'; p.write_bytes(b'')
        run('clean', p, 4); assert p.read_bytes() == b''
        cases.append('empty-interrupted-record-not-reused')
        if not msvc:
            target = d/'target'; target.write_bytes(b'keep')
            link = d/'link'; link.symlink_to(target)
            run('clean', link, 4); assert target.read_bytes() == b'keep'
            cases.append('symlink-target-not-written')
    report = {'cases': cases, 'count': len(cases), 'subprocess_crash_tested': True,
              'windows_native_tested': msvc, 'vss_tested': False, 'power_loss_tested': False,
              'restored_authority': False, 'production_source_enabled': False}
    (out/'result.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print(json.dumps(report))


if __name__ == '__main__':
    main()
