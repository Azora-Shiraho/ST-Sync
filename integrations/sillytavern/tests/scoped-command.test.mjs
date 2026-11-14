import test from 'node:test';
import assert from 'node:assert/strict';
import http from 'node:http';
import {fork} from 'node:child_process';
import {once} from 'node:events';
import path from 'node:path';
import {pathToFileURL} from 'node:url';
if (!process.env.STSYNC_PATCHED_TREE) throw Error('Missing actual patched tree');
const runtime = pathToFileURL(path.resolve(process.env.STSYNC_PATCHED_TREE)+'/');
const {CandidatePageFence}=await import(new URL('src/stsync/page-fence.mjs',runtime));
const {createScopedCommandControl}=await import(new URL('src/stsync/scoped-command-control.mjs',runtime));
const tick=()=>new Promise(r=>setImmediate(r));
function fixture(origin='http://localhost') {
 const pageFence=new CandidatePageFence();const session={csrfToken:'fixture-csrf'};const user={profile:{handle:'fixture'}};
 const html=pageFence.renderDocument({session,user},'<head></head>',{controlTransport:true});
 const document=html.match(/stsync-page-ticket" content="([^"]+)/)[1];
 const identity=pageFence.controlDocument(document,user.profile.handle,session.stsyncDocumentSession);
 let live=true, stops=0, release;
 let blocker=Promise.resolve();
 const server={get state(){return 'drained';},async stopAndDrain(){stops++;pageFence.closeAdmission();await blocker;return {schema:1,kind:'scoped-server-drain-result',productionEligible:false,fullApplicationConsistency:false,scopes:['settings','chats','stats','characters','groups','worldInfo','uploads','heartbeat','accessLog'].map(participant=>({participant,scope:'explicit-fixture-'+participant}))};}};
 const control=createScopedCommandControl({pageFence,server,origin,csrfEnabled:true,liveAuthorization:()=>live});
 const args={document,user:user.profile.handle,session:session.stsyncDocumentSession,job:'fixture-job',timeoutMs:1500};
 async function request(path,body,overrides={}) {
  let status=200,value;const res={set(){return this;},status(n){status=n;return this;},json(x){value=x;return this;},end(){return this;}};
  await control.handle({method:'POST',path,headers:{origin,'sec-fetch-site':'same-origin','content-type':'application/json','x-csrf-token':session.csrfToken,'x-stsync-page':document},session,user,body,...overrides},res);return {status,value};
 }
 return {pageFence,server,session,user,identity,control,args,request, revoke:()=>{live=false;},get stops(){return stops;},block(){blocker=new Promise(r=>release=r);return ()=>release();}};
}
const pollBody=f=>({bootId:f.identity.bootId,document:f.identity.document,sequence:0});
const ack=(c,sequence=1)=>({bootId:c.bootId,document:c.document,job:c.job,round:c.round,nonce:c.nonce,sequence,claim:'success'});
test('two phases, terminal control identity and bounded claim, no private browser proof',async()=>{
 const f=fixture();const run=f.control.begin(f.args);const first=await f.request('/poll',pollBody(f));assert.equal(first.value.command,'freeze-drain-scoped');
 assert.equal((await f.request('/poll',pollBody(f))).status,409);
 assert.equal((await f.request('/ack',{...ack(first.value),nonce:'bad'})).status,409);
 assert.equal(f.stops,0);const release=f.block();assert.equal((await f.request('/ack',ack(first.value))).status,200);
 await tick();assert.equal(f.pageFence.diagnostic.state,'closed');assert.throws(()=>f.pageFence.controlDocument(f.args.document,f.args.user,f.args.session));
 assert.equal((await f.request('/poll',{...pollBody(f),sequence:2})).status,204);release();await tick();
 const next=await f.request('/poll',{...pollBody(f),sequence:2});assert.equal(next.value.command,'recheck-scoped');
 await f.request('/ack',ack(next.value,3));const result=await run.result;assert.equal(result.exportReady,false);assert.equal(run.accepts({...result}),false);assert.equal(run.accepts(result),true);
 f.revoke();assert.equal(run.accepts(result),false);assert.equal(f.control.state,'failed');assert.equal(f.stops,1);
});
test('deadline, cancel and late ack remain sealed',async()=>{
 for(const mode of ['deadline','cancel','revocation']) {
  const f=fixture();const run=f.control.begin({...f.args,timeoutMs:mode==='deadline'?20:1000});const c=(await f.request('/poll',pollBody(f))).value;
  if(mode==='cancel')run.cancel();if(mode==='revocation'){f.revoke();run.cancel();}
  await assert.rejects(run.result);assert.equal((await f.request('/ack',ack(c))).status,409);await tick();assert.equal(f.stops,1);
 }
});
test('real HTTP loopback and separate Node client process; browser and auth explicit doubles',async t=>{
 let f;
 const server=http.createServer(async(req,res)=>{
  if(req.url==='/csrf-token'){res.setHeader('content-type','application/json');res.end(JSON.stringify({token:'fixture-csrf'}));return;}
  let raw='';for await(const chunk of req)raw+=chunk;
  const response={set(k,v){res.setHeader(k,v);return this;},status(s){res.statusCode=s;return this;},json(x){res.setHeader('content-type','application/json');res.end(JSON.stringify(x));return this;},end(){res.end();return this;}};
  await f.control.handle({method:req.method,path:req.url.replace('/api/stsync-scoped-command',''),headers:req.headers,body:JSON.parse(raw),
   session:req.headers['x-fixture-session']===f.session.stsyncDocumentSession?f.session:{},user:f.user},response);
 });server.listen(0,'127.0.0.1');await once(server,'listening');t.after(()=>new Promise(r=>server.close(r)));
 const origin=`http://127.0.0.1:${server.address().port}`;f=fixture(origin);const run=f.control.begin({...f.args,timeoutMs:5000});
 const child=fork(new URL('./client-child.mjs',import.meta.url),[JSON.stringify({origin,identity:f.identity,session:f.session.stsyncDocumentSession})],{stdio:['ignore','inherit','inherit','ipc']});t.after(()=>child.kill());
 const [message]=await once(child,'message');assert.equal(message.ok,true,JSON.stringify(message));assert.equal(message.frozen,true);const result=await run.result;assert.equal(run.accepts(result),true);
 const reply=once(child,'message');child.send('revoke');assert.equal((await reply)[0].revoked,true);
 // Server cannot see a private browser revocation after final ACK: result remains only a claim.
 assert.equal(run.accepts(result),true);run.cancel();assert.equal(run.accepts(result),false);
});
for (const mode of ['cancel','expire']) {
test(`real HTTP client held browser custody revokes on ${mode}`,async t=>{
 let f;
 const server=http.createServer(async(req,res)=>{
  if(req.url==='/csrf-token'){res.setHeader('content-type','application/json');res.end(JSON.stringify({token:'fixture-csrf'}));return;}
  let raw='';for await(const chunk of req)raw+=chunk;
  const response={set(k,v){res.setHeader(k,v);return this;},status(s){res.statusCode=s;return this;},json(x){res.setHeader('content-type','application/json');res.end(JSON.stringify(x));return this;},end(){res.end();return this;}};
  await f.control.handle({method:req.method,path:req.url.replace('/api/stsync-scoped-command',''),headers:req.headers,body:JSON.parse(raw),
   session:req.headers['x-fixture-session']===f.session.stsyncDocumentSession?f.session:{},user:f.user},response);
 });server.listen(0,'127.0.0.1');await once(server,'listening');t.after(()=>new Promise(r=>server.close(r)));
 const origin=`http://127.0.0.1:${server.address().port}`;f=fixture(origin);const run=f.control.begin({...f.args,timeoutMs:5000});
 const child=fork(new URL('./client-child.mjs',import.meta.url),[JSON.stringify({origin,identity:f.identity,session:f.session.stsyncDocumentSession})],{stdio:['ignore','inherit','inherit','ipc']});t.after(()=>child.kill());
 const [message]=await once(child,'message');assert.equal(message.ok,true,JSON.stringify(message));assert.equal(message.frozen,true);const result=await run.result;assert.equal(run.accepts(result),true);
 const reply=once(child,'message');child.send(mode);assert.equal((await reply)[0].revoked,true);
 // Server cannot see a private browser revocation after final ACK: result remains only a claim.
 assert.equal(run.accepts(result),mode!=='expire');run.cancel();assert.equal(run.accepts(result),false);
});
}
test('unauthenticated, cross-origin, changed session and forged identity cannot drive server',async()=>{
 const f=fixture();const run=f.control.begin(f.args);
 for(const overrides of [{headers:{}},{session:{}},{user:{profile:{handle:'other'}}}])assert.equal((await f.request('/poll',pollBody(f),overrides)).status,409);
 assert.equal((await f.request('/poll',{...pollBody(f),document:'wrong'})).status,409);
 assert.equal((await f.request('/begin',pollBody(f))).status,409);assert.equal(f.stops,0);
 const c=(await f.request('/poll',pollBody(f))).value;
 assert.equal((await f.request('/ack',{...ack(c),claim:'success',receipt:{}})).status,409);
 assert.equal(f.stops,0);run.cancel();await assert.rejects(run.result);
});
test('live authorization loss at authenticated receipt seals server and prevents late success',async()=>{
 const f=fixture();const run=f.control.begin(f.args);const c=(await f.request('/poll',pollBody(f))).value;f.revoke();
 assert.equal((await f.request('/ack',ack(c))).status,409);await assert.rejects(run.result);await tick();assert.equal(f.control.state,'failed');assert.equal(f.stops,1);
});

test('begin rejects nonstring jobs without invoking coercion',()=>{
 let coerced=false;
 for(const job of [undefined,123,null,{toString(){coerced=true;return 'coerced';}}]){
  const f=fixture();assert.throws(()=>f.control.begin({...f.args,job}));assert.equal(f.control.state,'open');assert.equal(f.stops,0);
 }assert.equal(coerced,false);
});

test('malformed or incomplete server scope results cannot reach second command',async()=>{
 for(const scopes of [undefined,[],Array(7).fill({participant:'settings',scope:'fake'})]){
  const f=fixture();f.server.stopAndDrain=async()=>({schema:1,kind:'scoped-server-drain-result',productionEligible:false,fullApplicationConsistency:false,scopes});
  const run=f.control.begin(f.args);const c=(await f.request('/poll',pollBody(f))).value;await f.request('/ack',ack(c));
  await assert.rejects(run.result);assert.equal(f.control.state,'failed');assert.equal((await f.request('/poll',{...pollBody(f),sequence:2})).status,409);
 }
});
test('instance round requires bounded authenticated state before ack and retains exact payload',async()=>{
 const {createHash}=await import('node:crypto');const f=fixture();const run=f.control.begin({...f.args,instance:'instance-1'});
 const c=(await f.request('/poll',pollBody(f))).value;assert.equal(c.browserStateRequired,true);
 assert.equal((await f.request('/ack',ack(c))).status,409);
 const payloadJson=JSON.stringify({composerDraft:'草稿',tokenCounts:{'1-123+0':2},itemizedPrompts:[{mesId:0,rawPrompt:'prompt'}]});const bytes=Buffer.from(payloadJson);
 const body={bootId:c.bootId,document:c.document,job:c.job,round:c.round,nonce:c.nonce,chatId:'chat',offset:0,totalBytes:bytes.length,sha256:createHash('sha256').update(bytes).digest('hex'),dataBase64:bytes.toString('base64')};
 assert.equal((await f.request('/state',{...body,offset:1})).status,409);
 assert.equal((await f.request('/state',body)).status,200);
 assert.equal((await f.request('/state',body)).status,409);
 assert.equal((await f.request('/ack',ack(c))).status,200);await tick();
 const recheck=(await f.request('/poll',{...pollBody(f),sequence:2})).value;
 assert.equal((await f.request('/ack',ack(recheck,3))).status,200);await run.result;
 assert.equal(run.browserState().payloadJson,payloadJson);
 const challenge='Q'.repeat(43),pending=run.qualify(challenge,1);
 const held={bootId:c.bootId,document:c.document,job:c.job,round:c.round,nonce:c.nonce};
 assert.deepEqual((await f.request('/held-poll',held)).value,{challenge,sequence:1});
 assert.equal((await f.request('/held-ack',{...held,challenge:'R'.repeat(43),sequence:1})).status,409);
 assert.equal((await f.request('/held-ack',{...held,challenge,sequence:1})).status,204);await pending;
 const revoked=run.qualify('S'.repeat(43),2);run.cancel();await assert.rejects(revoked);
assert.throws(()=>run.browserState());
});
test('private restore binds actual authenticated page, verified file digest and one-use ack',async()=>{
 const fs=await import('node:fs/promises'),os=await import('node:os'),{createHash}=await import('node:crypto');
 const {createBrowserStateRestore}=await import(new URL('src/stsync/browser-state-restore.mjs',runtime));
 const f=fixture(),dir=await fs.mkdtemp(path.join(os.tmpdir(),'state-route-'));
 const hash=x=>createHash('sha256').update(x).digest('hex');
 const payloadJson=JSON.stringify({composerDraft:'hello',tokenCounts:{},itemizedPrompts:[]});
 const envelope={schema:1,kind:'stsync-browser-state-v1',binding:{instance:'source',bootId:'boot',job:'job',user:'fixture',document:'A'.repeat(43),chatId:'chat',nonce:'B'.repeat(43)},payloadJson,payloadBytes:Buffer.byteLength(payloadJson),sha256:hash(payloadJson)};
 const raw=Buffer.from(JSON.stringify(envelope)),file=path.join(dir,'sidecar.json');await fs.writeFile(file,raw);
 const env={STSYNC_BROWSER_STATE_RESTORE:file,STSYNC_BROWSER_STATE_SHA256:hash(raw),STSYNC_BROWSER_STATE_USER:'fixture'};
 try{
  assert.throws(()=>createBrowserStateRestore({pageFence:f.pageFence,origin:'http://localhost',env:{...env,STSYNC_BROWSER_STATE_SHA256:'0'.repeat(64)}}));
  const route=createBrowserStateRestore({pageFence:f.pageFence,origin:'http://localhost',env});
  async function req(url,body,overrides={}){let status=200,value;const res={set(){return this;},type(){return this;},status(s){status=s;return this;},send(v){value=v;return this;},json(v){value=v;return this;},end(){return this;}};await route({method:'POST',path:url,body,headers:{origin:'http://localhost','sec-fetch-site':'same-origin','content-type':'application/json','x-csrf-token':f.session.csrfToken,'x-stsync-page':f.identity.document},session:f.session,user:f.user,...overrides},res);return{status,value};}
  assert.equal((await req('/restore',{}, {user:{profile:{handle:'other'}}})).status,409);
  assert.equal((await req('/ack',{sha256:hash(raw)})).status,409);
  assert.deepEqual((await req('/restore',{})).value,raw);
  assert.equal((await req('/ack',{sha256:'0'.repeat(64)})).status,409);
  assert.equal((await req('/ack',{sha256:hash(raw)})).status,204);
  assert.equal((await req('/restore',{})).status,204);
  assert.equal(await fs.readFile(path.join(dir,'consumed.json'),'utf8'),JSON.stringify({schema:1,sidecarSha256:hash(raw),targetUser:'fixture'}));
  assert.doesNotThrow(()=>createBrowserStateRestore({pageFence:f.pageFence,origin:'http://localhost',env}));
  await fs.writeFile(path.join(dir,'consumed.json'),'tampered');
  assert.throws(()=>createBrowserStateRestore({pageFence:f.pageFence,origin:'http://localhost',env}));
 }finally{await fs.rm(dir,{recursive:true,force:true});}
});

test('restore-only page registration requires no offline command and refresh invalidates old ticket',async()=>{
 const {BrowserRestorePageSession}=await import(new URL('src/stsync/browser-state-restore.mjs',runtime));
 const fence=new BrowserRestorePageSession(),req={session:{},user:{profile:{handle:'user'}}};
 const read=()=>fence.renderDocument(req,'<head></head>').match(/content="([^"]+)"/)[1];
 const first=read();fence.controlDocument(first,'user',req.session);const next=read();assert.notEqual(first,next);assert.throws(()=>fence.controlDocument(first,'user',req.session));fence.controlDocument(next,'user',req.session);assert.throws(()=>fence.controlDocument(next,'other',req.session));
});

for(const failure of ['flush','partial-write']) test(`restore receipt ${failure} failure never reissues state or acknowledges success`,async()=>{
 const fs=(await import('node:fs')).default,os=await import('node:os'),{createHash}=await import('node:crypto');
 const {createBrowserStateRestore}=await import(new URL('src/stsync/browser-state-restore.mjs',runtime));
 const f=fixture(),dir=fs.mkdtempSync(path.join(os.tmpdir(),'state-receipt-failure-'));
 const hash=x=>createHash('sha256').update(x).digest('hex'),payloadJson=JSON.stringify({composerDraft:'isolated',tokenCounts:{},itemizedPrompts:[]});
 const raw=Buffer.from(JSON.stringify({schema:1,kind:'stsync-browser-state-v1',binding:{instance:'source',bootId:'boot',job:'job',user:'fixture',document:'A'.repeat(43),chatId:'chat',nonce:'B'.repeat(43)},payloadJson,payloadBytes:Buffer.byteLength(payloadJson),sha256:hash(payloadJson)}));
 const file=path.join(dir,'sidecar.json');fs.writeFileSync(file,raw);
 const env={STSYNC_BROWSER_STATE_RESTORE:file,STSYNC_BROWSER_STATE_SHA256:hash(raw),STSYNC_BROWSER_STATE_USER:'fixture'};
 const options={pageFence:f.pageFence,origin:'http://localhost',env};
 let route=createBrowserStateRestore(options);
 async function request(url,body){let status=200,value;const res={set(){return this;},type(){return this;},status(s){status=s;return this;},send(v){value=v;return this;},json(v){value=v;return this;},end(){return this;}};await route({method:'POST',path:url,body,headers:{origin:'http://localhost','sec-fetch-site':'same-origin','content-type':'application/json','x-csrf-token':f.session.csrfToken,'x-stsync-page':f.identity.document},session:f.session,user:f.user},res);return{status,value};}
 const originalFlush=fs.fsyncSync,originalWrite=fs.writeFileSync;
 try{
  assert.deepEqual((await request('/restore',{})).value,raw);
  if(failure==='flush')fs.fsyncSync=()=>{throw Object.assign(Error('injected flush failure'),{code:'EIO'});};
  else fs.writeFileSync=(fd)=>{originalWrite(fd,'partial');throw Object.assign(Error('injected partial write'),{code:'EIO'});};
  assert.equal((await request('/ack',{sha256:hash(raw)})).status,409);
  assert.equal((await request('/restore',{})).status,409);
  assert.equal((await request('/ack',{sha256:hash(raw)})).status,409);
  assert.throws(()=>createBrowserStateRestore(options));
  fs.fsyncSync=originalFlush;fs.writeFileSync=originalWrite;
  if(failure==='partial-write')assert.throws(()=>createBrowserStateRestore(options));
  else {
   // A new process may only accept an exact receipt after a successful reflush.
   route=createBrowserStateRestore(options);
   assert.equal((await request('/restore',{})).status,204);
   assert.equal((await request('/restore',{})).value,undefined);
  }
 }finally{fs.fsyncSync=originalFlush;fs.writeFileSync=originalWrite;fs.rmSync(dir,{recursive:true,force:true});}
});

test('request lifetime hold closes all noncontrol admission and poisons premature response closure',async()=>{
 const {EventEmitter}=await import('node:events');const {createRequestLifetimeHold}=await import(new URL('src/stsync/request-lifetime-hold.mjs',runtime));
 const gate=createRequestLifetimeHold(),res=new EventEmitter();let entered=false;gate.middleware({path:'/api/save'},res,()=>entered=true);assert.equal(entered,true);
 const drain=gate.stopAndDrain({timeoutMs:1000});assert.notEqual(gate.state,'drained');let status;gate.middleware({path:'/api/other'},{status(n){status=n;return this;},json(){}},()=>assert.fail());assert.equal(status,423);
 res.emit('finish');await drain;assert.equal(gate.state,'drained');const denied=createRequestLifetimeHold(),aborted=new EventEmitter();denied.middleware({path:'/api/save'},aborted,()=>{});aborted.emit('close');await assert.rejects(denied.stopAndDrain({timeoutMs:100}));
});

test('availability never creates capture and wakes only for the private queued current page',async()=>{const f=fixture();const pending=f.request('/pending',{bootId:f.identity.bootId,document:f.identity.document});await tick();assert.equal(f.control.state,'open');assert.equal(f.stops,0);const run=f.control.begin(f.args);run.result.catch(()=>{});const r=await pending;assert.equal(r.status,200);assert.deepEqual(r.value,{bootId:f.identity.bootId,document:f.identity.document,available:true});assert.equal(f.control.state,'queued');run.cancel();await assert.rejects(run.result);});
test('foreign availability request cannot create or consume a capture',async()=>{const f=fixture();assert.equal((await f.request('/pending',{bootId:'wrong',document:f.identity.document})).status,409);assert.equal(f.control.state,'open');assert.equal(f.stops,0);});
