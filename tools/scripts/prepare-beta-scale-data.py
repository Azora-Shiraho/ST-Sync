"""Create isolated synthetic scale data only after the managed source is stopped.

Default: build/beta-tavern/data/stsync-scale-20261115 (must not exist).
--check: a small sample under build/evidence, without touching the source.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import uuid

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'build/beta-tavern'
TARGET = SOURCE / 'data/stsync-scale-20261115'
EVIDENCE = ROOT / 'build/evidence'
MIB = 1024 * 1024


def safe(path, allowed):
    path = path.absolute()
    allowed = allowed.absolute()
    if not path.is_relative_to(allowed):
        raise RuntimeError('Path is outside the isolated root')
    for part in [path, *path.parents]:
        try:
            info = part.lstat()
        except FileNotFoundError:
            continue
        if stat.S_ISLNK(info.st_mode) or getattr(info, 'st_file_attributes', 0) & 0x400:
            raise RuntimeError('Links and reparse points are not allowed')
    return path


def stopped():
    records = list((ROOT / 'build/beta-state/run').glob('instance-*.json'))
    matching = []
    for path in records:
        safe(path, ROOT / 'build/beta-state/run')
        value = json.loads(path.read_text(encoding='utf-8'))
        record = value.get('record', {})
        if Path(record.get('working_directory', '')).absolute() == SOURCE:
            matching.append(value)
    if not matching or any(v.get('intent', {}).get('intent') != 'stopped' or
                           not v.get('record', {}).get('stopped_utc') for v in matching):
        raise RuntimeError('The managed source must have a completed stop record')
    # Do not print process command lines or credentials. Reject any repository
    # runtime Node process, including a launch whose run record is not saved yet.
    script = """
$r=$env:STSYNC_SCALE_REPO
$p=@(Get-CimInstance Win32_Process -Filter "Name='node.exe'" -ErrorAction Stop | Where-Object {
  !$_.ExecutablePath -or $_.ExecutablePath.StartsWith($r+'\\',[StringComparison]::OrdinalIgnoreCase) -or
  ($_.CommandLine -and $_.CommandLine.Contains($r))
})
if($p.Count){exit 1}
"""
    environment = dict(os.environ, STSYNC_SCALE_REPO=str(ROOT))
    subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', script],
                   env=environment, check=True, capture_output=True)


def counts(path):
    result = dict(files=0, directories=0, bytes=0)
    for folder, directories, files in os.walk(path, followlinks=False):
        safe(Path(folder), path)
        for name in directories:
            safe(Path(folder) / name, path)
        result['directories'] += len(directories)
        for name in files:
            file = safe(Path(folder) / name, path)
            info = file.stat()
            if not stat.S_ISREG(info.st_mode):
                raise RuntimeError('Non-regular file in source tree')
            result['files'] += 1
            result['bytes'] += info.st_size
    result['items'] = result['files'] + result['directories']
    return result


def generate(target, manifest, files, directories, total, large):
    if target.exists() or manifest.exists():
        raise RuntimeError('Output already exists; no overwrite or cleanup is performed')
    target.mkdir()
    for index in range(directories):
        (target / f'bucket-{index:03d}').mkdir()
    quotient, remainder = divmod(total - large, files - 1)
    written = 0
    with manifest.open('x', encoding='utf-8', newline='\n') as listing:
        for index in range(files):
            size = large if index == 0 else quotient + (index <= remainder)
            name = f'bucket-{index % directories:03d}/synthetic-{index:05d}.bin'
            digest = hashlib.sha256()
            with (target / name).open('xb') as output:
                remaining = size
                while remaining:
                    # Real random bytes are written sequentially: no sparse seeks,
                    # compression tricks, personal input, or whole-file buffering.
                    block = os.urandom(min(MIB, remaining))
                    output.write(block)
                    digest.update(block)
                    remaining -= len(block)
                output.flush()
                os.fsync(output.fileno())
            listing.write(json.dumps(dict(path=name, bytes=size, sha256=digest.hexdigest())) + '\n')
            written += size
        listing.flush()
        os.fsync(listing.fileno())
    assert written == total
    return dict(files=files, directories=directories + 1, items=files + directories + 1,
                bytes=written, largestFileBytes=large)


def main():
    check = sys.argv[1:] == ['--check']
    if sys.argv[1:] and not check:
        raise RuntimeError('Only --check is supported; the full target is fixed')
    safe(SOURCE, ROOT / 'build')
    safe(EVIDENCE, ROOT / 'build')
    EVIDENCE.mkdir(exist_ok=True)
    if check:
        target = safe(EVIDENCE / ('scale-generator-check-' + uuid.uuid4().hex), EVIDENCE)
        manifest = target.with_suffix('.jsonl')
        added = generate(target, manifest, 16, 4, 4 * MIB, MIB)
        for line in manifest.read_text().splitlines():
            item = json.loads(line)
            with (target / item['path']).open('rb') as source:
                assert hashlib.file_digest(source, 'sha256').hexdigest() == item['sha256']
        assert counts(target)['bytes'] == added['bytes']
        print(json.dumps(dict(check='passed', sample=str(target), added=added)))
        return
    if os.name != 'nt':
        raise RuntimeError('The full fixture requires the Windows source stop check')
    safe(TARGET, SOURCE / 'data')
    stopped()
    if shutil.disk_usage(TARGET.parent).free < 2362232013 + 64 * MIB:
        raise RuntimeError('Insufficient space for the full synthetic fixture')
    before = counts(SOURCE)
    manifest = safe(EVIDENCE / 'beta-scale-data-manifest.jsonl', EVIDENCE)
    summary = safe(EVIDENCE / 'beta-scale-data-summary.json', EVIDENCE)
    if summary.exists():
        raise RuntimeError('Scale summary already exists')
    added = generate(TARGET, manifest, 32000, 128, 2362232013, 207 * MIB)
    stopped()
    after = counts(SOURCE)
    assert after['bytes'] - before['bytes'] == added['bytes']
    assert after['items'] - before['items'] == added['items']
    with summary.open('x', encoding='utf-8') as output:
        json.dump(dict(sourceBefore=before, dataAdded=added, sourceAfter=after,
                       manifest=str(manifest), target=str(TARGET)), output, indent=2)
    print(json.dumps(dict(summary=str(summary), dataAdded=added, sourceAfter=after)))


if __name__ == '__main__':
    main()
