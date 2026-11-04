"""Collect existing Android code3 source and legal material, offline.

Does not modify the APK, install anything, run Gradle or access any device.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import zipfile

from create_windows_variants import REPO, ANDROID_SHA, digest, isolated

BASE = 'fd7784bf9ec67282b38ba9ef4503f4602e42c1f3'


def embedded_sources(apk):
    """Validate actual APK contents; omitted Tavern is not a bundled component."""
    components = json.loads(apk.read('assets/embedded-components.json').decode('utf-8-sig'))
    bundled = 'assets/embedded-tavern.zip' in apk.namelist()
    distribution = components.get('distribution', 'bundled')
    if distribution not in ('bundled', 'download') or bundled != (distribution == 'bundled'):
        raise ValueError('APK distribution and Tavern contents disagree.')
    if not bundled and components.get('bundleDigest'):
        raise ValueError('Download APK must not declare an embedded Tavern digest.')
    rows = [('assets/npm.zip', 'sources/npm.zip', 'npmDigest')]
    if bundled:
        rows.append(('assets/embedded-tavern.zip', 'sources/embedded-tavern.zip', 'bundleDigest'))
    validated = []
    for entry, target, key in rows:
        data = apk.read(entry)
        if hashlib.sha256(data).hexdigest().lower() != components[key].lower():
            raise ValueError('Embedded source manifest mismatch: ' + entry)
        validated.append((target, data))
    return components, bundled, validated


def collect(args):
    output = isolated(args.output)
    apk = isolated(args.apk)
    if output.exists():
        raise ValueError('Choose a fresh output directory.')
    if digest(apk) != args.apk_sha256:
        raise ValueError('Unexpected Android APK.')
    with zipfile.ZipFile(apk) as archive:
        components, bundled, embedded = embedded_sources(archive)
    closure = REPO / 'build/evidence/license-closure-20261103'
    draft = REPO / 'build/evidence/third-party-notices-draft-20261103'
    sources = sorted((closure / 'supplemental/android-sources').glob('*-sources.jar'))
    if len(sources) != 56:
        raise ValueError('Expected 56 already collected source artifacts.')
    inventory = json.loads((closure / 'android-runtime-license-inventory.json').read_text(encoding='utf-8-sig'))
    if len(inventory) != 57:
        raise ValueError('Unexpected runtime inventory.')
    for path, expected in [
        (closure / 'downloads/mobile-recipe-d4aedf536d.tar.gz',
         '5a8c112e3077f3c78fed6559178c732c7f1660ef3338c7b64588c09ef9386b9b'),
        (closure / 'supplemental/node-source.tar.xz',
         '4f5379796280cdaeb0c2f358fd04b6a16cc4fb7dfa83b5a8c91a9d963b435231'),
    ]:
        if digest(path) != expected:
            raise ValueError('Previously collected fixed source identity changed: ' + path.name)
    output.mkdir(parents=True)
    payload = output / 'materials'
    payload.mkdir()
    def copy(source, target):
        destination = payload / target
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)
    for group in ['android-npm', 'NDK-r27', 'nodejs-mobile'] + (['android-tavern'] if bundled else []):
        for p in (draft / 'licenses' / group).rglob('*'):
            if p.is_file():
                copy(p, Path('licenses') / group / p.relative_to(draft / 'licenses' / group))
    for p in sources:
        with zipfile.ZipFile(p) as z:
            if z.testzip() is not None:
                raise ValueError('Source JAR CRC failure.')
        copy(p, Path('sources/android-runtime') / p.name)
    for p in (closure / 'android-metadata').rglob('*'):
        if p.is_file():
            copy(p, Path('metadata/maven') / p.relative_to(closure / 'android-metadata'))
    for source, target in [
        (closure / 'downloads/mobile-recipe-d4aedf536d.tar.gz', 'sources/mobile-recipe-d4aedf536d.tar.gz'),
        (closure / 'supplemental/node-source.tar.xz', 'sources/node-v24.22.1.tar.xz'),
        (closure / 'supplemental/node-SHASUMS256.txt', 'sources/node-SHASUMS256.txt'),
        (closure / 'android-source-copyrights.json', 'metadata/android-source-copyrights.json'),
        (closure / 'mobile-binary-binding.json', 'metadata/mobile-binary-binding.json'),
        (closure / 'mobile-recipe-binding.json', 'metadata/mobile-recipe-binding.json'),
        (REPO / 'LICENSE', 'project/LICENSE'),
        (REPO / 'NOTICE', 'project/NOTICE'),
    ]:
        copy(source, target)
    public_inventory = []
    for row in inventory:
        row = dict(row)
        path = Path(row.pop('file'))
        if digest(path) != row['sha256']:
            raise ValueError('Runtime artifact changed: ' + path.name)
        row['artifactFilename'] = path.name
        public_inventory.append(row)
    (payload / 'metadata/runtime-inventory.json').write_text(
        json.dumps(public_inventory, ensure_ascii=False, indent=2), encoding='utf-8')
    js = json.loads((draft / 'javascript-package-metadata.json').read_text(encoding='utf-8-sig'))
    js = [x for x in js if not x['archive'].startswith('windows')
          and (bundled or 'tavern' not in x['archive'].lower())]
    (payload / 'metadata/javascript-packages.json').write_text(json.dumps(js, ensure_ascii=False, indent=2), encoding='utf-8')
    native = []
    with zipfile.ZipFile(apk) as z:
        for target, data in embedded:
            (payload / target).parent.mkdir(parents=True, exist_ok=True)
            (payload / target).write_bytes(data)
        (payload / 'metadata/embedded-components.json').write_text(json.dumps(components, indent=2), encoding='utf-8')
        ndk = Path('D:/Android/Sdk/ndk/27.0.12077973/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/lib')
        for abi, triple in [('arm64-v8a', 'aarch64-linux-android'), ('x86_64', 'x86_64-linux-android')]:
            name = f'lib/{abi}/libc++_shared.so'
            expected = hashlib.sha256(z.read(name)).hexdigest()
            source = ndk / triple / 'libc++_shared.so'
            native.append(dict(component=name, apkSha256=expected, ndkVersion='27.0.12077973',
                               sdkSha256=digest(source), byteIdentical=digest(source) == expected))
    archive = payload / 'sources' / f'stsync-android-{args.source_commit}.tar'
    subprocess.run(['git', 'archive', '--format=tar', '--output=' + str(archive), args.source_commit,
                    'apps/android', 'jni', 'core', 'protocol', 'tools/android',
                    'CMakeLists.txt', 'CMakePresets.json'], cwd=REPO, check=True)
    manifest = dict(scope='Existing Android source/legal material collection; not complete legal clearance',
                    apkSha256=args.apk_sha256, sourceCommit=args.source_commit, tavernBundled=bundled, runtimeArtifactRows=len(inventory),
                    distinctRuntimeCoordinates=len({(x['group'], x['name'], x['version']) for x in inventory}),
                    sourceJars=len(sources), javascriptMetadataRows=len(js), nativeRuntimeBinding=native,
                    gaps=['graphics-path 1.0.1 sources.jar contains Kotlin, not complete native C++/embedded third-party source notices',
                          'Mobile Node recipe and official base source collected; no Linux/NDK r27d rebuild performed',
                          ('SillyTavern embedded sources/dependencies and host implementation collected; combined distribution obligations need final review'
                           if bundled else 'Tavern is downloaded separately; downloaded source/dependency notices require separate review'),
                          'Source and notices must be delivered alongside exact APK; no public delivery created'],
                    files=[dict(path=p.relative_to(payload).as_posix(), bytes=p.stat().st_size, sha256=digest(p))
                           for p in sorted(payload.rglob('*')) if p.is_file()])
    (payload / 'materials-manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding='utf-8')
    bundle = output / 'ST-Sync-code3-Android-source-and-notices.zip'
    with zipfile.ZipFile(bundle, 'x', compression=zipfile.ZIP_STORED, allowZip64=True) as z:
        for p in sorted(payload.rglob('*')):
            if p.is_file():
                z.write(p, p.relative_to(payload).as_posix())
    with zipfile.ZipFile(bundle) as z:
        if z.testzip() is not None:
            raise ValueError('Material ZIP CRC failure.')
    receipt = dict(path=bundle.name, bytes=bundle.stat().st_size, sha256=digest(bundle),
                   fileCount=len(manifest['files']) + 1, crcPassed=True)
    (output / 'bundle-receipt.json').write_text(json.dumps(receipt, indent=2), encoding='utf-8')
    print(json.dumps(receipt), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--apk-sha256', default=ANDROID_SHA, help='Exact SHA-256 of the candidate APK')
    parser.add_argument('--source-commit', default=BASE, help='Exact application source commit matching the APK')
    parser.add_argument('--apk', default='build/delivery/0.1.1-windows-variants-20261103/ST-Sync-0.1.1-code3-Android-signed.apk')
    parser.add_argument('--output', default='build/delivery/0.1.1-android-license-materials-20261104')
    collect(parser.parse_args())
