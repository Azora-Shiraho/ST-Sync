"""Build verified Windows variants; never execute, download or upload assets.

All input/output paths must be inside this checkout's build directory.
The pinned materials manifest has files with source, archivePath and sha256.
For an archive lacking codeCommit, supply a pinned source-provenance JSON with
codeCommit, sourceArchiveSha256, executableSha256 and helperSha256. This is an
explicit external build attestation, not inferred from the packaging checkout.
"""
import argparse
import copy
import hashlib
import json
import re
import shutil
import zipfile

from create_windows_variants import digest, isolated, keep_entry, safe_entry

APP = 'ST-Sync/stsync_desktop.exe'
HELPER = 'ST-Sync/stsync_owned_helper_diagnostic.exe'
GENERATED = {'ST-Sync/package-info.json', 'ST-Sync/使用说明.md'}
REQUIRED = {APP, HELPER, 'ST-Sync/Qt6Core.dll', 'ST-Sync/Qt6Gui.dll',
            'ST-Sync/Qt6Widgets.dll', 'ST-Sync/Qt6Network.dll',
            'ST-Sync/platforms/qwindows.dll', 'ST-Sync/vcruntime140.dll',
            'ST-Sync/vcruntime140_1.dll', 'ST-Sync/msvcp140.dll',
            'ST-Sync/LICENSE', 'ST-Sync/NOTICE', 'ST-Sync/THIRD_PARTY_NOTICES.md',
            'ST-Sync/licenses/Qt/attributions.json',
            'ST-Sync/runtime/nodejs/node.exe', 'ST-Sync/runtime/nodejs/npm.cmd',
            'ST-Sync/runtime/git/cmd/git.exe', 'ST-Sync/NODE-LICENSE.txt',
            'ST-Sync/GIT-LICENSE.txt'}


def sha(value):
    if not re.fullmatch(r'[0-9a-f]{64}', value):
        raise argparse.ArgumentTypeError('Expected a lowercase SHA256 digest.')
    return value


def pinned_json(path, expected):
    data = isolated(path).read_bytes()
    if hashlib.sha256(data).hexdigest() != expected:
        raise ValueError('Pinned JSON digest mismatch: ' + str(path))
    return json.loads(data.decode('utf-8-sig'))


def zip_digest(archive, name):
    with archive.open(name) as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def checked_names(entries):
    names = [safe_entry(entry) for entry in entries]
    keys = [name.rstrip('/').casefold() for name in names]
    if len(keys) != len(set(keys)):
        raise ValueError('Duplicate or case-colliding archive entries.')
    for name in names:
        if any(part.endswith((' ', '.')) for part in name.rstrip('/').split('/')):
            raise ValueError('Ambiguous Windows archive path: ' + name)
    return names


