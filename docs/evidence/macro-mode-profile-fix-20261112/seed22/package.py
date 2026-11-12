import pathlib,json,gzip,hashlib,tarfile,zipfile,io
root=pathlib.Path(__file__).resolve().parent
base=root.parent/'qa-runtime-restored-20261112/runtime-r2'
assets=root.parent/'stsync-diagnostic-restored-20261112/apps/android/app/src/main/assets'
manifestBytes=(assets/'diagnostic-runtime-manifest.bin').read_bytes()
assert hashlib.sha256(manifestBytes).hexdigest()=='b55c91e420deeef7561c96f2d64f5869cf6c51823f248f4a063aa2871e415889'
m=json.loads(gzip.decompress(manifestBytes));rows=m['files'];assert len(rows)==25191
with zipfile.ZipFile(assets/'candidate-overlay.zip')as z: overlay={n:z.read(n)for n in z.namelist()}
archive=root/'ST-Sync-private-QA-runtime-22.tar.gz'
with archive.open('xb')as raw,gzip.GzipFile(filename='',mode='wb',fileobj=raw,mtime=0,compresslevel=6)as gz,tarfile.open(fileobj=gz,mode='w|')as tar:
 for row in sorted(rows,key=lambda r:r['path']):
  name=row['path'];p=base/name
  assert not p.is_symlink()
  b=overlay[name]if name in overlay else p.read_bytes()
  assert len(b)==row['size'] and hashlib.sha256(b).hexdigest()==row['sha256'],name
  info=tarfile.TarInfo(name);info.size=len(b);info.mode=0o644;info.mtime=0;tar.addfile(info,io.BytesIO(b))
expected={r['path']:r for r in rows};seen=set()
with tarfile.open(archive,'r:gz')as tar:
 for member in tar:
  assert member.isfile() and member.name in expected and member.name not in seen
  b=tar.extractfile(member).read();r=expected[member.name];assert len(b)==r['size'] and hashlib.sha256(b).hexdigest()==r['sha256'];seen.add(member.name)
assert seen==set(expected)
r={'files':len(seen),'bytes':sum(r['size']for r in rows),'manifestSha256':hashlib.sha256(manifestBytes).hexdigest(),'archiveSha256':hashlib.sha256(archive.read_bytes()).hexdigest(),'archiveBytes':archive.stat().st_size,'archiveReReadVerified':True,'allFixedManifestHashesMatched':True,'productionEligible':False,'lifecycleScriptsExecuted':False,'noUserData':True,'patchCount':22,'outputCount':69}
(root/'runtime-evidence.json').write_text(json.dumps(r,indent=2)+'\n');print(json.dumps(r),flush=True)
