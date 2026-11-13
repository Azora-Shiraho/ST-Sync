import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import crypto from 'node:crypto';
import {spawnSync} from 'node:child_process';
const root=new URL('./',import.meta.url);
const inventory=JSON.parse(fs.readFileSync(new URL('lock-inventory.json',root)));
const manifest=JSON.parse(fs.readFileSync(new URL('source-manifest.json',root)));
const downloaded=JSON.parse(fs.readFileSync(new URL('source-downloads.json',root)));
test('immutable source bytes, exact nested lock versions, license presence',()=>{
 assert.equal(inventory.minimal.count,15);assert.equal(inventory.full.count,85);assert.equal(manifest.npmArchiveIntegrityVerified,false);
 assert.equal(manifest.packages.length,15);assert.equal(downloaded.downloads.length,51);
 for(const p of manifest.packages){
  assert.match(p.sha,/^[a-f0-9]{40}$/);
  const dir=new URL(`source-fixture/node_modules/${p.name}/`,root);
  const pkg=JSON.parse(fs.readFileSync(new URL('package.json',dir)));
  assert.equal(pkg.version,inventory.minimal.packages['node_modules/'+p.name].version);
  assert.deepEqual(p.npmLock,inventory.minimal.packages['node_modules/'+p.name]);
  const files=downloaded.downloads.filter(f=>f.package===p.name);
  assert.ok(files.some(f=>/^license/i.test(f.path)));
  for(const f of files){const b=fs.readFileSync(new URL(f.path,dir));assert.equal(crypto.createHash('sha1').update(`blob ${b.length}\0`).update(b).digest('hex'),f.sha);assert.equal(f.url,`https://raw.githubusercontent.com/${p.repo}/${p.sha}/${f.path}`);assert.equal(p.tree.tree.find(x=>x.path===f.path).sha,f.sha);}
 }
});
for(const mode of ['success','during-drain','logout-open','account-intent','polling-budget'])test(`real cookie-session, CSRF source and loopback HTTP: ${mode}`,()=>{
 const result=spawnSync(process.execPath,[new URL('http-worker.mjs',root).pathname,mode],{env:{...process.env,STSYNC_OFFLINE_SCOPED_COMMAND:'1'},encoding:'utf8',timeout:mode==='polling-budget'?40000:15000});
 assert.equal(result.status,0,result.stdout+'\n'+result.stderr);assert.match(result.stdout,/PASS real-http/);
});

test('all 15 locked runtime dependency positions resolve within the source fixture',async()=>{
 const {createRequire}=await import('node:module');
 for(const edge of inventory.minimal.edges){
  const base=new URL(`source-fixture/${edge.from}/package.json`,root);
  const entry=createRequire(base).resolve(edge.name);
  assert.ok(entry.startsWith(new URL(`source-fixture/${edge.to}/`,root).pathname),`${edge.from}: ${edge.name} escaped fixture`);
 }
});

test('source validation happens before isolated temporary CSRF derivation',async()=>{
 const {prepareFixture}=await import('./verify-fixture.mjs');
 const {stripTypeScriptTypes}=await import('node:module');
 const {pathToFileURL}=await import('node:url');
 const temp=prepareFixture();
 try{const base=pathToFileURL(temp+'/node_modules/csrf-sync/src/');
 for(const name of ['index','types']){
  const expected=stripTypeScriptTypes(fs.readFileSync(new URL(name+'.ts',base),'utf8')).replace('export * from "./types";','export * from "./types.mjs";');
  assert.equal(fs.readFileSync(new URL(name+'.mjs',base),'utf8'),expected);
 }}finally{fs.rmSync(temp,{recursive:true,force:true});}
});

test('tampered metadata, changed source, extra shadow entry, and symlink reject before execution',async()=>{
 const {verifyFixture}=await import('./verify-fixture.mjs');const os=await import('node:os');const path=await import('node:path');
 for(const mode of ['manifest','source','shadow','symlink']){
  const temp=fs.mkdtempSync(path.join(os.tmpdir(),'stsync-auth-source-negative-'));
  try{
   for(const n of ['source-downloads.json','source-manifest.json','lock-inventory.json'])fs.copyFileSync(new URL(n,root),path.join(temp,n));
   fs.cpSync(new URL('source-fixture',root),path.join(temp,'source-fixture'),{recursive:true});
   const pkg=path.join(temp,'source-fixture/node_modules/cookie-session');
   if(mode==='manifest'){const file=path.join(temp,'source-manifest.json');const m=JSON.parse(fs.readFileSync(file));m.packages.push(m.packages[0]);fs.writeFileSync(file,JSON.stringify(m));}
   if(mode==='source')fs.appendFileSync(path.join(pkg,'index.js'),'\nthrow new Error("MUST NOT EXECUTE");');
   if(mode==='shadow')fs.writeFileSync(path.join(pkg,'node_modules/debug.js'),'throw new Error("MUST NOT EXECUTE");');
   if(mode==='symlink'){fs.renameSync(path.join(pkg,'index.js'),path.join(temp,'external.js'));fs.symlinkSync(path.join(temp,'external.js'),path.join(pkg,'index.js'));}
   assert.throws(()=>verifyFixture(temp));
  }finally{fs.rmSync(temp,{recursive:true,force:true});}
 }
});
