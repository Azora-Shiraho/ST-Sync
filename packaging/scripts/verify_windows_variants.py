"""Check candidate composition, byte identity, local links and packager guards."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import stat
import zipfile

from create_windows_variants import REPO, isolated, digest, safe_entry, keep_entry, build, EXE_SHA, WINDOWS_SHA, ANDROID_SHA


def verify(root):
    root = isolated(root)
    manifest = json.loads(isolated(root/'candidate-manifest.json').read_text(encoding='utf-8'))
    original = REPO/'build/delivery/0.1.1-windows-android-code3-frozen-20261103/windows/ST-Sync-0.1.1-Windows-x64-portable.zip'
    assert digest(original) == WINDOWS_SHA
    guards = []
    for name in ['/ST-Sync/escape', 'ST-Sync/../escape', 'ST-Sync/C:/escape', 'ST-Sync/back\\slash', 'ST-Sync/null\0tail', 'other/file']:
        try:
            safe_entry(zipfile.ZipInfo(name))
        except ValueError:
            guards.append(name)
        else:
            raise AssertionError('Unsafe entry accepted: '+name)
    link = zipfile.ZipInfo('ST-Sync/link');link.external_attr=(stat.S_IFLNK|0o777)<<16
    try:
        safe_entry(link)
    except ValueError:
        guards.append('symlink')
    else:
        raise AssertionError('Symlink accepted')
    for name in [r'C:\RunCode\forbidden', '../outside', 'docs/not-a-build-directory']:
        try:
            isolated(name)
        except ValueError:
            guards.append(name)
        else:
            raise AssertionError('Outside output accepted')
    # Existing candidates must never be overwritten, including during a failed rerun.
    from types import SimpleNamespace
    try:
        build(SimpleNamespace(source=original, android=root/manifest['android']['path'], output=root))
    except ValueError as error:
        assert 'Output already exists' in str(error)
        guards.append('existing-output-preserved')
    else:
        raise AssertionError('Existing candidate output accepted')
    results=[]
    with zipfile.ZipFile(original) as source:
        for variant in manifest['windows']:
            archive=isolated(root/variant['path']);assert digest(archive)==variant['sha256']
            bundled=variant['includesGit']
            with zipfile.ZipFile(archive) as target:
                names=target.namelist();assert len(names)==len(set(names))
                assert target.testzip() is None
                retained=[n for n in source.namelist() if keep_entry(n,bundled)]
                for n in retained:
                    assert hashlib.sha256(source.read(n)).digest()==hashlib.sha256(target.read(n)).digest(),n
                assert hashlib.sha256(target.read('ST-Sync/stsync_desktop.exe')).hexdigest()==EXE_SHA
                assert ('ST-Sync/runtime/nodejs/node.exe' in names)==bundled
                assert ('ST-Sync/runtime/git/cmd/git.exe' in names)==bundled
                assert bool([n for n in names if n.startswith('ST-Sync/runtime/')])==bundled
                assert b'Apache License' in target.read('ST-Sync/LICENSE')
                assert target.read('ST-Sync/LICENSE')==(REPO/'LICENSE').read_bytes()
                info=json.loads(target.read('ST-Sync/package-info.json'))
                assert info['retainsGitWorkflow'] and info['includesGit']==bundled
                assert info['requiredExternalTools']==([] if bundled else ['Node.js','npm','Git'])
                broken=[]
                for n in names:
                    if n.endswith('.md') and not n.startswith('ST-Sync/runtime/'):
                        for dest in re.findall(r'\]\(([^)]+)\)',target.read(n).decode('utf-8-sig')):
                            if dest.startswith(('http://','https://','#')):continue
                            # Normalize archive-local documentation links without accessing the filesystem.
                            parts=list(Path(n).parent.parts)
                            for part in dest.split('/'):
                                if part=='..':parts.pop()
                                elif part!='.':parts.append(part)
                            if '/'.join(parts) not in names:broken.append([n,dest])
                assert not broken,broken[:5]
                results.append({'path':variant['path'],'sha256':variant['sha256'],'bytes':archive.stat().st_size,
                                'originalEntriesByteIdentical':len(retained),'runtimeIncluded':bundled,
                                'safeZipComposition':True,'brokenProjectDocumentationLinks':broken,
                                'upstreamDocumentationPreservedByByteComparison':bundled,'exeSha256':EXE_SHA})
    assert digest(isolated(root/manifest['android']['path']))==ANDROID_SHA
    for line in isolated(root/'SHA256SUMS.txt').read_text(encoding='utf-8').splitlines():
        sha,name=line.split('  ',1);assert digest(isolated(root/name))==sha
    result={'composition':results,'guardRejections':guards,'androidUnchanged':True,'sourceWindowsUnchanged':True}
    (root/'composition-verification.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    print(json.dumps(result,ensure_ascii=False,indent=2))


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root',nargs='?',default='build/delivery/0.1.1-windows-variants-20261103')
    verify(parser.parse_args().root)
