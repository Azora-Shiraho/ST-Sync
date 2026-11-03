"""Create two local candidates from an immutable, verified Windows candidate.

No downloads, installation, execution of bundled tools, or removal of files.
The environment-free variant still carries the DLLs needed by ST-Sync itself.
"""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import shutil
import stat
import subprocess
import zipfile

REPO = Path(__file__).resolve().parents[2]
WINDOWS_SHA = '1a63cb1b4ff1050e72cf6cbfa9d2b9616910765673f5f8c0dc2778bd94c78d8a'
ANDROID_SHA = '3cae5607946ca3eaa31f3448f011e0cfd79698a7f2f63f6f45658109ff047662'
EXE_SHA = '704df284df0b1c8572d08e570bcc3a11b0cee4f62a452eb92ddf353114c6fb6f'


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def isolated(path):
    path = Path(path)
    if not path.is_absolute():
        path = REPO / path
    # Check lexical containment before resolving links, then resolved containment.
    build = REPO / 'build'
    if '..' in path.parts or not path.is_relative_to(build):
        raise ValueError('Only paths inside this checkout build directory are accepted.')
    path = path.resolve()
    if not path.is_relative_to(build.resolve()) or path == build.resolve():
        raise ValueError('Path escapes the isolated build directory.')
    return path


def safe_entry(info):
    name = info.filename
    raw_name = info.orig_filename
    parts = PurePosixPath(name).parts
    if ('\\' in raw_name or '\0' in raw_name or ':' in name or not parts
            or parts[0] != 'ST-Sync' or '..' in parts
            or stat.S_ISLNK(info.external_attr >> 16)):
        raise ValueError('Unsafe or unexpected ZIP entry: ' + name)
    return name


def keep_entry(name, with_environment):
    if name in ('ST-Sync/使用说明.md', 'ST-Sync/package-info.json'):
        return False
    if not with_environment and (name.startswith('ST-Sync/runtime/')
                                 or name in ('ST-Sync/NODE-LICENSE.txt', 'ST-Sync/GIT-LICENSE.txt')):
        return False
    return True


