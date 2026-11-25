"""Collect an explicitly identified Android APK's source and historical materials.

Does not modify the APK, install anything, run Gradle or access any device.
The fixed 0.1.1 dependency materials are not verified against a newer APK.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import zipfile

from create_windows_variants import REPO, digest, isolated

SOURCE_PATHS = (
    'apps/android', 'jni', 'core', 'protocol', 'material', 'tools/android',
    'tests/fixtures', 'cmake', 'CMakeLists.txt', 'CMakePresets.json', 'LICENSE', 'NOTICE',
)


def apk_identity(apk, aapt):
    """Read the packaged identity, never infer it from a filename or Gradle defaults."""
    result = subprocess.run([str(aapt), 'dump', 'badging', str(apk)], check=True,
                            capture_output=True, text=True, encoding='utf-8')
    lines = [line for line in result.stdout.splitlines() if line.startswith('package:')]
    if len(lines) != 1:
        raise ValueError('Expected one APK package identity from aapt.')
    values = {}
    for key in ('name', 'versionCode', 'versionName'):
        matches = re.findall(r"(?:^|\s)" + key + r"='([^']*)'", lines[0])
        if len(matches) != 1:
            raise ValueError('Missing or ambiguous APK identity: ' + key)
        values[key] = matches[0]
    if not re.fullmatch(r'[A-Za-z][A-Za-z0-9_]*(?:\.[A-Za-z][A-Za-z0-9_]*)+', values['name']):
        raise ValueError('Invalid APK package name.')
    if not re.fullmatch(r'[1-9][0-9]*', values['versionCode']) or int(values['versionCode']) > 2100000000:
        raise ValueError('Invalid APK version code.')
    if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,39}', values['versionName']):
        raise ValueError('APK version name cannot be used in a safe material filename.')
    return dict(packageName=values['name'], versionName=values['versionName'],
                versionCode=int(values['versionCode']))


def validate_source_commit(repo, source_commit, *, source_paths=SOURCE_PATHS):
    if not re.fullmatch(r'[0-9a-fA-F]{40}', source_commit):
        raise ValueError('Provide the full 40-character source commit; refs and short SHAs are rejected.')
    source_commit = source_commit.lower()
    resolved = subprocess.run(['git', 'rev-parse', '--verify', source_commit + '^{commit}'],
                              cwd=repo, check=True, capture_output=True, text=True).stdout.strip()
    if resolved != source_commit:
        raise ValueError('Source identity is not a commit object.')
    for path in source_paths:
        subprocess.run(['git', 'cat-file', '-e', source_commit + ':' + path],
                       cwd=repo, check=True, capture_output=True)
    return source_commit


def archive_project_sources(repo, source_commit, archive, *, source_paths=SOURCE_PATHS):
    subprocess.run(['git', 'archive', '--format=tar', '--output=' + str(archive),
                    source_commit, *source_paths], cwd=repo, check=True)


def copy_project_licenses(repo, source_commit, output):
    output.mkdir(parents=True, exist_ok=True)
    for name in ('LICENSE', 'NOTICE'):
        content = subprocess.run(['git', 'cat-file', 'blob', source_commit + ':' + name],
                                 cwd=repo, check=True, capture_output=True).stdout
        (output / name).write_bytes(content)


def candidate_metadata(identity, apk_sha256, source_commit):
    return dict(
        **identity, apkSha256=apk_sha256, sourceCommit=source_commit,
        sourcePaths=list(SOURCE_PATHS),
        sourceScope='Tracked Android build sources and shared inputs; not the full desktop project or generated runtime/toolchain',
        apkSourceBinding='Source commit supplied by caller and Git object verified; APK-to-source correspondence not independently verified',
        dependencyMaterials=dict(
            origin='Historical 0.1.1 closure and notices from 2026-11-03',
            verifiedForCandidate=False, completeCorrespondingSourceVerified=False,
            inventoryScope='Fixed 56 source JARs and 57 inventory rows; not resolved from this APK',
            ndkScope='Fixed local NDK 27.0.12077973 paths; digest observations are not a new build provenance review'),
    )


def material_filename(identity):
    return f"ST-Sync-{identity['versionName']}-code{identity['versionCode']}-Android-source-and-notices.zip"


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
    if not re.fullmatch(r'[0-9a-fA-F]{64}', args.apk_sha256):
        raise ValueError('Provide the full APK SHA-256 digest.')
    args.apk_sha256 = args.apk_sha256.lower()
    if digest(apk) != args.apk_sha256:
        raise ValueError('Unexpected Android APK.')
    identity = apk_identity(apk, args.aapt)
    source_commit = validate_source_commit(REPO, args.source_commit)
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
    ]:
        copy(source, target)
    copy_project_licenses(REPO, source_commit, payload / 'project')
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
    archive = payload / 'sources' / f'stsync-android-{source_commit}.tar'
    archive_project_sources(REPO, source_commit, archive)
    if digest(apk) != args.apk_sha256:
        raise ValueError('APK changed during material collection.')
    manifest = dict(scope='Candidate source plus historical dependency materials; not complete legal clearance or candidate dependency verification',
                    **candidate_metadata(identity, args.apk_sha256, source_commit),
                    tavernBundled=bundled, runtimeArtifactRows=len(inventory),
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
    bundle = output / material_filename(identity)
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


def argument_parser():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--apk-sha256', required=True, help='Exact SHA-256 of the candidate APK; historical defaults are intentionally removed')
    parser.add_argument('--source-commit', required=True, help='Full 40-character application commit supplied as matching the APK')
    parser.add_argument('--apk', required=True, help='Candidate APK inside this checkout build directory')
    parser.add_argument('--output', required=True, help='Fresh output directory inside this checkout build directory')
    parser.add_argument('--aapt', required=True, help='Existing Android SDK aapt executable used to read the actual APK identity')
    return parser


if __name__ == '__main__':
    collect(argument_parser().parse_args())
