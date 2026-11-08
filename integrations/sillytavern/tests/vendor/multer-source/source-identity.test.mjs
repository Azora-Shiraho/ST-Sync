import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {verifySourceFixture} from './verify-source-fixture.mjs';
const source=new URL('./source-fixture/',import.meta.url);
async function copy(t){const dir=await fs.promises.mkdtemp(path.join(os.tmpdir(),'stsync-source-identity-'));t.after(()=>fs.promises.rm(dir,{recursive:true,force:true}));await fs.promises.cp(source,dir,{recursive:true});return dir;}
test('every selected runtime source, metadata, license, and literal require is verified',()=>{const r=verifySourceFixture();assert.equal(r.packages,16);assert.equal(r.files,82);assert.ok(r.requireEdges.length>50);assert.equal(r.npmArchiveIntegrityVerified,false);assert.equal(r.productionEligible,false)});
for(const [name,mutate] of [
 ['same-version Busboy source modification',dir=>fs.appendFileSync(path.join(dir,'node_modules/busboy/lib/types/multipart.js'),'\n// changed')],
 ['nested readable-stream modification',dir=>fs.appendFileSync(path.join(dir,'node_modules/concat-stream/node_modules/readable-stream/lib/_stream_writable.js'),'\n// changed')],
 ['package metadata replacement',dir=>fs.writeFileSync(path.join(dir,'node_modules/type-is/package.json'),'{}')],
 ['added shadow package',dir=>{const p=path.join(dir,'node_modules/multer/node_modules/busboy');fs.mkdirSync(p,{recursive:true});fs.writeFileSync(path.join(p,'index.js'),'throw Error("must not run")')}],
 ['missing license',dir=>fs.unlinkSync(path.join(dir,'node_modules/multer/LICENSE'))],
 ['symlink substitution',dir=>{const p=path.join(dir,'node_modules/multer/lib/counter.js');fs.unlinkSync(p);fs.symlinkSync('../index.js',p)}],
])test(`identity rejects ${name} before dependency code execution`,async t=>{const dir=await copy(t);mutate(dir);assert.throws(()=>verifySourceFixture(dir));});
test('prepopulated CommonJS cache cannot bypass source verification',async()=>{const {createRequire}=await import('node:module');const req=createRequire(import.meta.url);const key=path.resolve(new URL('./source-fixture/node_modules/multer/index.js',import.meta.url).pathname);req.cache[key]={exports:()=>{throw Error('unverified cached code')}};try{assert.throws(()=>verifySourceFixture(),/cache must be cold/)}finally{delete req.cache[key]}});
for(const [name,mutate] of [
 ['duplicate path',m=>m.files.push({...m.files[0]})],
 ['parent traversal',m=>m.files[0].path='node_modules/../outside.js'],
 ['absolute path',m=>m.files[0].path='/tmp/outside.js'],
 ['backslash path',m=>m.files[0].path='node_modules/..\\outside.js'],
 ['empty path segment',m=>m.files[0].path='node_modules//index.js'],
 ['unsafe package path',m=>m.packages['node_modules/../outside']={}],
])test(`manifest rejects ${name}`,()=>{const manifest=JSON.parse(fs.readFileSync(new URL('./source-manifest.json',import.meta.url)));mutate(manifest);assert.throws(()=>verifySourceFixture(new URL('./source-fixture/',import.meta.url).pathname,manifest),/Unsafe|duplicate/)});
test('fixture root symlink is rejected',async t=>{const dir=await copy(t);const link=dir+'-link';fs.symlinkSync(dir,link);t.after(()=>fs.promises.unlink(link));assert.throws(()=>verifySourceFixture(link),/symlink/)});
test('fixture ancestor symlink is rejected',async t=>{const dir=await copy(t);const outer=await fs.promises.mkdtemp(path.join(os.tmpdir(),'stsync-source-ancestor-'));t.after(()=>fs.promises.rm(outer,{recursive:true,force:true}));fs.symlinkSync(path.dirname(dir),path.join(outer,'linked'));assert.throws(()=>verifySourceFixture(path.join(outer,'linked',path.basename(dir))),/symlink/)});
