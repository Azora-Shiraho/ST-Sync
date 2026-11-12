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
 const server={async stopAndDrain(){stops++;pageFence.closeAdmission();await blocker;return {schema:1,kind:'scoped-server-drain-result',productionEligible:false,fullApplicationConsistency:false,scopes:['settings','chats','stats','characters','groups','worldInfo','uploads','heartbeat','accessLog'].map(participant=>({participant,scope:'explicit-fixture-'+participant}))};}};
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
