import { pathToFileURL } from 'node:url';
if (!process.env.STSYNC_PATCHED_TREE) throw new Error('Missing actual patched tree');
const candidate = pathToFileURL(process.env.STSYNC_PATCHED_TREE + '/');
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { EventEmitter } from 'node:events';
import { PassThrough } from 'node:stream';
const { createCharacterUploadLifecycle, bindCharacterUploadOperation, UPLOAD_SCOPE, CHARACTER_UPLOAD_SCOPE } = await import(new URL('src/stsync/character-upload-lifecycle.mjs', candidate));
const { createCharacterDiskLifecycle } = await import(new URL('src/stsync/character-disk-lifecycle.mjs', candidate));
const { createScopedServerDrain } = await import(new URL('src/stsync/server-drain-coordinator.mjs', candidate));
const defer = () => { let resolve, reject; const promise = new Promise((a,b) => { resolve=a; reject=b; }); return { promise,resolve,reject }; };
const tick = () => new Promise(resolve => setImmediate(resolve));
async function fixture(t, parser) {
    const directory = await fs.promises.mkdtemp(path.join(os.tmpdir(), 'stsync-upload-'));
    t.after(() => fs.promises.rm(directory, {recursive:true,force:true}));
    const character = createCharacterDiskLifecycle({clearInterval(){}});
    let storage;
    const multer = options => { storage=options.storage; return {single(field) {assert.equal(field,'avatar');return (req,res,cb)=>parser(storage,req,cb);}};};
    const upload = createCharacterUploadLifecycle({multer,destination:directory,characterController:character});
    const req = Object.assign(new EventEmitter(), {method:'POST',path:'/api/characters/create',headers:{'content-type':'multipart/form-data; boundary=test'},readableEnded:true});
    const res = {headersSent:false,statusCode:200,status(v){this.statusCode=v;return this;},send(){this.headersSent=true;return this;}};
    return {directory,character,upload,req,res,get storage(){return storage;}};
}
function handoff(f, work) { return () => bindCharacterUploadOperation(f.req,f.character.run(work)); }

