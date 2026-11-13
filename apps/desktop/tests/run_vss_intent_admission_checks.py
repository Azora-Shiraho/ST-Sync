"""Actual protected-directory admission and cross-process tests; no VSS/device."""
import argparse
import json
import os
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
    exe = out / ('admission.exe' if msvc else 'admission')
    source = root/'apps/desktop/tests/vss_intent_admission_probe.cpp'
    if msvc:
        command = [args.cxx, '/nologo', '/utf-8', '/std:c++20', '/EHsc', '/W4', '/WX',
                   '/I'+str(root/'apps/desktop/src'), str(source), '/Fe:'+str(exe), '/link', 'Advapi32.lib']
    else:
        command = [args.cxx, '-std=c++20', '-Wall', '-Wextra', '-Wpedantic', '-Werror',
                   '-I'+str(root/'apps/desktop/src'), str(source), '-o', str(exe)]
    subprocess.run(command, cwd=out, check=True)
    cases = []
    def run(action, path, expected):
        result = subprocess.run([str(exe), action, str(path)], cwd=out, timeout=15)
        assert result.returncode == expected, (action, result.returncode, expected)
    with tempfile.TemporaryDirectory(prefix='admission-', dir=out) as tmp:
        d = pathlib.Path(tmp)
        p = d/'new'; run('check', p, 0); run('check', p, 0)
        cases.append('new-private-directory-and-normal-reopen')
        run('second', p, 0)
        cases.append('same-process-second-owner-rejected')
        child = subprocess.Popen([str(exe), 'hold', str(p)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        try:
            assert child.stdout.readline().strip() == 'READY'
            run('check', p, 4)
        finally:
            child.kill(); child.wait(timeout=10)
        run('check', p, 0)
        cases.append('cross-process-lock-and-killed-owner-unlock')
        p = d/'crash'; run('crash', p, 19); run('check', p, 4)
        cases.append('crashed-intent-blocks-new-process-admission')
        p = d/'cancel'; run('cancel', p, 0); run('check', p, 4)
        cases.append('cancelled-intent-blocks-new-process-admission')
        p = d/'clean'; run('clean', p, 0); run('check', p, 0)
        completed = (p/'fixture.intent').read_bytes()
        cases.append('confirmed-absence-record-accepted-for-admission-only')
        for name, data in [('empty', b''), ('truncated', completed[:-1]), ('oversized', b'x'*513)]:
            p = d/name; run('check', p, 0)
            f = p/'record'; f.write_bytes(data); f.chmod(0o600)
            run('check', p, 4)
            cases.append(name+'-record-rejected')
        p = d/'nested'; run('check', p, 0); (p/'unexpected').mkdir(); run('check', p, 4)
        cases.append('unexpected-subdirectory-rejected')
        if not msvc:
            p = d/'public'; p.mkdir(mode=0o755); p.chmod(0o755); run('check', p, 4)
            assert (p.stat().st_mode & 0o777) == 0o755
            cases.append('insecure-existing-directory-not-repaired')
            p = d/'linked-root'; p.symlink_to(d/'clean', target_is_directory=True); run('check', p, 4)
            cases.append('symlink-directory-rejected')
            p = d/'linked-record'; run('check', p, 0)
            (p/'record').symlink_to(d/'clean'/'fixture.intent'); run('check', p, 4)
            cases.append('symlink-record-rejected')
            p = d/'hardlink'; run('check', p, 0)
            os.link(d/'clean'/'fixture.intent', p/'record'); run('check', p, 4)
            cases.append('hardlinked-record-rejected')
            p = d/'fifo'; run('check', p, 0); os.mkfifo(p/'record', 0o600); run('check', p, 4)
            cases.append('fifo-rejected-without-blocking')
            p = d/'public-record'; run('clean', p, 0); (p/'fixture.intent').chmod(0o644); run('check', p, 4)
            cases.append('public-record-rejected')
    report = {'cases': cases, 'count': len(cases), 'actual_process_locking': True,
              'windows_native_tested': msvc, 'qt_integration_built': False,
              'vss_tested': False, 'source_authority': False}
    (out/'result.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print(json.dumps(report))


if __name__ == '__main__':
    main()
