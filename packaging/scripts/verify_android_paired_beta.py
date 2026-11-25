"""Verify both signed Beta APKs before any installation or distribution."""

import argparse
import hashlib
import json
import re
import shutil
import subprocess
import zipfile
from pathlib import Path

from collect_android_license_materials import (
    SOURCE_PATHS, apk_identity, archive_project_sources, embedded_sources, validate_source_commit,
)
from create_windows_variants import REPO, digest, isolated

VERSION = '0.1.2-beta.1'
STABLE_APK = '3cae5607946ca3eaa31f3448f011e0cfd79698a7f2f63f6f45658109ff047662'
ABI = {'arm64-v8a', 'x86_64'}
ASSETS = {'assets/embedded-components.json', 'assets/npm.zip', 'assets/candidate-baseline.json',
          'assets/candidate-overlay.zip', 'assets/candidate-sources.zip'}
# Include the shared Android build inputs, not the desktop fixtures or test dependencies.
BETA_SOURCE_PATHS = SOURCE_PATHS + (
    'integrations/sillytavern/android-1.19.1',
    'integrations/sillytavern/patches',
    'integrations/sillytavern/prepare_candidate.py',
    'integrations/sillytavern/LICENSE-AGPL-3.0.txt',
)
LOCAL_LIBS = {'libstsync_jni.so', 'libstsync_node_host.so'}


def tool(executable, *args):
    return subprocess.run([str(executable), *map(str, args)], check=True, capture_output=True,
                          text=True, encoding='utf-8').stdout


def certificate(apk, signer):
    output = tool(signer, 'verify', '--print-certs', apk)
    signs = re.findall(r'^Signer #\d+ certificate SHA-256 digest: ([0-9a-f]{64})\s*$', output, re.M)
    if len(signs) != 1 or re.search(r'^Signer #\d+ certificate DN: .*CN=Android Debug(?:,|$)', output, re.M):
        raise ValueError('Expected one non-debug release signer.')
    return signs[0]


def verify_release(apk, package, aapt):
    if apk_identity(apk, aapt) != dict(packageName=package, versionName=VERSION, versionCode=4):
        raise ValueError('Unexpected Beta APK identity: ' + apk.name)
    if re.search(r'^application-debuggable(?:\s|$)', tool(aapt, 'dump', 'badging', apk), re.M):
        raise ValueError('Debuggable APK is not accepted: ' + apk.name)
    with zipfile.ZipFile(apk) as archive:
        names = set(archive.namelist())
        if len(names) != len(archive.namelist()) or not ASSETS.issubset(names):
            raise ValueError('Duplicate entries or missing embedded runtime material.')
        libs = {name for name in names if name.startswith('lib/') and name.endswith('.so')}
        if {name.split('/')[1] for name in libs} != ABI:
            raise ValueError('Unexpected ABI set.')
        for abi in ABI:
            required = {'libstsync_jni.so', 'libstsync_node_host.so', 'libnode.so', 'libc++_shared.so'}
            if {f'lib/{abi}/{name}' for name in required} - libs:
                raise ValueError('Missing required native runtime for ' + abi)
        dex = {name for name in names if re.fullmatch(r'classes\d*\.dex', name)}
        if not dex or any(b'.paired-qa-drop-after-apply' in archive.read(name) for name in dex):
            raise ValueError('No DEX or a prohibited fault-injection marker was packaged.')
        verify_tavern_pin(archive)
        runtime_assets = {name for name in names if name.startswith('assets/') and name.endswith('.zip')}
        return libs, ASSETS | runtime_assets


def verify_tavern_pin(archive):
    manifest = json.loads(archive.read('assets/embedded-components.json').decode('utf-8-sig'))
    expected = {
        'sourceCommit': '82b64a45c34facbc98ff4b9f33c067d3ccab6a17',
        'sourceDigest': 'a3feec14b1f729f9de691d8e247bb8b1c10114d097d7725520d729edb975c25b',
        'lockDigest': 'a295d25687263c7807018119333eeb93d22c531f998a753a76f8613b09af1877',
    }
    baseline = 'c627f8783b22c87e77c922b09560b9a28f2401ad0ca8dd852f8e83462508bf3e'
    if (any(str(manifest.get(key, '')).lower() != value for key, value in expected.items())
            or member_hash(archive, 'assets/candidate-baseline.json') != baseline):
        raise ValueError('The build does not carry the pinned SillyTavern 1.19.1 sources and overlay.')


def member_hash(zip_path, name):
    with zip_path.open(name) as member:
        return hashlib.file_digest(member, 'sha256').hexdigest()


def verify(args):
    stable, beta, acceptance, output = map(isolated, (args.stable, args.beta, args.acceptance, args.output))
    if output.exists() or len({stable, beta, acceptance}) != 3:
        raise ValueError('Provide distinct original APKs and a fresh output directory.')
    source = validate_source_commit(REPO, args.source_commit, source_paths=BETA_SOURCE_PATHS)
    if digest(stable) != STABLE_APK:
        raise ValueError('The signing reference must be the exact published Android 0.1.1 APK.')
    stable_cert = certificate(stable, args.apksigner)
    for apk in (beta, acceptance):
        if certificate(apk, args.apksigner) != stable_cert:
            raise ValueError('The APK signer does not match the published app: ' + apk.name)
    beta_pkg = 'stsync.android'
    test_pkg = beta_pkg + '.releasebetaacceptance'
    beta_libs, beta_assets = verify_release(beta, beta_pkg, args.aapt)
    test_libs, test_assets = verify_release(acceptance, test_pkg, args.aapt)
    if beta_libs != test_libs or beta_assets != test_assets:
        raise ValueError('The isolated APK must carry the same native runtime and asset roster.')
    with zipfile.ZipFile(stable) as old, zipfile.ZipFile(beta) as released, zipfile.ZipFile(acceptance) as test:
        for name in sorted(beta_libs | beta_assets):
            expected = member_hash(released, name)
            if member_hash(test, name) != expected:
                raise ValueError('Release APK and isolated twin differ in ' + name)
            if name in beta_libs and Path(name).name not in LOCAL_LIBS:
                if name not in old.namelist() or member_hash(old, name) != expected:
                    raise ValueError('Different third-party native library needs new provenance: ' + name)
        _, bundled, _ = embedded_sources(released)
        if not bundled:
            raise ValueError('The Android Beta is the bundled Tavern/Node distribution.')
        # Source archives in the paired Beta must accompany the exact delivery.
        # Older Android project/source attachments do not describe this build.
        output.mkdir(parents=True)
        archive = output / f'ST-Sync-{VERSION}-Android-sources.tar'
        archive_project_sources(REPO, source, archive, source_paths=BETA_SOURCE_PATHS)
        with released.open('assets/candidate-sources.zip') as payload, (output / 'Android-candidate-sources.zip').open('xb') as dst:
            shutil.copyfileobj(payload, dst)
    result = dict(sourceCommit=source, signerSha256=stable_cert, runtimeValidated=False,
                  releasePublished=False, android=dict(packageName=beta_pkg, file=beta.name, sha256=digest(beta)),
                  acceptance=dict(packageName=test_pkg, file=acceptance.name, sha256=digest(acceptance)),
                  sourceAttachments=[dict(file=p.name, sha256=digest(p)) for p in sorted(output.iterdir())])
    (output / 'android-candidate-manifest.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('stable', 'beta', 'acceptance', 'output', 'source-commit', 'aapt', 'apksigner'):
        parser.add_argument('--' + name, required=True)
    verify(parser.parse_args())
