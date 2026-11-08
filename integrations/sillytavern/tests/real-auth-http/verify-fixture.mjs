import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import crypto from 'node:crypto';
import assert from 'node:assert/strict';
import {createRequire,stripTypeScriptTypes} from 'node:module';
import {fileURLToPath} from 'node:url';
const root=fileURLToPath(new URL('./',import.meta.url));
const pins={
 'source-downloads.json':'a5cd2a66ececb03b26aa71e8a83e376d1ca8a4bc3ae66423cf36da54511ee27e',
 'source-manifest.json':'4caadc80e3f58de2b5de3cc849ba57a2de4dc01a03fe2f7137907354e668e7fe',
 'lock-inventory.json':'eff5e987e6f65dcf9ea98234d224bf78269d09bf2c989ba3bf99eeca9fee7d8a',
};
function regular(p){assert.equal(fs.lstatSync(p).isFile(),true,`Not regular: ${p}`);}
function clean(p){assert.equal(typeof p,'string');assert.ok(p.length>0&&!path.isAbsolute(p)&&!p.includes('\\')&&p.split('/').every(x=>x&&x!=='.'&&x!=='..'),`Unsafe path: ${p}`);return p;}
export function verifyFixture(base=root){
 const read=n=>{regular(path.join(base,n));const b=fs.readFileSync(path.join(base,n));assert.equal(crypto.createHash('sha256').update(b).digest('hex'),pins[n],`Pinned evidence changed: ${n}`);return JSON.parse(b);};
 const manifest=read('source-manifest.json'),download=read('source-downloads.json'),inventory=read('lock-inventory.json');
 const source=path.join(base,'source-fixture');assert.ok(fs.lstatSync(source).isDirectory());
 const expected=new Map(),packages=new Set();
 for(const p of manifest.packages){clean(p.name);assert.ok(!packages.has(p.name));packages.add(p.name);assert.deepEqual(p.npmLock,inventory.minimal.packages['node_modules/'+p.name]);assert.match(p.sha,/^[a-f0-9]{40}$/);}
 assert.equal(packages.size,15);
 for(const f of download.downloads){clean(f.package);clean(f.path);assert.ok(packages.has(f.package));const rel='node_modules/'+f.package+'/'+f.path;assert.ok(!expected.has(rel));expected.set(rel,f);}
 assert.equal(expected.size,51);
 const files=[];function walk(dir,rel=''){assert.ok(fs.lstatSync(dir).isDirectory());for(const n of fs.readdirSync(dir)){const child=path.join(dir,n),r=rel?rel+'/'+n:n,s=fs.lstatSync(child);assert.equal(s.isSymbolicLink(),false,`Symlink forbidden: ${r}`);if(s.isDirectory())walk(child,r);else {assert.ok(s.isFile());files.push(r);}}}walk(source);
 assert.deepEqual(files.sort(),[...expected.keys()].sort(),'Extra or missing source files');
 for(const [rel,f] of expected){const b=fs.readFileSync(path.join(source,rel));assert.equal(crypto.createHash('sha1').update(`blob ${b.length}\0`).update(b).digest('hex'),f.sha,rel);const p=manifest.packages.find(p=>p.name===f.package);assert.equal(p.tree.tree.find(x=>x.path===f.path).sha,f.sha);assert.equal(f.url,`https://raw.githubusercontent.com/${p.repo}/${p.sha}/${f.path}`);}
 for(const p of manifest.packages){const pkg=JSON.parse(fs.readFileSync(path.join(source,'node_modules',p.name,'package.json')));assert.equal(pkg.version,p.npmLock.version);}
 for(const edge of inventory.minimal.edges){const resolve=createRequire(path.join(source,edge.from,'package.json'));const actual=resolve.resolve(edge.name);assert.ok(actual.startsWith(path.join(source,edge.to)+path.sep),`Require escaped nested lock: ${edge.name}`);}
 return {source,expected,inventory};
}
export function prepareFixture(base=root){
 const checked=verifyFixture(base);const temp=fs.mkdtempSync(path.join(os.tmpdir(),'stsync-auth-dependencies-'));
 try{
  for(const rel of checked.expected.keys()){const out=path.join(temp,rel);fs.mkdirSync(path.dirname(out),{recursive:true});fs.copyFileSync(path.join(checked.source,rel),out);assert.deepEqual(fs.readFileSync(out),fs.readFileSync(path.join(checked.source,rel)));}
  for(const name of ['index','types']){const p=path.join(temp,'node_modules/csrf-sync/src',name);const source=fs.readFileSync(p+'.ts','utf8');const output=stripTypeScriptTypes(source).replace('export * from "./types";','export * from "./types.mjs";');fs.writeFileSync(p+'.mjs',output);assert.equal(fs.readFileSync(p+'.mjs','utf8'),output);}
  return temp;
 }catch(e){fs.rmSync(temp,{recursive:true,force:true});throw e;}
}

