import json,posixpath,hashlib,pathlib
root=pathlib.Path(__file__).resolve().parent
source=root.parent/'stsync-pinned-stage13-20261108/package-lock.json'
p=json.loads(source.read_text())['packages']
def resolve(k,n):
 while True:
  z=posixpath.join(k,'node_modules',n)
  if z in p:return z
  if not k:raise ValueError(n)
  k=posixpath.dirname(k)
  if k.endswith('node_modules'):k=posixpath.dirname(k)
def inventory(roots):
 seen=set();edges=[]
 def visit(k):
  if k in seen:return
  seen.add(k)
  for n in p[k].get('dependencies',{}):
   target=resolve(k,n);edges.append({'from':k,'name':n,'to':target});visit(target)
 for n in roots:visit(resolve('',n))
 return {'roots':roots,'count':len(seen),'packages':{k:p[k] for k in sorted(seen)},'edges':edges}
(root/'lock-inventory.json').write_text(json.dumps({'lockSha256':hashlib.sha256(source.read_bytes()).hexdigest(),'minimal':inventory(['cookie-session','csrf-sync']),'full':inventory(['express','cookie-session','csrf-sync'])},indent=2)+'\n')
