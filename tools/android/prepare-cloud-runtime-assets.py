#!/usr/bin/env python3
"""Build real Android component assets from pinned archives, offline and no scripts.
All npm lock entries are preserved as verified bytes, including dev/optional.
This is not proof of Android ABI compatibility or runtime readiness.
Never writes existing app assets, instances, or an existing output directory.
"""
import argparse, base64, hashlib, importlib.util, io, json, stat, tarfile, zipfile
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parents[2]
COMMIT = '06bde939fb1e9c4c8d8641d810f0a916b5bce127'
PINS = {'node24.zip':'d6fd9f610fe5d81fede8f0d400c5a62723247725a19831835f15abf4f0604250',
        'tavern-source.zip':'c1fd49f2b4a2ccc6731c901e04a7696eb8f91c66abba22df56ccd8bffa8d56bd',
        'npm-11.6.2.tgz':'585f95094ee5cb2788ee11d90f2a518a7c9ef6e083fa141d0b63ca3383675a20'}
LOCK = '5ee4095a82d2b326e30290480b33529553cba60d2f418bc086ed3c08d874d888'
MAX_FILE = 256 * 1024 * 1024
MAX_TREE = 4 * 1024 * 1024 * 1024

def h(raw): return hashlib.sha256(raw).hexdigest()
def filehash(path):
    value=hashlib.sha256()
    with path.open('rb') as stream:
        while chunk:=stream.read(1024*1024): value.update(chunk)
    return value.hexdigest()
def safe(name):
    p=PurePosixPath(name)
    if not name or p.is_absolute() or p.as_posix()!=name or any(x in ('','.','..') for x in name.split('/')) or '\\' in name or ':' in name:
        raise ValueError('unsafe archive path: '+name)
    return name

def zip_write(archive, name, raw):
    row=zipfile.ZipInfo(safe(name),(2026,11,14,0,0,0));row.compress_type=zipfile.ZIP_DEFLATED;row.external_attr=0o100644<<16
    archive.writestr(row,raw)

def tar_files(raw):
    seen={}; archive_root=None
    with tarfile.open(fileobj=io.BytesIO(raw),mode='r:gz') as archive:
        for row in archive:
            if row.isdir(): continue
            if not row.isfile() or row.size>MAX_FILE: raise ValueError('nonregular or oversized npm member')
            if '..' in row.name.split('/') or row.name.startswith('/'):raise ValueError('unsafe npm traversal')
            full=safe(PurePosixPath(row.name).as_posix());prefix,sep,name=full.partition('/')
            if not sep: raise ValueError('unexpected npm package root')
            if archive_root is None: archive_root=prefix
            if prefix!=archive_root: raise ValueError('multiple npm package roots')
            safe(name);blob=archive.extractfile(row).read(MAX_FILE+1)
            if len(blob)!=row.size:raise ValueError('short npm member')
            if name in seen:
                if seen[name]!=h(blob):raise ValueError('conflicting npm member')
                continue
            seen[name]=h(blob);yield name,blob

