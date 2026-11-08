import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { pathToFileURL } from 'node:url';
const {bindCharacterUploadOperation}=await import(pathToFileURL(path.join(process.env.STSYNC_PATCHED_TREE,'src/stsync/character-upload-lifecycle.mjs')));
import { fixture, deferred } from './helpers/character-disk-fixture.mjs';
const tick = () => new Promise(resolve => setImmediate(resolve));
const source = fs.readFileSync(path.join(process.env.STSYNC_PATCHED_TREE, 'src/endpoints/characters.js'), 'utf8');
function routes(f, overrides = {}) {
 const handlers = new Map();
 const context = vm.createContext({ diskCache:f.diskCache, bindCharacterUploadOperation, fs, fsPromises:fs.promises, path,
  express:{Router:()=>({post(name,...chain){handlers.set(name,chain.at(-1));}})},
  sanitize:x=>x, getUniqueName:x=>x, validateAvatarUrlMiddleware(){},getFileNameValidationFunction:()=>()=>{},
  console:{info(){},error(){},warn(){},debug(){}}, invalidateThumbnail(){}, ...overrides });
 vm.runInContext(source.slice(source.indexOf('export const router =')).replace('export const router =','const router ='),context);
 return handlers;
}
function response() { return {statusCode:200,headersSent:false,status(code){this.statusCode=code;return this;},sendStatus(code){this.statusCode=code;this.headersSent=true;return this;},send(body){this.body=body;this.headersSent=true;return this;}}; }
function request(f,body) {return {body,user:{profile:{handle:'alice'},directories:{characters:f.characters,chats:path.join(f.dir,'chats')}}};}
test('all 13 actual registered handlers reject new roots after stop without touching paths', async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();const map=routes(f); assert.equal(map.size,13);ctl.stop();
 for(const handler of map.values()){const res=response();await handler(request(f,{}),res);assert.equal(res.statusCode,503);}
 await ctl.drain(); assert.deepEqual(fs.readdirSync(f.characters),[]);
});
test('actual duplicate writes isolated file and duplicate failure poisons drain even with HTTP 200 error body',async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle(); const map=routes(f);fs.writeFileSync(path.join(f.characters,'a.png'),'original');
 const res=response();await map.get('/duplicate')(request(f,{avatar_url:'a.png'}),res); assert.equal(fs.readFileSync(path.join(f.characters,'a_1.png'),'utf8'),'original');await ctl.drain();
 const g=await fixture(t);const c=g.diskCache.enableLifecycle();
 // Force a finite unique-name probe.
 let probes=0;const broken2=routes(g,{fs:{...fs,existsSync:()=>++probes===1,copyFileSync(){throw false;}}});
 await broken2.get('/duplicate')(request(g,{avatar_url:'a.png'}),response());await assert.rejects(c.drain(),AggregateError);
});
test('actual delete owns awaited chat removal after avatar unlink and blocks new route admission',async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();const gate=deferred();let entered=false;
 fs.writeFileSync(path.join(f.characters,'a.png'),'original');fs.mkdirSync(path.join(f.dir,'chats','a'),{recursive:true});fs.writeFileSync(path.join(f.dir,'chats','a','chat.jsonl'),'chat');
 const map=routes(f,{fs:{...fs,promises:{...fs.promises,async rm(...args){entered=true;await gate.promise;return fs.promises.rm(...args);}}}});
 const pending=map.get('/delete')(request(f,{avatar_url:'a.png',delete_chats:true}),response());while(!entered)await tick();
 let done=false;const drain=ctl.drain().then(x=>{done=true;return x;});await tick();assert.equal(done,false);
 const rejected=response();await map.get('/duplicate')(request(f,{avatar_url:'a.png'}),rejected);assert.equal(rejected.statusCode,503);
 gate.resolve();await pending;await drain;assert.equal(fs.existsSync(path.join(f.dir,'chats','a')),false);
});
test('unsupported imports reject before deleting upload or calling auxiliary writers',async t=>{
 for(const format of ['json','png','charx','byaf']){const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();const map=routes(f);const upload=path.join(f.dir,'upload');fs.writeFileSync(upload,'keep');const req=request(f,{file_type:format});req.file={destination:f.dir,filename:'upload'};const res=response();await map.get('/import')(req,res);assert.equal(res.statusCode,503);assert.equal(fs.readFileSync(upload,'utf8'),'keep');await assert.rejects(ctl.drain(),AggregateError);}
});
test('owned child cache/write after stop completes; drain includes child registered after root snapshot',async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();const gate=deferred();let entered=false;
 const root=f.diskCache.routeManaged('/create',async()=>{entered=true;await gate.promise;await f.write();}, {},response());while(!entered)await tick();
 const drain=ctl.drain();await assert.rejects(f.write(),/closed/);gate.resolve();await root;await drain;assert.equal(fs.readFileSync(path.join(f.characters,'a.png'),'utf8'),'card');
});
test('detached child explicitly registered before root completion remains pending',async t=>{
 const gate=deferred();const f=await fixture(t,{parse:()=>gate.promise});const ctl=f.diskCache.enableLifecycle();let child;
 await f.diskCache.routeManaged('/get',async()=>{child=f.read();}, {},response());let done=false;const drain=ctl.drain().then(()=>done=true);await tick();assert.equal(done,false);gate.resolve();await child;await drain;
});
test('stale inherited operation token cannot admit late work after root settlement',async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();let late;
 await f.diskCache.routeManaged('/get',async()=>{late=new Promise(resolve=>setImmediate(()=>resolve(f.write().then(()=>false,e=>/closed/.test(e.message)))));},{},response());
 assert.equal(await late,true);await ctl.drain();assert.deepEqual(fs.readdirSync(f.characters),[]);
});
for(const value of [undefined,null,false,0,''])test('falsy route rejection retained: '+String(value),async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();await assert.rejects(f.diskCache.routeManaged('/create',()=>Promise.reject(value),{},response()));await assert.rejects(ctl.drain(),AggregateError);
});
test('response send does not settle owned business operation',async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();const gate=deferred();const res=response();let sent=false;
 const work=f.diskCache.routeManaged('/create',async(req,res)=>{res.send('ok');sent=true;await gate.promise;await f.write();},{},res);while(!sent)await tick();let done=false;const drain=ctl.drain().then(()=>done=true);await tick();assert.equal(done,false);gate.resolve();await work;await drain;
});
test('actual rename owns new card write, chat copy/remove and old avatar removal across stop',async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();const gate=deferred();let entered=false;
 fs.writeFileSync(path.join(f.characters,'a.png'),'original');fs.mkdirSync(path.join(f.dir,'chats','a'),{recursive:true});fs.writeFileSync(path.join(f.dir,'chats','a','chat.jsonl'),'history');
 const map=routes(f,{getPngName:x=>x,getCharaCardV2:x=>x,_:{set(o,k,v){if(k==='data.name')o.data.name=v;else o[k]=v;}},
  readCharacterData:async()=>{entered=true;await gate.promise;return '{"name":"a","data":{"name":"a"}}';},writeCharacterData:f.writeCharacterData});
 const res=response();const work=map.get('/rename')(request(f,{avatar_url:'a.png',new_name:'b'}),res);for(let i=0;!entered&&i<100;i++)await tick();assert.equal(entered,true);const drain=ctl.drain();gate.resolve();await work;await drain;
 assert.equal(res.statusCode,200);assert.equal(fs.readFileSync(path.join(f.characters,'b.png'),'utf8'),'card');assert.equal(fs.existsSync(path.join(f.characters,'a.png')),false);assert.equal(fs.readFileSync(path.join(f.dir,'chats','b','chat.jsonl'),'utf8'),'history');assert.equal(fs.existsSync(path.join(f.dir,'chats','a')),false);
});
test('actual create owns chat mkdir, upload cleanup and helper write',async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();fs.mkdirSync(path.join(f.dir,'chats'));fs.writeFileSync(path.join(f.dir,'upload'),'image');
 const map=routes(f,{charaFormatData:x=>x,tryParse:()=>undefined,writeCharacterData:f.writeCharacterData});
 const req=request(f,{ch_name:'a',file_name:'a'});req.file={destination:f.dir,filename:'upload'};req.query={};const res=response();await map.get('/create')(req,res);await ctl.drain();
 assert.equal(res.statusCode,200);assert.equal(fs.existsSync(path.join(f.dir,'upload')),false);assert.equal(fs.existsSync(path.join(f.dir,'chats','a')),true);assert.equal(fs.readFileSync(path.join(f.characters,'a.png'),'utf8'),'card');
});
