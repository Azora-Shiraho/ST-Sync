"""Create fresh candidates with pinned SDK DXIL and original legal sidecars.

No application build, dependency installation, downloads or process execution.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import zipfile

from create_windows_variants import REPO, EXE_SHA, ANDROID_SHA, digest, isolated, safe_entry

DXIL_SHA = '95ac1bb413178c4596f49498e912c270f8f343282b63840f174cbf5154ad1557'
OLD_DXIL_SHA = '6012fcaac9d2947ed9bae8b92228f8672d517c0af2d74afb251d6ef4c40ddd4a'
INPUTS = {
    'with-environment': '8759c88414919754f1d3a556e34c827a96dece0dfec3e614d61fbd65c2e76287',
    'without-environment': 'cbc3fe26e17f028e92de89f44722c24fd92dc8b65e6dfb5d25f9a10f83aa4be7',
}
LEGAL = [
    'Windows-SDK-10.0.26100.0-license.rtf',
    'Windows-SDK-10.0.26100.0-third-party-notices.rtf',
    'DirectX-Shader-Compiler.LICENSE-from-Chromium.txt',
    'Electron.LICENSE.txt',
    'VS2022-BuildTools-terms.txt',
]


def build(args):
    source = isolated(args.source)
    output = isolated(args.output)
    dxil = Path(args.dxil).resolve(strict=True)
    if output.exists():
        raise ValueError('Choose a fresh output directory; existing candidates are immutable.')
    if digest(dxil) != DXIL_SHA:
        raise ValueError('The SDK DXIL identity does not match the approved original file.')
    material = REPO / 'docs/release/third-party'
    explanation = REPO / 'docs/release/Windows-SDK运行库分发说明.md'
    if not explanation.is_file():
        raise ValueError('Missing runtime distribution explanation.')
    notice_text = (REPO / 'THIRD_PARTY_NOTICES.md').read_text(encoding='utf-8-sig')
    linked_materials = []
    for link in re.findall(r'\]\(([^)]+)\)', notice_text):
        if '://' in link:
            continue
        path = (REPO / link.split('#')[0]).resolve(strict=True)
        if not path.is_relative_to(REPO):
            raise ValueError('Notice link escaped repository.')
        linked_materials.append(path)
    for name in LEGAL:
        if not (material / name).is_file():
            raise ValueError('Missing original legal document: ' + name)
    for variant, expected in INPUTS.items():
        archive = source / f'ST-Sync-0.1.1-Windows-x64-{variant}.zip'
        if digest(archive) != expected:
            raise ValueError('Unexpected source candidate: ' + variant)
        with zipfile.ZipFile(archive) as z:
            names = [safe_entry(i) for i in z.infolist()]
            if len(names) != len(set(names)):
                raise ValueError('Duplicate archive entries.')
            if hashlib.sha256(z.read('ST-Sync/dxil.dll')).hexdigest() != OLD_DXIL_SHA:
                raise ValueError('Unexpected original DXIL.')
            if hashlib.sha256(z.read('ST-Sync/stsync_desktop.exe')).hexdigest() != EXE_SHA:
                raise ValueError('Unexpected executable.')
    android = source / 'ST-Sync-0.1.1-code3-Android-signed.apk'
    if digest(android) != ANDROID_SHA:
        raise ValueError('Unexpected unchanged Android APK.')
    manifest = json.loads((source / 'candidate-manifest.json').read_text(encoding='utf-8-sig'))
    rows = manifest.get('windows')
    if not isinstance(rows, list) or len(rows) != 2:
        raise ValueError('Expected exactly two variant records.')
    if {x.get('variant') for x in rows} != set(INPUTS):
        raise ValueError('Unexpected variant records.')
    for row in rows:
        expected_name = f"ST-Sync-0.1.1-Windows-x64-{row['variant']}.zip"
        if row.get('path') != expected_name or row.get('sha256') != INPUTS[row['variant']]:
            raise ValueError('Unexpected manifest archive identity.')
    output.mkdir(parents=True)
    manifest.update(preparationBaseCommit='18f7d2aba702481e3636625f1d7444172952ac33',
                    status='sdk-dxil-candidates-license-review-incomplete-not-published',
                    dxilSource='Windows SDK Redist/D3D/x64/dxil.dll', dxilSha256=DXIL_SHA,
                    binaryRecompiled=False)
    comparisons = []
    for info in manifest['windows']:
        original = source / info['path']
        target = output / info['path']
        info.update(sourceVariantSha256=INPUTS[info['variant']], dxilSha256=DXIL_SHA,
                    licenseReviewComplete=False)
        updated = {'ST-Sync/dxil.dll', 'ST-Sync/package-info.json', 'ST-Sync/THIRD_PARTY_NOTICES.md'}
        with zipfile.ZipFile(original) as old, zipfile.ZipFile(
                target, 'x', compression=zipfile.ZIP_DEFLATED, compresslevel=6) as new:
            package_info = json.loads(old.read('ST-Sync/package-info.json'))
            package_info.update(dxilSha256=DXIL_SHA,
                                dxilSource='Windows SDK Redist/D3D/x64/dxil.dll',
                                licenseReviewComplete=False)
            for entry in old.infolist():
                if entry.filename in updated:
                    continue
                with old.open(entry) as reader, new.open(entry.filename, 'w', force_zip64=True) as writer:
                    shutil.copyfileobj(reader, writer, 1024 * 1024)
            new.write(dxil, 'ST-Sync/dxil.dll')
            new.writestr('ST-Sync/package-info.json', json.dumps(package_info, ensure_ascii=False, indent=2))
            new.write(REPO / 'THIRD_PARTY_NOTICES.md', 'ST-Sync/THIRD_PARTY_NOTICES.md')
            for name in LEGAL:
                new.write(material / name, 'ST-Sync/licenses/Windows-runtime/' + name)
            new.write(explanation,
                      'ST-Sync/licenses/Windows-runtime/分发说明.md')
            for path in sorted(set(linked_materials)):
                name = 'ST-Sync/' + path.relative_to(REPO).as_posix()
                if name not in old.namelist():
                    new.write(path, name)
        with zipfile.ZipFile(original) as old, zipfile.ZipFile(target) as new:
            if new.testzip() is not None:
                raise ValueError('Candidate ZIP CRC failure.')
            unchanged = [n for n in old.namelist() if n not in updated]
            if any(old.read(n) != new.read(n) for n in unchanged):
                raise ValueError('Unrelated source candidate content changed.')
            if hashlib.sha256(new.read('ST-Sync/dxil.dll')).hexdigest() != DXIL_SHA:
                raise ValueError('Replaced DXIL does not match SDK.')
            comparisons.append(dict(variant=info['variant'], unchangedEntries=len(unchanged),
                                    changedEntries=sorted(updated), crcPassed=True))
        info.update(bytes=target.stat().st_size, sha256=digest(target))
        print(info['variant'], info['sha256'], flush=True)
    shutil.copyfile(android, output / android.name)
    if digest(output / android.name) != ANDROID_SHA:
        raise ValueError('Copied Android APK identity changed.')
    (output / 'candidate-manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding='utf-8')
    (output / 'composition-verification.json').write_text(json.dumps(comparisons, indent=2), encoding='utf-8')
    lines = [f"{v['sha256']}  {v['path']}" for v in manifest['windows']]
    lines += [f'{ANDROID_SHA}  {android.name}',
              f"{digest(output / 'candidate-manifest.json')}  candidate-manifest.json"]
    (output / 'SHA256SUMS.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', default='build/delivery/0.1.1-windows-variants-20261103')
    parser.add_argument('--output', default='build/delivery/0.1.1-windows-sdk-dxil-20261104')
    parser.add_argument('--dxil', default='C:/Program Files (x86)/Windows Kits/10/Redist/D3D/x64/dxil.dll')
    build(parser.parse_args())