def prepare(downloads, cache, output):
    for name,digest in PINS.items():
        if filehash(downloads/name)!=digest: raise ValueError('pinned archive differs: '+name)
    output.mkdir(parents=True,exist_ok=False)
    assets=output/'assets';assets.mkdir()
    components=output/'components';components.mkdir()
    source=components/'upstream';source.mkdir()
    # Independent full upstream archive, not the partial candidate-source overlay.
    with zipfile.ZipFile(downloads/'tavern-source.zip') as archive:
        seen=set()
        for row in archive.infolist():
            if row.is_dir():continue
            name=safe(row.filename)
            prefix,_,name=name.partition('/')
            if prefix!='SillyTavern-'+COMMIT or not name or stat.S_ISLNK(row.external_attr>>16) or row.file_size>MAX_FILE:raise ValueError('unsafe upstream member')
            safe(name)
            if name in seen:raise ValueError('duplicate upstream member')
            seen.add(name);target=source/name;target.parent.mkdir(parents=True,exist_ok=True)
            with target.open('xb') as stream:stream.write(archive.read(row))
    raw_lock=(source/'package-lock.json').read_bytes()
    if h(raw_lock)!=LOCK:raise ValueError('pinned upstream lock differs')
    lock=json.loads(raw_lock)
    # Generate candidate assets using the official fixed-identity generator.
    spec=importlib.util.spec_from_file_location('android_candidate',ROOT/'tools/android/prepare-continuity-assets.py')
    generator=importlib.util.module_from_spec(spec);spec.loader.exec_module(generator)
    candidate_dir=output/'candidate';candidate=generator.prepare(source,candidate_dir)
    for name in ('candidate-baseline.json','candidate-overlay.zip','candidate-sources.zip'):
        (assets/name).write_bytes((candidate_dir/name).read_bytes())
    npm_raw=(downloads/'npm-11.6.2.tgz').read_bytes()
    with zipfile.ZipFile(assets/'npm.zip','x') as archive:
        npm_version=None
        for name,blob in tar_files(npm_raw):
            if name=='package.json':npm_version=json.loads(blob)['version']
            zip_write(archive,name,blob)
        if npm_version!='11.6.2':raise ValueError('npm version mismatch')
    # SDK inputs consumed by Android CMake; no host-native substitute libraries.
    node=components/'node24';node.mkdir()
    with zipfile.ZipFile(downloads/'node24.zip') as archive:
        seen=set()
        for row in archive.infolist():
            if row.is_dir():continue
            name=safe(row.filename)
            if name in seen or stat.S_ISLNK(row.external_attr>>16) or row.file_size>MAX_FILE:raise ValueError('unsafe node archive')
            seen.add(name);target=node/name;target.parent.mkdir(parents=True,exist_ok=True)
            with target.open('xb') as stream:stream.write(archive.read(row))
    for abi in ('arm64-v8a','x86_64'):
        if not (node/'bin'/abi/'libnode.so').is_file():raise ValueError('missing ABI runtime')
    if not (node/'include/node/node.h').is_file():raise ValueError('missing Node headers')
    roster={};folded=set();total=0;packages=[]
    def add(archive,name,blob):
        nonlocal total
        safe(name)
        if name in roster or name.casefold() in folded:raise ValueError('bundle path collision: '+name)
        total+=len(blob)
        if len(blob)>MAX_FILE or total>MAX_TREE:raise ValueError('explicit bundle resource limit')
        folded.add(name.casefold());roster[name]={'path':name,'bytes':len(blob),'sha256':h(blob)}
        zip_write(archive,name,blob)
    with zipfile.ZipFile(assets/'embedded-tavern.zip','x') as archive:
        for path in sorted(source.rglob('*')):
            if path.is_symlink():raise ValueError('upstream symlink')
            if path.is_file():add(archive,path.relative_to(source).as_posix(),path.read_bytes())
        for location,pkg in sorted(lock['packages'].items()):
            if not location:continue
            safe(location)
            url=pkg.get('resolved','');integrity=pkg.get('integrity','')
            if not location.startswith('node_modules/') or not url.startswith('https://registry.npmjs.org/') or pkg.get('link'):raise ValueError('unsupported lock source')
            algorithm,encoded=integrity.split('-',1)
            if algorithm not in ('sha512','sha256'):raise ValueError('weak npm integrity')
            tar=cache/(h(url.encode())+'.tgz')
            if not tar.is_file() or tar.stat().st_size>MAX_FILE:raise ValueError('missing verified archive: '+location)
            raw=tar.read_bytes()
            if hashlib.new(algorithm,raw).digest()!=base64.b64decode(encoded,validate=True):raise ValueError('npm SRI mismatch: '+location)
            for name,blob in tar_files(raw):add(archive,location+'/'+name,blob)
            packages.append({'location':location,'resolved':url,'integrity':integrity,'archiveSha256':h(raw)})
    metadata={'candidate':candidate,'node':'24.22.1','mobile':'24.22.1-0','sourceCommit':COMMIT,
        'npm':'11.6.2','npmDigest':filehash(assets/'npm.zip'),'runtimeDigest':PINS['node24.zip'],
        'sourceDigest':PINS['tavern-source.zip'],'lockDigest':LOCK,'distribution':'bundled',
        'bundleDigest':filehash(assets/'embedded-tavern.zip')}
    (assets/'embedded-components.json').write_text(json.dumps(metadata,indent=2)+'\n')
    report={'schema':1,'policy':'full-source-and-all-lock-bytes-no-lifecycle-v1','components':metadata,
        'sourceArchiveVerified':True,'npmArchivesVerified':True,'packages':packages,
        'files':[roster[k] for k in sorted(roster)],'totalBytes':total,
        'nodeInputs':{name:filehash(node/name) for name in ('include/node/node.h','bin/arm64-v8a/libnode.so','bin/x86_64/libnode.so')},
        'apkBuilt':False,'runtimeVerified':False,'productionEligible':False,
        'limitations':['All optional/dev package bytes preserved, not Android ABI-qualified','No npm lifecycle scripts or bin links executed','Private diagnostic manifest/control not assembled']}
    (output/'runtime-asset-closure.json').write_text(json.dumps(report,separators=(',',':'))+'\n')
    print(json.dumps({'packages':len(packages),'files':len(roster),'bytes':total,'components':metadata}))

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--downloads',type=Path,required=True);parser.add_argument('--npm-cache',type=Path,required=True);parser.add_argument('--output',type=Path,required=True)
    args=parser.parse_args();prepare(args.downloads,args.npm_cache,args.output)