test('partial upload and business returned promise hold drain beyond response finish and stop', async t => {
    const stream=new PassThrough(), business=defer(), wrote=defer();
    const f=await fixture(t,(storage,req,cb)=>storage._handleFile(req,{stream},(error,info)=>{req.file=info;wrote.resolve();cb(error);}));
    const task=f.upload.middleware(f.req,f.res,handoff(f,()=>{f.res.send();return business.promise;}));
    stream.write('partial');await tick(); f.upload.stop();f.character.stop();
    let drained=false;const drain=f.upload.drain().then(()=>drained=true);await tick();assert.equal(drained,false);
    stream.end('end');await wrote.promise;await tick();assert.equal(f.res.headersSent,true);assert.equal(drained,false);
    business.resolve();await task;await drain;assert.deepEqual(await fs.promises.readdir(f.directory),[]);await f.character.drain();
});
test('abort callback before late storage closure cannot complete drain or touch unrelated file', async t => {
    const stream=new PassThrough();let callback;const started=defer();
    const f=await fixture(t,(storage,req,cb)=>{callback=cb;storage._handleFile(req,{stream},()=>started.resolve());});
    await fs.promises.writeFile(path.join(f.directory,'unrelated'),'keep');
    const task=f.upload.middleware(f.req,f.res,()=>assert.fail('business must not run'));task.catch(()=>{});
    await tick();stream.write('partial');f.req.emit('aborted');callback(new Error('parser abort'));
    await assert.rejects(task);await started.promise;await assert.rejects(f.upload.drain());
    assert.deepEqual(await fs.promises.readdir(f.directory),['unrelated']);assert.equal(await fs.promises.readFile(path.join(f.directory,'unrelated'),'utf8'),'keep');
});
test('limit cleanup awaits owned unlink callback and retains swallowed upload failure', async t => {
    const stream=new PassThrough();
    const f=await fixture(t,(storage,req,cb)=>storage._handleFile(req,{stream},(error,info)=>storage._removeFile(req,info,()=>cb(new Error('LIMIT_FILE_SIZE')))));
    const task=f.upload.middleware(f.req,f.res,()=>assert.fail());stream.end('data');await assert.rejects(task);assert.equal(f.res.statusCode,503);
    await assert.rejects(f.upload.drain());assert.deepEqual(await fs.promises.readdir(f.directory),[]);
});
test('unclaimed and rejected business paths fail closed and clean only owned temp',async t=>{
    for(const kind of ['unclaimed','rejected']) {
        const stream=new PassThrough();const f=await fixture(t,(storage,req,cb)=>storage._handleFile(req,{stream},cb));
        const task=f.upload.middleware(f.req,f.res,kind==='unclaimed'?()=>{}:handoff(f,()=>Promise.reject(new Error('business failure'))));
        stream.end('payload');await assert.rejects(task);await assert.rejects(f.upload.drain());assert.deepEqual(await fs.promises.readdir(f.directory),[]);
    }
});
test('unsupported paths/methods/content modes and stopped admission never invoke parser',async t=>{
    const f=await fixture(t,()=>assert.fail('parser called'));
    for(const mutation of [()=>f.req.path='/api/chats/import',()=>{f.req.path='/api/characters/create';f.req.method='PUT';},()=>{f.req.method='POST';f.req.headers['content-type']='multipart/mixed; boundary=test';},()=>f.req.headers['content-type']='multipart/form-data',()=>{f.req.headers['content-type']='multipart/form-data; boundary=test';f.upload.stop();}]){
        mutation();f.upload.middleware(f.req,f.res,()=>assert.fail());assert.equal(f.res.statusCode,503);
    }
    assert.deepEqual(await fs.promises.readdir(f.directory),[]);
});
test('ordinary nonmultipart bypass stays intact',async t=>{
    const f=await fixture(t,()=>assert.fail());f.req.headers['content-type']='application/json';let n=0;f.upload.middleware(f.req,f.res,()=>n++);assert.equal(n,1);
});
test('late handle after parser callback is rejected before file creation',async t=>{
    let storage,req;const f=await fixture(t,(s,r,cb)=>{storage=s;req=r;cb();});
    await assert.rejects(f.upload.middleware(f.req,f.res,()=>{}));
    await new Promise(resolve=>storage._handleFile(req,{stream:new PassThrough()},error=>{assert.match(error.message,/Unowned/);resolve();}));
    assert.deepEqual(await fs.promises.readdir(f.directory),[]);
});
test('nine-participant coordinator deadline stays failed after late successful upload settlement',async t=>{
    const gate=defer();const f=await fixture(t,(_s,_r,cb)=>cb());
    const task=f.upload.middleware(f.req,f.res,handoff(f,()=>gate.promise));await tick();
    const names=['settings','chats','stats','characters','groups','worldInfo'];
    const bindings=Object.fromEntries(names.map(name=>[name,{scope:name,controller:name==='settings'?{stopAndDrain:async()=>({scope:name,productionEligible:false})}:{stop(){},drain:async()=>({scope:name,productionEligible:false})}}]));
    bindings.uploads={scope:CHARACTER_UPLOAD_SCOPE,controller:f.upload};
    bindings.heartbeat={scope:'fixture-heartbeat',controller:{stop(){},drain:async()=>({scope:'fixture-heartbeat',productionEligible:false})}};
    bindings.accessLog={scope:'fixture-access-log',controller:{stop(){},drain:async()=>({scope:'fixture-access-log',productionEligible:false})}};
    const coordinator=createScopedServerDrain({pageFence:{closeAdmission(){}},bindings});
    await assert.rejects(coordinator.stopAndDrain({timeoutMs:5}),/failed/);gate.resolve();await task;await tick();assert.equal(coordinator.state,'failed');
});
test('actual character route adapter registers returned business Promise before await',async t=>{
    const source=await fs.promises.readFile(new URL('src/endpoints/characters.js', candidate),'utf8');
    const body=source.slice(source.indexOf('function registerCharacterRoute('),source.indexOf("registerCharacterRoute('/create'"));
    const f=await fixture(t,(_s,_r,cb)=>cb());const gate=defer();let handler;
    const router={post(_route,...handlers){handler=handlers.at(-1);}};
    const diskCache={routeManaged(_route,work,req,res){return f.character.run(()=>work(req,res));}};
    const register=new Function('router','diskCache','bindCharacterUploadOperation',body+';return registerCharacterRoute;')(router,diskCache,bindCharacterUploadOperation);
    register('/create',async()=>gate.promise);
    const task=f.upload.middleware(f.req,f.res,()=>handler(f.req,f.res,()=>{}));await tick();f.character.stop();f.upload.stop();
    let done=false;const drain=f.character.drain().then(()=>done=true);await tick();assert.equal(done,false);
    gate.resolve();await task;await drain;assert.equal((await f.upload.drain()).scope,CHARACTER_UPLOAD_SCOPE);
});
test('actual server wiring retains authentication/page guard before scoped upload and ordinary multer fallback',async()=>{
    const source=await fs.promises.readFile(new URL('src/server-main.js', candidate),'utf8');
    const auth=source.indexOf('app.use(requireLoginMiddleware)');const guard=source.indexOf('? stsyncPageFence.middleware(request, response, next)',auth);
    const upload=source.indexOf('app.use(stsyncUploadDrain ? stsyncUploadDrain.middleware : multer(');const monkey=source.indexOf('app.use(multerMonkeyPatch)',upload);const routes=source.indexOf('setupPrivateEndpoints(app)',monkey);
    assert.ok(auth>0&&guard>auth&&upload>guard&&monkey>upload&&routes>monkey);
    assert.ok(source.includes('uploads: { controller: stsyncUploadDrain, scope: UPLOAD_SCOPE }'));
    assert.ok(source.includes('multer: bindPinnedUploadDependency(multer, stsyncCreateRequire(import.meta.url))'));
});
test('pre-pipeline destination failure still awaits input stream close',async t=>{
    const stream=new PassThrough();const f=await fixture(t,(storage,req,cb)=>storage._handleFile(req,{stream},cb));
    await fs.promises.rmdir(f.directory);await fs.promises.writeFile(f.directory,'not a directory');
    const task=f.upload.middleware(f.req,f.res,()=>assert.fail());await assert.rejects(task);
    assert.equal(stream.closed,true);await assert.rejects(f.upload.drain());
    assert.equal(await fs.promises.readFile(f.directory,'utf8'),'not a directory');
});
