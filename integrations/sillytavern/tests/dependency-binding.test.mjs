import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { createRequire } from 'node:module';
import { pathToFileURL } from 'node:url';
const root = process.env.STSYNC_PATCHED_TREE || new URL('../', import.meta.url).pathname;
const { bindCharacterCacheDependency } = await import(pathToFileURL(path.join(root, 'src/stsync/character-cache-dependency.mjs')));
const require = createRequire(import.meta.url);
function copy(t, hoisted = false) {
 const dir=fs.mkdtempSync(path.join(os.tmpdir(),'cache-dependency-'));
 t.after(()=>fs.rmSync(dir,{recursive:true,force:true}));
 const base=new URL('./vendor/node-persist/',import.meta.url);
 const manifest=JSON.parse(fs.readFileSync(new URL('./vendor/vendor-files.json',import.meta.url),'utf8'));
 for(const relative of Object.keys(manifest)) {const p=path.join(dir,relative);fs.mkdirSync(path.dirname(p),{recursive:true});fs.copyFileSync(new URL(relative,base),p);}
 let packageRoot=dir;
 if (hoisted) {
  const install=path.join(dir,'install');const target=path.join(install,'node_modules/node-persist');fs.mkdirSync(target,{recursive:true});
  for(const name of ['src','package.json','LICENSE'])fs.renameSync(path.join(dir,name),path.join(target,name));
  for(const name of ['p-limit','yocto-queue'])fs.renameSync(path.join(dir,'node_modules',name),path.join(install,'node_modules',name));
  packageRoot=target;
 }
 const entry=path.join(packageRoot,'src/node-persist.js');const storage=require(entry);
 const resolver=p=>require(p);resolver.resolve=()=>entry;
 return {dir,storage,resolver};
}
test('binding rejects altered package version and every pinned source digest before creating cache',t=>{
 for(const relative of ['package.json','src/node-persist.js','src/local-storage.js','node_modules/p-limit/index.js','node_modules/yocto-queue/index.js']){
 const {dir,storage,resolver}=copy(t);fs.appendFileSync(path.join(dir,relative),'\n ');
 assert.throws(()=>bindCharacterCacheDependency(storage,resolver),/digest mismatch/);
 }
 const {dir,storage,resolver}=copy(t);const file=path.join(dir,'package.json');const pkg=JSON.parse(fs.readFileSync(file));pkg.version='4.0.5';fs.writeFileSync(file,JSON.stringify(pkg));assert.throws(()=>bindCharacterCacheDependency(storage,resolver),/digest mismatch/);
});
test('binding rejects loaded factory and instance method mutation despite matching disk bytes',t=>{
 const a=copy(t);a.storage.create=()=>({});assert.throws(()=>bindCharacterCacheDependency(a.storage,a.resolver),/factory mismatch/);
 const b=copy(t);const create=bindCharacterCacheDependency(b.storage,b.resolver);const prototype=Object.getPrototypeOf(b.storage.create({}));prototype.startWriteQueueInterval=()=>{};
 assert.throws(()=>create({writeQueue:false}),/method mismatch/);
});
test('vendor sources match declared sha256 identities',t=>{
 const {storage,resolver}=copy(t);const create=bindCharacterCacheDependency(storage,resolver);
 const instance=create({writeQueue:false,expiredInterval:0,ttl:false});assert.equal(instance.options.writeQueue,false);
});
test('binding rejects symlinked dependency source even when bytes match',t=>{
 const {dir,storage,resolver}=copy(t);const file=path.join(dir,'src/local-storage.js');fs.renameSync(file,file+'.original');fs.symlinkSync(file+'.original',file);
 assert.throws(()=>bindCharacterCacheDependency(storage,resolver),/symlink rejected/);
});
test('binding accepts actual require.resolve chain with hoisted pinned dependencies',t=>{
 const {storage,resolver}=copy(t,true);const create=bindCharacterCacheDependency(storage,resolver);const instance=create({writeQueue:false,expiredInterval:0,ttl:false});assert.equal(instance.options.writeQueue,false);
});
