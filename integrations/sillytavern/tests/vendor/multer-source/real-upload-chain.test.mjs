import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import http from 'node:http';
import {PassThrough} from 'node:stream';
import {createRequire} from 'node:module';
import {pathToFileURL,fileURLToPath} from 'node:url';
if(!process.env.STSYNC_PATCHED_TREE)throw Error('Missing actual patched tree');
const runtimeRoot=path.join(process.env.STSYNC_PATCHED_TREE,'src/stsync');
const {createCharacterUploadLifecycle,bindCharacterUploadOperation,bindPinnedUploadDependency}=await import(pathToFileURL(path.join(runtimeRoot,'character-upload-lifecycle.mjs')));
const {createCharacterDiskLifecycle}=await import(pathToFileURL(path.join(runtimeRoot,'character-disk-lifecycle.mjs')));
import {verifySourceFixture} from './verify-source-fixture.mjs';
verifySourceFixture();
const require=createRequire(new URL('./source-fixture/entry.cjs',import.meta.url));
const multer=bindPinnedUploadDependency(require('multer'),require);
const tick=()=>new Promise(r=>setImmediate(r));
const gate=()=>{let resolve;const promise=new Promise(r=>resolve=r);return {promise,resolve};};
const boundary='stsync-real-multipart-20261108';
const field=(name,value)=>`--${boundary}\r\nContent-Disposition: form-data; name="${name}"\r\n\r\n${value}\r\n`;
const file=(name='avatar',value='sample YAML',filename='avatar.yml')=>`--${boundary}\r\nContent-Disposition: form-data; name="${name}"; filename="${filename}"\r\nContent-Type: application/octet-stream\r\n\r\n${value}\r\n`;
const end=`--${boundary}--\r\n`;
async function fixture(t,options={}) {
 const directory=await fs.promises.mkdtemp(path.join(os.tmpdir(),'stsync-real-upload-'));
 t.after(()=>fs.promises.rm(directory,{recursive:true,force:true}));
 const character=createCharacterDiskLifecycle({clearInterval(){}});
 const upload=createCharacterUploadLifecycle({multer,destination:directory,characterController:character});
 const req=Object.assign(new PassThrough(),{method:'POST',path:'/api/characters/import',headers:{'content-type':`multipart/form-data; boundary=${boundary}`,'transfer-encoding':'chunked'},...options});
 const res={headersSent:false,statusCode:200,status(code){this.statusCode=code;return this},send(){this.headersSent=true;return this}};
 const f={directory,character,upload,req,res};
 f.start=work=>upload.middleware(req,res,()=>bindCharacterUploadOperation(req,character.run(()=>work(f))));
 return f;
}
async function failure(f,task){await assert.rejects(task,/Character upload failed/);await assert.rejects(f.upload.drain());assert.deepEqual(await fs.promises.readdir(f.directory),[]);}
async function until(predicate){for(let i=0;i<1000;i++){if(await predicate())return;await new Promise(r=>setTimeout(r,1));}throw Error('Timed out waiting for test state');}
test('official source binding and nested dependency resolution',()=>{
 assert.equal(require('multer/package.json').version,'2.1.1');
 assert.equal(createRequire(require.resolve('concat-stream'))('readable-stream/package.json').version,'3.6.2');
 assert.equal(createRequire(require.resolve('type-is'))('mime-types/package.json').version,'2.1.35');
 assert.equal(require('busboy/package.json').version,'1.6.0');
});
test('real parser fragmented body, nested fields, disk bytes, stop and business beyond response',async t=>{
 const f=await fixture(t),business=gate(),claimed=gate();
 const task=f.start(async()=>{assert.equal(f.req.body.profile.name,'Yuki');assert.equal(await fs.promises.readFile(f.req.file.path,'utf8'),'sample YAML');f.res.send();claimed.resolve();await business.promise;});
 const body=field('profile[name]','Yuki')+file()+end;
 f.req.write(body.slice(0,150));f.upload.stop();f.character.stop();let drained=false;const drain=f.upload.drain().then(()=>drained=true);await tick();assert.equal(drained,false);
 for(let i=150;i<body.length;i+=7)f.req.write(body.slice(i,i+7));f.req.end();await claimed.promise;await tick();assert.equal(drained,false);business.resolve();await task;await drain;await f.character.drain();assert.deepEqual(await fs.promises.readdir(f.directory),[]);
});
for(const [name,body] of [
 ['truncated body',file().slice(0,-2)],
 ['missing final boundary',file()],
 ['wrong final boundary',file()+'--wrong--\r\n'],
 ['malformed part header',`--${boundary}\r\nINVALID\r\n\r\nx\r\n${end}`],
 ['unexpected file field',file('other')+end],
 ['two avatar files',file()+file()+end],
])test(`real parser rejects ${name} and retains failed drain`,async t=>{const f=await fixture(t);const task=f.start(()=>assert.fail('business must not start'));f.req.end(body);await failure(f,task);});
test('business rejection cleans private file without deleting unrelated file',async t=>{
 const f=await fixture(t);await fs.promises.writeFile(path.join(f.directory,'unrelated'),'keep');
 const task=f.start(()=>Promise.reject(Error('business rejected format')));f.req.end(file()+end);await assert.rejects(task);await assert.rejects(f.upload.drain());assert.deepEqual(await fs.promises.readdir(f.directory),['unrelated']);
});
for(const event of ['aborted','error','close'])test(`request ${event} during real partial file fails and cleans up`,async t=>{
 const f=await fixture(t);const task=f.start(()=>assert.fail());task.catch(()=>{});f.req.write(file('avatar','x'.repeat(100000)).slice(0,-2));
 await until(async()=> (await fs.promises.readdir(f.directory)).length===1);
 if(event==='error')f.req.destroy(Error('client disconnected'));else if(event==='close')f.req.destroy();else {f.req.emit('aborted');f.req.destroy();}
 await failure(f,task);
});
test('parser failure cannot complete drain before real output close callback',async t=>{
 const f=await fixture(t),closing=gate(),release=gate();const original=fs.promises.open;
 fs.promises.open=async(...args)=>{const handle=await original(...args);const create=handle.createWriteStream.bind(handle);handle.createWriteStream=(...a)=>{const output=create(...a);const destroy=output._destroy.bind(output);output._destroy=(error,cb)=>destroy(error,async result=>{closing.resolve();await release.promise;cb(result)});return output};return handle};
 t.after(()=>{fs.promises.open=original;release.resolve()});
 const task=f.start(()=>assert.fail());task.catch(()=>{});f.req.write(file('avatar','x'.repeat(100000)).slice(0,-2));await until(async()=> (await fs.promises.readdir(f.directory)).length===1);await tick();f.req.emit('aborted');f.req.destroy();await closing.promise;
 let settled=false;task.finally(()=>settled=true).catch(()=>{});let drained=false;const drain=f.upload.drain().finally(()=>drained=true);drain.catch(()=>{});await tick();assert.equal(settled,false);assert.equal(drained,false);release.resolve();await failure(f,task);
});
test('real incoming HTTP request invokes parser and reads disk before cleanup',async t=>{
 const f=await fixture(t),completed=gate();let operation;
 const server=http.createServer((req,res)=>{req.path='/api/characters/import';const response={get headersSent(){return res.headersSent},status(c){res.statusCode=c;return this},send(v){res.end(JSON.stringify(v));return this}};
 operation=f.upload.middleware(req,response,()=>bindCharacterUploadOperation(req,f.character.run(async()=>{assert.equal(await fs.promises.readFile(req.file.path,'utf8'),'over HTTP');res.end('ok');})));operation.then(completed.resolve,completed.resolve);});
 await new Promise(r=>server.listen(0,'127.0.0.1',r));t.after(()=>new Promise(r=>server.close(r)));
 const body=file('avatar','over HTTP')+end;const result=await new Promise((resolve,reject)=>{const req=http.request({host:'127.0.0.1',port:server.address().port,path:'/api/characters/import',method:'POST',headers:{'content-type':`multipart/form-data; boundary=${boundary}`,'content-length':Buffer.byteLength(body)}},res=>{let data='';res.on('data',x=>data+=x);res.on('end',()=>resolve({status:res.statusCode,data}))});req.on('error',reject);req.end(body)});
 await completed.promise;await operation;assert.deepEqual(result,{status:200,data:'ok'});await f.upload.drain();assert.deepEqual(await fs.promises.readdir(f.directory),[]);
});
test('post-stop and unsupported routes reject before consuming body',async t=>{for(const mode of ['stop','route']){const f=await fixture(t);if(mode==='stop')f.upload.stop();else f.req.path='/api/chats/import';assert.equal(f.start(()=>assert.fail()),f.res);assert.equal(f.res.statusCode,503);assert.equal(f.req.readableFlowing,null);assert.deepEqual(await fs.promises.readdir(f.directory),[]);}});
test('real HTTP client disconnect during partial multipart settles only after cleanup',async t=>{
 const f=await fixture(t),started=gate(),completed=gate();let operation;
 const server=http.createServer((req,res)=>{req.path='/api/characters/import';const response={get headersSent(){return res.headersSent},status(c){res.statusCode=c;return this},send(v){res.end(JSON.stringify(v));return this}};operation=f.upload.middleware(req,response,()=>assert.fail('business must not run'));operation.catch(()=>{}).finally(completed.resolve);started.resolve();});
 await new Promise(r=>server.listen(0,'127.0.0.1',r));t.after(()=>new Promise(r=>server.close(r)));
 const client=http.request({host:'127.0.0.1',port:server.address().port,path:'/api/characters/import',method:'POST',headers:{'content-type':`multipart/form-data; boundary=${boundary}`,'transfer-encoding':'chunked'}});client.on('error',()=>{});client.write(file('avatar','x'.repeat(100000)).slice(0,-2));await started.promise;await until(async()=> (await fs.promises.readdir(f.directory)).length===1);client.destroy();await completed.promise;await failure(f,operation);
});
test('real unexpected second file cannot drain while first output close is delayed',async t=>{
 const f=await fixture(t),closing=gate(),release=gate();const original=fs.promises.open;
 fs.promises.open=async(...args)=>{const handle=await original(...args);const create=handle.createWriteStream.bind(handle);handle.createWriteStream=(...a)=>{const output=create(...a),destroy=output._destroy.bind(output);output._destroy=(error,cb)=>destroy(error,async result=>{closing.resolve();await release.promise;cb(result)});return output};return handle};t.after(()=>{fs.promises.open=original;release.resolve()});
 const task=f.start(()=>assert.fail());task.catch(()=>{});f.req.end(file()+file('unexpected')+end);await closing.promise;let settled=false;task.finally(()=>settled=true).catch(()=>{});await tick();assert.equal(settled,false);release.resolve();await failure(f,task);
});
test('loaded CommonJS closure contains only verified fixture paths and native modules',()=>{
 const root=new URL('./source-fixture/',import.meta.url).pathname;
 const entry=require.cache[require.resolve('multer')],seen=new Set();
 function visit(mod){if(seen.has(mod.id))return;seen.add(mod.id);assert.ok(mod.filename.startsWith(root));for(const child of mod.children)visit(child)}visit(entry);assert.ok(seen.size>=35);
});
