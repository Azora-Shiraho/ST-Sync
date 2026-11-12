#!/usr/bin/env python3
"""Update one fresh, hash-verified diagnostic runtime25 copy; never a live installation."""
import argparse, hashlib, json, pathlib, re, subprocess, tempfile

HERE = pathlib.Path(__file__).resolve().parent
UPSTREAM = '06bde939fb1e9c4c8d8641d810f0a916b5bce127'
BASE27 = '2dab538bfa29cb456ad0e629286996523d2eea822e4e82b87c2ff9cae9d6ae46'
def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
def checked(runtime, relative):
    parts = pathlib.PurePosixPath(relative).parts
    if not parts or any(p in ('.','..') or ':' in p or '\\' in p for p in parts):
        raise ValueError('invalid-relative-path')
    target = runtime.joinpath(*parts)
    if target.is_symlink() or not target.resolve().is_relative_to(runtime):
        raise ValueError('outside-runtime')
    return target
def verify(runtime, baseline):
    assert baseline['commit'] == UPSTREAM
    for row in baseline['files']:
        target = checked(runtime, row['path'])
        assert target.is_file() and digest(target) == row['output_sha256'], 'output mismatch: ' + row['path']
def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--runtime', required=True)
    parser.add_argument('--git', required=True)
    args = parser.parse_args()
    raw = pathlib.Path(args.runtime)
    runtime = raw.resolve(strict=True)
    root = runtime.parent
    assert not raw.is_symlink() and runtime.name == 'tavern'
    assert re.fullmatch(r'stsync-live-host-[0-9a-f]{32}', root.name)
    assert root.parent == pathlib.Path(tempfile.gettempdir()).resolve()
    assert not (root/'data').exists() and not (root/'run-store').exists(), 'fresh inactive fixture required'
    git = pathlib.Path(args.git)
    assert git.is_absolute() and git.is_file(), 'explicit installed git executable required'
    old = json.loads((HERE/'baseline25.json').read_bytes())
    new_path = HERE/'baseline27.json'
    assert digest(new_path) == BASE27
    new = json.loads(new_path.read_bytes())
    assert len(old['patches']) == 25 and len(new['patches']) == 27 and len(new['files']) == 71
    marker = json.loads((runtime/'OFFLINE_FIXTURE_ONLY.json').read_bytes())
    assert marker == {'upstream_commit':UPSTREAM,'production_enabled':False,'partial_tree':True,'full_application_consistency':False}
    verify(runtime, old)
    for i, filename in enumerate(('patch26.patch','patch27.patch'), 25):
        patch = HERE/filename
        assert digest(patch) == new['patches'][i]['sha256']
        subprocess.run([str(git),'-c','core.autocrlf=false','apply','--check',str(patch)],cwd=runtime,check=True)
        subprocess.run([str(git),'-c','core.autocrlf=false','apply',str(patch)],cwd=runtime,check=True)
    verify(runtime, new)
    print('Verified ready25 outputs, applied patches26/27, verified all71 outputs; production remains false.')
if __name__ == '__main__':
    main()