def build(args):
    if not re.fullmatch(r'\d+\.\d+\.\d+(?:-[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?', args.version):
        raise ValueError('Invalid release version.')
    if not re.fullmatch(r'[0-9a-f]{40}', args.code_commit):
        raise ValueError('Expected an immutable full code commit.')
    source, output = isolated(args.source), isolated(args.output)
    if output.exists():
        raise ValueError('Output exists; choose a fresh directory.')
    if digest(source) != args.source_sha256:
        raise ValueError('Source archive digest mismatch.')
    materials = pinned_json(args.materials, args.materials_sha256)
    overlays = {}
    for item in materials['files']:
        name = safe_entry(zipfile.ZipInfo(item['archivePath']))
        if name in overlays or name in GENERATED or not (name in {
                'ST-Sync/LICENSE', 'ST-Sync/NOTICE', 'ST-Sync/THIRD_PARTY_NOTICES.md'}
                or name.startswith(('ST-Sync/docs/', 'ST-Sync/licenses/'))):
            raise ValueError('Invalid or duplicate material destination: ' + name)
        data = isolated(item['source']).read_bytes()
        if hashlib.sha256(data).hexdigest() != sha(item['sha256']):
            raise ValueError('Material digest mismatch: ' + name)
        overlays[name] = data
    identities = {APP: args.exe_sha256, HELPER: args.helper_sha256}
    with zipfile.ZipFile(source) as original:
        entries = original.infolist()
        names = checked_names(entries)
        for name, expected in identities.items():
            if zip_digest(original, name) != expected:
                raise ValueError('Executable identity mismatch: ' + name)
        # Material overlays cannot silently replace frozen archive bytes.
        for name, data in overlays.items():
            if name in names and original.read(name) != data:
                raise ValueError('Material conflicts with source archive: ' + name)
        all_names = set(names) | set(overlays)
        release_notes = materials.get('releaseNotes', '')
        if not release_notes.startswith('ST-Sync/docs/') or release_notes not in all_names:
            raise ValueError('Materials must identify an included releaseNotes document.')
        if REQUIRED - all_names:
            raise ValueError('Missing package components: ' + ', '.join(sorted(REQUIRED - all_names)))
        if len([n for n in all_names if n.startswith('ST-Sync/licenses/Qt/') and n.endswith('.txt')]) < 10:
            raise ValueError('Collected Qt license originals are required.')
        checked_names([zipfile.ZipInfo(n) for n in all_names])
        inventory = json.loads(original.read('ST-Sync/capture-components.json').decode('utf-8-sig'))
        components = {c['name']: c for c in inventory['components']}
        if inventory['version'] != args.version:
            raise ValueError('Source component inventory version mismatch.')
        for name, expected in identities.items():
            item = components[name.split('/')[-1]]
            if item['sha256'] != expected or item['bytes'] != original.getinfo(name).file_size:
                raise ValueError('Source component inventory identity mismatch: ' + name)
        embedded = []
        for name in ('ST-Sync/capture-components.json', 'ST-Sync/package-info.json'):
            if name in names:
                info = json.loads(original.read(name).decode('utf-8-sig'))
                for key in ('codeCommit', 'windowsCodeCommit'):
                    if key in info:
                        embedded.append(info[key])
        provenance = 'source-archive'
        if embedded:
            if any(commit != args.code_commit for commit in embedded):
                raise ValueError('Source archive code commit mismatch.')
        else:
            if not args.source_provenance or not args.source_provenance_sha256:
                raise ValueError('Source has no code commit; explicit pinned source provenance is required.')
            attested = pinned_json(args.source_provenance, args.source_provenance_sha256)
            expected = dict(codeCommit=args.code_commit, sourceArchiveSha256=args.source_sha256,
                            executableSha256=args.exe_sha256, helperSha256=args.helper_sha256)
            if any(attested.get(key) != value for key, value in expected.items()):
                raise ValueError('External source provenance mismatch.')
            provenance = 'external-build-attestation'
        output.mkdir(parents=True)
        variants = []
        for label, bundled in [('with-environment', True), ('without-environment', False)]:
            path = output / f'ST-Sync-{args.version}-Windows-x64-{label}.zip'
            info = dict(schema=1, version=args.version, variant=label, codeCommit=args.code_commit,
                        sourceArchiveSha256=args.source_sha256, executableSha256=args.exe_sha256,
                        helperSha256=args.helper_sha256, codeCommitProvenance=provenance,
                        materialsManifestSha256=args.materials_sha256,
                        releaseNotes=release_notes,
                        sourceProvenanceSha256=args.source_provenance_sha256,
                        includesNode=bundled, includesNpm=bundled, includesGit=bundled,
                        requiredExternalTools=[] if bundled else ['Node.js', 'npm', 'Git'],
                        runtimeValidated=False, releasePublished=False)
            with zipfile.ZipFile(path, 'x', compression=zipfile.ZIP_DEFLATED, compresslevel=6) as target:
                for entry in entries:
                    if not keep_entry(entry.filename, bundled):
                        continue
                    clone = copy.copy(entry)
                    clone.compress_type = zipfile.ZIP_DEFLATED
                    with original.open(entry) as reader, target.open(clone, 'w', force_zip64=True) as writer:
                        shutil.copyfileobj(reader, writer, 1024 * 1024)
                for name, data in overlays.items():
                    if name not in names:
                        target.writestr(name, data)
                target.writestr('ST-Sync/package-info.json', json.dumps(info, ensure_ascii=False, indent=2))
                text = ('本包包含 Node.js、npm 和 Git。' if bundled else '请先安装 Node.js、npm 和 Git，并确保程序可以找到它们。')
                target.writestr('ST-Sync/使用说明.md', f'# ST-Sync {args.version}\n\n{text}\n\n完整解压后运行 stsync_desktop.exe。包内保留 Qt、MSVC 运行库及快照捕获 helper。支持范围与验收结果见随包发布资料。\n')
            with zipfile.ZipFile(path) as result:
                actual = set(checked_names(result.infolist()))
                expected_names = {n for n in all_names if keep_entry(n, bundled)} | GENERATED
                if actual != expected_names or result.testzip() is not None:
                    raise ValueError('Output inventory or CRC mismatch.')
                for name, expected in identities.items():
                    if zip_digest(result, name) != expected:
                        raise ValueError('Output executable identity mismatch.')
                if json.loads(result.read('ST-Sync/package-info.json')) != info:
                    raise ValueError('Output manifest mismatch.')
            variants.append(dict(path=path.name, bytes=path.stat().st_size, sha256=digest(path), **info))
        if digest(source) != args.source_sha256:
            raise ValueError('Source archive changed while packaging; output must not be released.')
    manifest = output / 'candidate-manifest.json'
    manifest.write_text(json.dumps(dict(status='local-candidates-not-published', windows=variants), ensure_ascii=False, indent=2), encoding='utf-8')
    sums = [f"{v['sha256']}  {v['path']}" for v in variants] + [f'{digest(manifest)}  {manifest.name}']
    (output / 'SHA256SUMS.txt').write_text('\n'.join(sums)+'\n', encoding='utf-8')
    return variants


def parser():
    result = argparse.ArgumentParser(description=__doc__)
    for name in ('version', 'source', 'output', 'code-commit', 'materials'):
        result.add_argument('--'+name, required=True)
    for name in ('source-sha256', 'exe-sha256', 'helper-sha256', 'materials-sha256'):
        result.add_argument('--'+name, required=True, type=sha)
    result.add_argument('--source-provenance')
    result.add_argument('--source-provenance-sha256', type=sha)
    return result


if __name__ == '__main__':
    build(parser().parse_args())
