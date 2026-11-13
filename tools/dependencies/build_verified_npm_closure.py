#!/usr/bin/env python3
"""Offline-installable npm byte closure. Never executes npm or lifecycle scripts.
Input lock must be verified against the pinned upstream tree before publication.
All lock packages (including dev/optional) are required; no silent platform omit.
Output manifest is build input, NOT a user-editable runtime authority marker.
"""
import argparse, base64, concurrent.futures, hashlib, io, json, os
from pathlib import Path, PurePosixPath
import tarfile, urllib.request, tempfile

def safe(p):
    q=PurePosixPath(p)
    return bool(p) and not q.is_absolute() and q.as_posix()==p and all(x not in ('.','..','') for x in p.split('/')) and '\\' not in p and ':' not in p

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--lock',required=True);ap.add_argument('--cache',required=True)
    ap.add_argument('--manifest',required=True);ap.add_argument('--output-tree')
    args=ap.parse_args()
    raw=Path(args.lock).read_bytes();lock=json.loads(raw)
    if lock.get('lockfileVersion')!=3:raise ValueError('require v3 pinned lock')
    cache=Path(args.cache);cache.mkdir(parents=True,exist_ok=True)
    output=Path(args.output_tree) if args.output_tree else None
    if output:
        output.mkdir(parents=True,exist_ok=False)
    def package(kv):
        location,pkg=kv
        if not safe(location) or not location.startswith('node_modules/'):raise ValueError('unsafe package location')
        url=pkg.get('resolved','');integrity=pkg.get('integrity','')
        if not url.startswith('https://registry.npmjs.org/') or pkg.get('link'):raise ValueError('non registry package')
        algorithm,encoded=integrity.split('-',1)
        if algorithm not in ('sha512','sha256'):raise ValueError('weak/unsupported integrity')
        expected=base64.b64decode(encoded,validate=True);cachefile=cache/(hashlib.sha256(url.encode()).hexdigest()+'.tgz')
        if cachefile.exists(): archive=cachefile.read_bytes()
        else:
            with urllib.request.urlopen(url,timeout=90) as response:
                archive=response.read(256*1024*1024+1)
            if len(archive)>256*1024*1024:raise ValueError('archive over limit')
            if hashlib.new(algorithm,archive).digest()!=expected:raise ValueError('archive integrity mismatch '+location+' '+url)
            with tempfile.NamedTemporaryFile(dir=cache,delete=False) as temp:
                temp.write(archive);temporary=Path(temp.name)
            temporary.replace(cachefile)
        if hashlib.new(algorithm,archive).digest()!=expected:raise ValueError('cached integrity mismatch')
        records=[];seen={};archive_root=None
        with tarfile.open(fileobj=io.BytesIO(archive),mode='r:gz') as tar:
            for member in tar:
                if member.isdir():continue
                name=PurePosixPath(member.name).as_posix()
                if '..' in member.name.split('/') or not member.isfile() or not safe(name) or '/' not in name:raise ValueError('nonregular archive member '+member.name)
                prefix,relative=name.split('/',1)
                if archive_root is None:archive_root=prefix
                if prefix!=archive_root:raise ValueError('multiple archive roots')
                if not safe(relative) or member.size>256*1024*1024:raise ValueError('unsafe archive member '+location+' '+relative)
                blob=tar.extractfile(member).read()
                digest=hashlib.sha256(blob).hexdigest()
                if relative in seen:
                    if seen[relative]!=digest:raise ValueError('conflicting duplicate archive member '+location+' '+relative)
                    continue
                seen[relative]=digest
                if len(blob)!=member.size:raise ValueError('short archive member')
                path=location+'/'+relative
                records.append({'path':path,'sha256':hashlib.sha256(blob).hexdigest(),'bytes':len(blob)})
                if output:
                    dest=output/path;dest.parent.mkdir(parents=True,exist_ok=True)
                    with dest.open('xb') as out:out.write(blob)
        return {'location':location,'resolved':url,'integrity':integrity,
                'lifecycleExecuted':False,'files':records}
    packages=[kv for kv in lock['packages'].items() if kv[0]]
    results=[]
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        for i,result in enumerate(pool.map(package,packages),1):
            results.append(result)
            if i%25==0:print(f'verified {i}/{len(packages)}',flush=True)
    files={};folded=set()
    for result in results:
        for item in result.pop('files'):
            if item['path'] in files or item['path'].casefold() in folded:raise ValueError('colliding package files')
            files[item['path']]=item;folded.add(item['path'].casefold())
    manifest={'schema':1,'policy':'all-lock-packages-no-lifecycle-v1',
              'lockSha256':hashlib.sha256(raw).hexdigest(),'packages':results,
              'files':[files[p] for p in sorted(files)]}
    Path(args.manifest).write_text(json.dumps(manifest,separators=(',',':'),ensure_ascii=False)+'\n')
    print(json.dumps({'packages':len(results),'files':len(files),'bytes':sum(x['bytes'] for x in files.values()),'lockSha256':manifest['lockSha256']}))
if __name__=='__main__':main()
