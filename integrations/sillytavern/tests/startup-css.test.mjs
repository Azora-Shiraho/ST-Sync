// Actual fixed host CSS seed region + pinned upstream CSS middleware.
// Authentication/static-file HTTP response plumbing is an explicit adapter;
// this does not certify Express, the full application, or Android runtime.
import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import {tmpdir} from 'node:os';
import {createServer} from 'node:http';
import {pathToFileURL} from 'node:url';
const tree=process.env.STSYNC_PATCHED_TREE, upstream=process.env.STSYNC_UPSTREAM_TREE;
assert.ok(tree&&upstream,'fixed candidate and upstream required');
const host=fs.readFileSync(new URL('../../../apps/android/app/src/main/assets/diagnostic-host.cjs',import.meta.url),'utf8');
const start=host.indexOf('    // skipContentCheck is deliberate'),end=host.indexOf('    const load =',start);
assert.ok(start>=0&&end>start);
const seedSource=host.slice(start,end);
const css=fs.readFileSync(path.join(upstream,'default/content/user.css'));
const sha=b=>crypto.createHash('sha256').update(b).digest('hex');
assert.equal(css.length,30);assert.equal(sha(css),'27c9cd8a9a93e8d8fa487116153c03b36ee383ff77068664529a545d556169cf');
const middlewareRaw=fs.readFileSync(path.join(upstream,'src/middleware/userCss.js'),'utf8');
assert.equal(sha(middlewareRaw),'c51688f61bab030bc6daa61eb0860cf40b4861fe503764cfbf8e986a016304da');
const middlewareSource=middlewareRaw.replace(/^import .*;\n/gm,'').replace('export function','function').replace('export default userCssMiddleware;','');
const {CandidatePageFence}=await import(pathToFileURL(path.join(tree,'src/stsync/page-fence.mjs')));
function setup(t){
 const root=fs.mkdtempSync(path.join(tmpdir(),'stsync-css-seed-'));t.after(()=>fs.rmSync(root,{recursive:true,force:true}));
 const tavern=path.join(root,'tavern'),dataRoot=path.join(root,'data');fs.mkdirSync(path.join(tavern,'default/content'),{recursive:true});fs.mkdirSync(dataRoot);
 fs.writeFileSync(path.join(tavern,'default/content/user.css'),css);
 const seed=()=>vm.runInNewContext(seedSource,{fs,path,crypto,tavern,dataRoot});
 const c=vm.createContext({fs,path,DATA_ROOT:dataRoot});vm.runInContext(middlewareSource,c);
 return{root,tavern,dataRoot,seed,middleware:c.userCssMiddleware};
}
test('actual fixed host seeds exact CSS exclusively and upstream middleware serves it before page fence',t=>{
 const f=setup(t);f.seed();const target=path.join(f.dataRoot,'_css/user.css');assert.deepEqual(fs.readFileSync(target),css);
 let file;f.middleware({method:'GET',path:'/css/user.css'},{sendFile(p){file=p;}},()=>assert.fail('seeded stylesheet fell through'));
 assert.equal(file,target);assert.throws(f.seed,/EEXIST/);assert.deepEqual(fs.readFileSync(target),css);
});
for(const part of ['default','default/content','default/content/user.css'])test(`actual CSS seed rejects source symlink ${part}`,t=>{
 const f=setup(t),p=path.join(f.tavern,part),saved=p+'-real';fs.renameSync(p,saved);fs.symlinkSync(saved,p);
 assert.throws(f.seed,/css-source-symlink-rejected/);assert.equal(fs.existsSync(path.join(f.dataRoot,'_css')),false);
});
test('actual CSS seed refuses changed fixed bytes without creating destination',t=>{
 const f=setup(t);fs.writeFileSync(path.join(f.tavern,'default/content/user.css'),'x'.repeat(30));
 assert.throws(f.seed,/css-source-identity-mismatch/);assert.equal(fs.existsSync(path.join(f.dataRoot,'_css')),false);
});
test('actual CSS seed never overwrites pre-existing diagnostic stylesheet',t=>{
 const f=setup(t);fs.mkdirSync(path.join(f.dataRoot,'_css'));const file=path.join(f.dataRoot,'_css/user.css');fs.writeFileSync(file,'preserve');
 assert.throws(f.seed,/EEXIST/);assert.equal(fs.readFileSync(file,'utf8'),'preserve');
});
test('loopback HTTP with real CSS middleware: absent falls through to 409, seeded gives CSS 200, missing version identity still 409',async t=>{
 const f=setup(t),fence=new CandidatePageFence(),session={},user={profile:{handle:'fixture-user'}};
 const html=fence.renderDocument({user,session},'<html><head></head><body></body></html>');
 const pageToken=html.match(/content="([A-Za-z0-9_-]{43})"/)[1];
 const server=createServer((req,res)=>{
  req.path=req.url;req.user=user;req.session=session;
  const reply={status(code){res.statusCode=code;return this;},json(body){res.setHeader('Content-Type','application/json');res.end(JSON.stringify(body));},
   // Explicit native HTTP sendFile adapter, not Express implementation coverage.
   sendFile(file){res.setHeader('Content-Type','text/css; charset=UTF-8');res.end(fs.readFileSync(file));}};
  f.middleware(req,reply,()=>fence.middleware(req,reply,()=>{assert.equal(req.url,'/version');reply.json({agent:'fixture-version'});}));
 });
 await new Promise((resolve,reject)=>{server.once('error',reject);server.listen(0,'127.0.0.1',resolve);});
 try{
  const base=`http://127.0.0.1:${server.address().port}`;
  const absent=await fetch(base+'/css/user.css');assert.equal(absent.status,409);assert.equal((await absent.json()).error,'stsync-page-reload-required');
  f.seed();const ready=await fetch(base+'/css/user.css');assert.equal(ready.status,200);assert.match(ready.headers.get('content-type'),/^text\/css/);assert.deepEqual(Buffer.from(await ready.arrayBuffer()),css);
  const missing=await fetch(base+'/version');assert.equal(missing.status,409);await missing.arrayBuffer();
  const allowed=await fetch(base+'/version',{headers:{'X-STSync-Page':pageToken}});assert.equal(allowed.status,200);assert.equal((await allowed.json()).agent,'fixture-version');
  const forged=await fetch(base+'/version',{headers:{'X-STSync-Page':'Z'.repeat(43)}});assert.equal(forged.status,409);await forged.arrayBuffer();
  fence.closeAdmission();const closed=await fetch(base+'/version');assert.equal(closed.status,423);await closed.arrayBuffer();
 }finally{server.closeAllConnections();await new Promise(resolve=>server.close(resolve));}
});
