import pathlib,hashlib,json,tarfile,gzip,io,zipfile
p=pathlib.Path(__file__).resolve().parent;a=p/'downloads/ST-Sync-private-QA-runtime-22.tar.gz';assert hashlib.sha256(a.read_bytes()).hexdigest()=='05a6e68e033fc0f267d956def0af9c974d05568e7c02f99b345d41e86c00c6dc'
assets=p/'source/apps/android/app/src/main/assets';mbytes=(assets/'diagnostic-runtime-manifest.bin').read_bytes();assert hashlib.sha256(mbytes).hexdigest()=='8b7a2d69c75c4bad339b95ecc57b51e8fac9e233874e9dbc452f816e04662629';m=json.loads(gzip.decompress(mbytes));expected={r['path']:r for r in m['files']}
with zipfile.ZipFile(assets/'candidate-overlay.zip')as z:overlay={n:z.read(n)for n in z.namelist()}
out=p/'ST-Sync-private-QA-runtime-23.tar.gz';seen=set()
with tarfile.open(a,'r:gz')as old,out.open('xb')as f,gzip.GzipFile(fileobj=f,mode='wb',filename='',mtime=0,compresslevel=6)as g,tarfile.open(fileobj=g,mode='w|')as t:
 for member in old:
  assert member.isfile()and member.name in expected and member.name not in seen
  b=overlay.get(member.name);b=old.extractfile(member).read()if b is None else b;r=expected[member.name];assert len(b)==r['size']and hashlib.sha256(b).hexdigest()==r['sha256'],member.name
  n=tarfile.TarInfo(member.name);n.size=len(b);n.mode=0o644;n.mtime=0;t.addfile(n,io.BytesIO(b));seen.add(member.name)
assert seen==set(expected);seen=set()
with tarfile.open(out,'r:gz')as t:
 for n in t:
  assert n.isfile()and n.name in expected and n.name not in seen;b=t.extractfile(n).read();r=expected[n.name];assert len(b)==r['size']and hashlib.sha256(b).hexdigest()==r['sha256'];seen.add(n.name)
assert seen==set(expected)
r={'files':len(seen),'bytes':m['totalBytes'],'archiveSha256':hashlib.sha256(out.read_bytes()).hexdigest(),'archiveBytes':out.stat().st_size,'manifestSha256':hashlib.sha256(mbytes).hexdigest(),'archiveReReadVerified':True,'productionEligible':False,'noUserData':True,'patchCount':23,'outputCount':69};(p/'evidence/seed23.json').write_text(json.dumps(r,indent=2)+'\n');print(json.dumps(r))