def build(args):
    source = isolated(args.source)
    android = isolated(args.android)
    output = isolated(args.output)
    if output.exists():
        raise ValueError('Output already exists; choose a fresh candidate directory.')
    if digest(source) != WINDOWS_SHA or digest(android) != ANDROID_SHA:
        raise ValueError('The approved source candidate identity does not match.')
    docs = ['docs/shared/Windows便携版使用说明.md',
            'docs/release/0.1.1-Windows双版本候选.md',
            'docs/release/0.1.1-许可采用与材料缺口.md',
            'docs/release/0.1.1-第三方许可补充核查.md',
            'docs/release/0.1.1-运行时组件按需下载核查.md']
    project_materials = ['LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md'] + docs
    for name in project_materials:
        if not (REPO / name).is_file():
            raise ValueError('Missing documentation or license: ' + name)
    standard = REPO / 'build/evidence/third-party-notices-draft-20261103/licenses/qt-standard'
    closure = REPO / 'build/evidence/license-closure-20261103'
    qt_notices = list(standard.glob('*.txt'))
    qt_notices += [closure / 'licenses/Qt-HPND-XSVG.txt']
    if len(qt_notices) < 10 or any(not p.is_file() for p in qt_notices):
        raise ValueError('Collected Qt license originals are required; no automatic download is performed.')
    attributions = REPO / 'build/evidence/third-party-notices-draft-20261103/qt-component-attributions.json'
    if not attributions.is_file():
        raise ValueError('Missing collected Qt attributions.')
    with zipfile.ZipFile(source) as original:
        entries = original.infolist()
        names = [safe_entry(i) for i in entries]
        if len(names) != len(set(names)):
            raise ValueError('Duplicate source ZIP entries.')
        if hashlib.sha256(original.read('ST-Sync/stsync_desktop.exe')).hexdigest() != EXE_SHA:
            raise ValueError('Unexpected executable.')
        # Validate before creating output, so rejected input leaves no partial candidate.
        if any(n in names for n in ['ST-Sync/LICENSE', 'ST-Sync/NOTICE', 'ST-Sync/THIRD_PARTY_NOTICES.md']):
            raise ValueError('Source already has project license sidecars; review before repackaging.')
        output.mkdir(parents=True)
        variants = []
        for label, bundled in [('with-environment', True), ('without-environment', False)]:
            path = output / f'ST-Sync-0.1.1-Windows-x64-{label}.zip'
            info = dict(version='0.1.1', variant=label, includesNode=bundled, includesNpm=bundled,
                        includesGit=bundled, includesSillyTavern=False, retainsGitWorkflow=True,
                        windowsCodeCommit='be8e79b79c9c3b3dc449c7ffec04f7c612286b5f',
                        executableSha256=EXE_SHA, sourceArchiveSha256=WINDOWS_SHA,
                        requiredExternalTools=[] if bundled else ['Node.js', 'npm', 'Git'],
                        testedToolVersions={'node':'24.22.1','npm':'11.19.1','git':'2.52.0.windows.1'},
                        licenseReviewComplete=False, oldBinaryUpgradeVerified=False,
                        releasePublished=False)
            with zipfile.ZipFile(path, 'x', compression=zipfile.ZIP_DEFLATED, compresslevel=6) as target:
                for entry in entries:
                    if not keep_entry(entry.filename, bundled):
                        continue
                    with original.open(entry) as reader, target.open(entry.filename, 'w', force_zip64=True) as writer:
                        shutil.copyfileobj(reader, writer, 1024 * 1024)
                for name in project_materials:
                    target.write(REPO / name, 'ST-Sync/' + name)
                for notice in qt_notices:
                    target.write(notice, 'ST-Sync/licenses/Qt/' + notice.name)
                target.write(attributions, 'ST-Sync/licenses/Qt/attributions.json')
                target.writestr('ST-Sync/package-info.json', json.dumps(info, ensure_ascii=False, indent=2))
                explanation = ('本包包含Node.js/npm与Git。' if bundled else
                               '本包不包含Node.js/npm与Git；请先自行安装并保证程序可从PATH或受支持的常见安装位置找到它们，之后重新打开ST-Sync。')
                text = ('# ST-Sync Windows 0.1.1 新装候选\n\n' + explanation
                        + '\n\n两版都保留Git安装/更新流程，包含应用所需Qt/MSVC DLL。'
                        + '不自动下载或安装缺失工具；下载酒馆与安装依赖仍需网络。'
                        + '\n\n解压完整目录后运行stsync_desktop.exe。详细步骤见docs/shared/Windows便携版使用说明.md，'
                        + '版本区别见docs/release/0.1.1-Windows双版本候选.md。'
                        + '\n\n本包尚未正式发布，面向新装；旧二进制升级未验。许可材料仍有缺口，见THIRD_PARTY_NOTICES.md。'
                        + '其中未随本变体携带的工具仅为外部依赖说明，实际组件以package-info.json为准。\n')
                target.writestr('ST-Sync/使用说明.md', text)
            variants.append({'path':path.name,'bytes':path.stat().st_size,'sha256':digest(path),**info})
            print(label + ' ready', flush=True)
    android_copy = output / 'ST-Sync-0.1.1-code3-Android-signed.apk'
    shutil.copyfile(android, android_copy)
    manifest = dict(status='local-candidates-license-review-incomplete-not-published',
                    preparationBaseCommit=subprocess.check_output(['git','rev-parse','HEAD'],cwd=REPO,text=True).strip(),
                    binaryRecompiled=False, sourceArchiveSha256=WINDOWS_SHA, windows=variants,
                    android={'path':android_copy.name,'bytes':android_copy.stat().st_size,
                             'sha256':digest(android_copy),'versionCode':3,'includesEnvironment':True,
                             'sourceCommit':'fd7784bf9ec67282b38ba9ef4503f4602e42c1f3'})
    (output / 'candidate-manifest.json').write_text(json.dumps(manifest,ensure_ascii=False,indent=2),encoding='utf-8')
    sums = [f"{v['sha256']}  {v['path']}" for v in variants]
    sums += [f'{digest(android_copy)}  {android_copy.name}',
             f"{digest(output/'candidate-manifest.json')}  candidate-manifest.json"]
    (output/'SHA256SUMS.txt').write_text('\n'.join(sums)+'\n',encoding='utf-8')
    print(str(output), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    base = 'build/delivery/0.1.1-windows-android-code3-frozen-20261103/'
    parser.add_argument('--source', default=base+'windows/ST-Sync-0.1.1-Windows-x64-portable.zip')
    parser.add_argument('--android', default=base+'android/ST-Sync-0.1.1-code3-Android-signed.apk')
    parser.add_argument('--output', default='build/delivery/0.1.1-windows-variants-20261103')
    build(parser.parse_args())
