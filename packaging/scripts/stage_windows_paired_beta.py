"""Stage paired-sync Beta from a fresh Windows build and pinned shipped runtime."""

import argparse
import copy
import json
import re
import shutil
import struct
import tempfile
import zipfile
from pathlib import Path

from create_windows_beta_variants import APP, HELPER, build, checked_names, zip_digest
from create_windows_variants import REPO, digest, isolated

VERSION = '0.1.2-beta.2'
PUBLISHED_RUNTIME = 'f2254b8b8cefdd73cc7cfadb5459360544399f41df63daf05437164dc36b68b1'
NOTES = 'ST-Sync/docs/0.1.2-beta.2-发布说明.md'
OLD_GENERATED = {APP, HELPER, 'ST-Sync/capture-components.json',
                 'ST-Sync/package-info.json', 'ST-Sync/使用说明.md'}


def verify_amd64(path):
    with path.open('rb') as image:
        header = image.read(64)
        if len(header) != 64 or header[:2] != b'MZ':
            raise ValueError('Not a Windows image: ' + str(path))
        image.seek(struct.unpack_from('<I', header, 60)[0])
        if image.read(6) != b'PE\0\0\x64\x86':
            raise ValueError('Not an AMD64 Windows image: ' + str(path))


def stage(args):
    if not re.fullmatch('[0-9a-f]{40}', args.code_commit):
        raise ValueError('Expected the exact Windows build commit.')
    seed, output = isolated(args.published_runtime), isolated(args.output)
    if digest(seed) != PUBLISHED_RUNTIME:
        raise ValueError('Use the exact published 0.1.1 with-environment ZIP.')
    if output.exists():
        raise ValueError('Choose a new output directory.')

    paths = {APP: isolated(args.desktop), HELPER: isolated(args.helper)}
    for binary in paths.values():
        verify_amd64(binary)
    identities = {name: digest(path) for name, path in paths.items()}
    inventory = dict(schema=1, version=VERSION, codeCommit=args.code_commit,
                     components=[dict(name=Path(name).name, bytes=path.stat().st_size,
                                      sha256=identities[name]) for name, path in paths.items()],
                     runtimeValidated=False, runtimeBaseSha256=PUBLISHED_RUNTIME)
    with tempfile.TemporaryDirectory(prefix='paired-beta-stage-', dir=REPO / 'build') as work:
        scratch = Path(work)
        source = scratch / 'base.zip'
        with zipfile.ZipFile(seed) as original, zipfile.ZipFile(
                source, 'x', zipfile.ZIP_DEFLATED, compresslevel=3) as staged:
            checked_names(original.infolist())
            # Validate the DLLs selected for this exact executable by windeployqt.
            # Only the dependency inventory is read; the reference ZIP is never extracted.
            runtime = isolated(args.deployed_runtime)
            mandatory = {'Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Widgets.dll', 'Qt6Network.dll',
                         'Qt6Svg.dll', 'platforms/qwindows.dll'}
            files = {p.relative_to(runtime).as_posix(): p for p in runtime.rglob('*.dll')}
            if mandatory - files.keys():
                raise ValueError('The exact desktop must be staged with windeployqt.')
            for name, path in files.items():
                if path.is_symlink() or not path.resolve().is_relative_to(runtime):
                    raise ValueError('Deployment dependency is not an isolated file: ' + name)
                # windeployqt may patch Qt6Core's install-prefix bytes. Compare
                # the deployed archive bytes, not the unpatched SDK original.
                if zip_digest(original, 'ST-Sync/' + name) != digest(path):
                    raise ValueError('Dependency differs from the licensed runtime: ' + name)
            for entry in original.infolist():
                if entry.filename not in OLD_GENERATED:
                    with original.open(entry) as reader, staged.open(copy.copy(entry), 'w', force_zip64=True) as writer:
                        shutil.copyfileobj(reader, writer, 1024 * 1024)
            for name, path in paths.items():
                staged.write(path, name)
            staged.writestr('ST-Sync/capture-components.json', json.dumps(inventory, ensure_ascii=False))
        if digest(seed) != PUBLISHED_RUNTIME:
            raise ValueError('Published runtime archive changed during staging.')
        notes = scratch / 'notes.md'
        notes.write_bytes((REPO / 'docs/release/0.1.2-beta.2-发布说明草稿.md').read_bytes())
        material = scratch / 'materials.json'
        material.write_text(json.dumps(dict(releaseNotes=NOTES, files=[
            dict(source=str(notes), archivePath=NOTES, sha256=digest(notes))
        ]), ensure_ascii=False), encoding='utf-8')
        return build(argparse.Namespace(version=VERSION, source=str(source), output=str(output),
                     code_commit=args.code_commit, materials=str(material),
                     source_sha256=digest(source), exe_sha256=identities[APP],
                     helper_sha256=identities[HELPER], materials_sha256=digest(material),
                     source_provenance=None, source_provenance_sha256=None))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('published-runtime', 'deployed-runtime', 'desktop', 'helper', 'output', 'code-commit'):
        parser.add_argument('--' + name, required=True)
    stage(parser.parse_args())