const persistPins={
  "package.json": "99e280d65e9f80b41531fd4b0303e06bf0f8ddd7267e39a9a012a425d3f5650c",
  "src/node-persist.js": "036650af261ae5615387f8f813b73d1835c27daa3da0a4b7285b988b3b34eb4a",
  "src/local-storage.js": "3021336e6c040481ad46ef278e6f2c81ef29702eb52f11fea01dec10f7bc0260",
  "node_modules/p-limit/package.json": "0de84d3e2ad5bc3a7bac54354fe6f049ce7b351d67fcc57eda6660f9fa2e83b5",
  "node_modules/p-limit/index.js": "ec25b742450df200d287bd9790451e203e2a99066f615b43f034e731afa0697f",
  "node_modules/yocto-queue/package.json": "e94d571d03c65c94eab2216f4fde773918a152d5d36e5672e1f5c158ff6ac42d",
  "node_modules/yocto-queue/index.js": "03423d2c5abaa4c0c64eac47cc67f29cb7c7ed716393aad5b10ccfd27e947949",
  "LICENSE": "e5b92b80bef418ed91217b42ca09003a7f21fd31cdcb67b667dcbf5600756235",
  "node_modules/p-limit/license": "5c932d88256b4ab958f64a856fa48e8bd1f55bc1d96b8149c65689e0c61789d3",
  "node_modules/yocto-queue/license": "5c932d88256b4ab958f64a856fa48e8bd1f55bc1d96b8149c65689e0c61789d3"
};
export function copyVerifiedPersist(source,target){
 const found=[];function walk(dir,rel=''){assert.ok(fs.lstatSync(dir).isDirectory());for(const n of fs.readdirSync(dir)){const p=path.join(dir,n),r=rel?rel+'/'+n:n,s=fs.lstatSync(p);assert.equal(s.isSymbolicLink(),false);if(s.isDirectory())walk(p,r);else{assert.ok(s.isFile());found.push(r);}}}walk(source);
 assert.deepEqual(found.sort(),Object.keys(persistPins).sort());
 for(const [rel,hash] of Object.entries(persistPins)){const b=fs.readFileSync(path.join(source,rel));assert.equal(crypto.createHash('sha256').update(b).digest('hex'),hash);const out=path.join(target,rel);fs.mkdirSync(path.dirname(out),{recursive:true});fs.writeFileSync(out,b);}
 return target;
}

export async function installRequireBoundary(roots){
 const {default:Module,isBuiltin}=await import('node:module');
 const original=Module._resolveFilename;const loaded=new Set();
 const inside=p=>typeof p==='string'&&roots.some(r=>p.startsWith(r+path.sep));
 Module._resolveFilename=function(request,parent,...args){
  const resolved=original.call(this,request,parent,...args);
  if(inside(parent?.filename)&&!isBuiltin(resolved)){
   assert.ok(inside(resolved),`Third-party require escaped verified temporary fixture: ${request}`);
   loaded.add(resolved);
  }
  return resolved;
 };
 return {loaded,restore(){Module._resolveFilename=original;}};
}
