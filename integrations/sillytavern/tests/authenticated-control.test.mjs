import { pathToFileURL } from 'node:url';
if (!process.env.STSYNC_PATCHED_TREE) throw new Error('Missing actual patched tree');
const candidate = pathToFileURL(process.env.STSYNC_PATCHED_TREE + '/');
import {test} from 'node:test';
import assert from 'node:assert/strict';
import http from 'node:http';
const {CandidatePageFence} = await import(new URL('src/stsync/page-fence.mjs', candidate));
const {createAuthenticatedControlTransport, installControlBodyGuard} = await import(new URL('src/stsync/authenticated-control.mjs', candidate));

// Actual loopback HTTP; authentication/session and JSON parser are explicit doubles.
// This is not execution of pinned Express/cookie-session/csrf-sync dependencies.
async function fixture(t) {
 const pageFence = new CandidatePageFence();
 const sessions = {a:{csrfToken:'csrf-a'}, b:{csrfToken:'csrf-b'}};
 const users = {a:'alice', b:'bob'};
 function register(account='a') {
  const html=pageFence.renderDocument({user:{profile:{handle:users[account]}},session:sessions[account]},'<head></head>');
  return html.match(/content="([^"]+)"/)[1];
 }
 const document = register(), bootId=pageFence.diagnostic.bootId;
 const control=createAuthenticatedControlTransport({pageFence,origin:'http://candidate.invalid',csrfEnabled:true});
 const server=http.createServer(async(req,res)=>{
  res.status=n=>{res.statusCode=n;return res;}; res.set=(k,v)=>{res.setHeader(k,v);return res;};
  res.json=b=>{res.setHeader('Content-Type','application/json');res.end(JSON.stringify(b));};
  const account=req.headers['x-test-account'] || 'a';
  req.session=sessions[account];req.user={profile:{handle:users[account]}};
  req.path=req.url.replace('/api/stsync-control','');
  if(req.headers['content-type']!=='application/json'||req.headers['content-encoding'])return res.status(415).end();
  let raw=''; for await(const chunk of req){raw+=chunk; if(Buffer.byteLength(raw)>1024)return res.status(413).end();}
  try{req.body=JSON.parse(raw);}catch{return res.status(400).end();}
  control.handle(req,res);
 });
 await new Promise(r=>server.listen(0,'127.0.0.1',r));
 t.after(()=>new Promise(r=>{server.closeAllConnections();server.close(r);}));
 async function send(path='/poll',body={bootId,document,sequence:0},headers={}) {
  const response=await fetch(`http://127.0.0.1:${server.address().port}/api/stsync-control${path}`,{method:'POST',headers:{origin:'http://candidate.invalid','content-type':'application/json','sec-fetch-site':'same-origin','x-csrf-token':'csrf-a','x-stsync-page':document,...headers},body:typeof body==='string'?body:JSON.stringify(body)});
  const text=await response.text();return {status:response.status,body:text?JSON.parse(text):null};
 }
 const begin=(extra={})=>control.begin({document,user:'alice',session:sessions.a.stsyncDocumentSession,job:'job_1',timeoutMs:2000,...extra});
 const ack=command=>{const {command:_,deadline,...rest}=command;return {...rest,claim:'success'};};
 return {pageFence,sessions,users,document,bootId,control,register,send,begin,ack};
}
test('authenticated one-use CLAIM only; replay, duplicate poll and unsupported commands rejected',async t=>{
 const f=await fixture(t),r=f.begin();const p=await f.send();assert.equal(p.status,200);
 assert.equal((await f.send()).status,409);
 for(const [key,value] of [['job','other'],['round','old'],['nonce','old'],['sequence',0],['bootId','old'],['document','old']]) assert.equal((await f.send('/ack',{...f.ack(p.body),[key]:value})).status,409);
 assert.equal((await f.send('/begin',{})).status,409);
 assert.equal((await f.send('/ack',{...f.ack(p.body),exportReady:true})).status,409);
 assert.equal((await f.send('/ack',f.ack(p.body))).status,200);
 const claim=await r.result;assert.equal(claim.kind,'authenticated-browser-claim');assert.equal(claim.exportReady,false);
 assert.equal(r.takeClaim().claim,'success');assert.throws(()=>r.takeClaim());
 assert.equal((await f.send('/ack',f.ack(p.body))).status,409);
});
test('missing and mismatched origin, user, session, CSRF and page headers fail closed',async t=>{
 const f=await fixture(t),r=f.begin();
 for(const headers of [{origin:''},{origin:'http://evil.invalid'},{'x-csrf-token':''},{'x-stsync-page':''},{'sec-fetch-site':''},{'x-test-account':'b','x-csrf-token':'csrf-b'},{'x-test-account':'unknown'}])assert.equal((await f.send('/poll',undefined,headers)).status,409);
 const original=f.sessions.a.stsyncDocumentSession;f.sessions.a.stsyncDocumentSession='changed';assert.equal((await f.send()).status,409);f.sessions.a.stsyncDocumentSession=original;
 assert.equal((await f.send('/poll',{bootId:'old',document:f.document,sequence:0})).status,409);
 r.cancel();assert.equal((await r.result).state,'cancelled');
});
test('second page at any transition and after claim prevents private consumption',async t=>{
 const f=await fixture(t),r=f.begin(),p=await f.send();
 assert.equal((await f.send('/ack',f.ack(p.body))).status,200);await r.result;
 f.register();assert.throws(()=>r.takeClaim());assert.throws(()=>f.begin());assert.equal((await f.send()).status,409);
});
test('competing session, closed fence, cancelled and expired rounds reject completion',async t=>{
 for(const mode of ['session','closed','cancel','timeout','page']){
  const f=await fixture(t),r=f.begin({timeoutMs:mode==='timeout'?100:2000}),p=await f.send();assert.equal(p.status,200);
  if(mode==='session')f.sessions.a.stsyncDocumentSession='changed';
  if(mode==='closed')f.pageFence.closeAdmission();
  if(mode==='cancel')r.cancel();
  if(mode==='page')f.register();
  if(mode==='timeout')await new Promise(r=>setTimeout(r,120));
  assert.equal((await f.send('/ack',f.ack(p.body))).status,409);r.cancel();assert.throws(()=>r.takeClaim());
 }
});
test('bounded, malformed, reordered bodies and failure claims',async t=>{
 const f=await fixture(t),r=f.begin();
 assert.equal((await f.send('/poll','{')).status,400);
 assert.equal((await f.send('/poll','x'.repeat(1025))).status,413);
 assert.equal((await f.send('/poll',{}, {'content-type':'application/x-www-form-urlencoded'})).status,415);
 assert.equal((await f.send('/poll',[],{})).status,409);
 assert.equal((await f.send('/ack',{bootId:f.bootId,document:f.document,job:'job_1',round:'invented',nonce:'invented',sequence:1,claim:'success'})).status,409);
 const p=await f.send();assert.equal((await f.send('/ack',{...f.ack(p.body),claim:'failure'})).status,200);assert.equal((await r.result).claim,'failure');
});
test('multiuser isolation and AbortSignal; no cross-user scope action',async t=>{
 const f=await fixture(t),bob=f.register('b'),abort=new AbortController(),alice=f.begin({signal:abort.signal});
 const br=f.control.begin({document:bob,user:'bob',session:f.sessions.b.stsyncDocumentSession,job:'bob',timeoutMs:2000});
 abort.abort();assert.equal((await alice.result).state,'cancelled');
 const p=await f.send('/poll',{bootId:f.bootId,document:bob,sequence:0},{'x-test-account':'b','x-csrf-token':'csrf-b','x-stsync-page':bob});
 assert.equal(p.status,200);assert.equal((await f.send('/ack',f.ack(p.body))).status,409);br.cancel();
});
test('configuration and early parser mounting contract',()=>{
 const calls=[];installControlBodyGuard({use:(...args)=>calls.push(args)},{json:opts=>{assert.deepEqual(opts,{limit:1024,strict:true,inflate:false});return ()=>{};}});
 assert.equal(calls[0][0],'/api/stsync-control');
 for(const opts of [{csrfEnabled:false},{origin:'http://a/'},{maxRounds:0}])assert.throws(()=>createAuthenticatedControlTransport({pageFence:new CandidatePageFence(),origin:'http://a',csrfEnabled:true,...opts}));
});
test('round capacity, busy document and timeout revoke late consumption',async t=>{
 const f=await fixture(t),control=createAuthenticatedControlTransport({pageFence:f.pageFence,origin:'http://candidate.invalid',csrfEnabled:true,maxRounds:1});
 const options={document:f.document,user:'alice',session:f.sessions.a.stsyncDocumentSession,job:'capacity',timeoutMs:5};
 const r=control.begin(options);assert.throws(()=>control.begin(options));
 assert.equal((await r.result).state,'timed-out');assert.throws(()=>control.begin(options));
 const claim=f.begin({timeoutMs:100}),p=await f.send();await f.send('/ack',f.ack(p.body));await claim.result;
 await new Promise(r=>setTimeout(r,120));assert.throws(()=>claim.takeClaim());
});
test('candidate source mounts guard before large parsers and handler after auth/CSRF',async()=>{
 const {readFile}=await import('node:fs/promises');
 const source=await readFile(new URL('src/server-main.js', candidate),'utf8');
 assert.ok(source.indexOf('installControlBodyGuard(app, bodyParser)')<source.indexOf("bodyParser.json({ limit: '500mb' })"));
 const mount=source.indexOf("app.use('/api/stsync-control', stsyncControl.handle)");
 assert.ok(source.indexOf('app.use(requireLoginMiddleware)')<mount);
 assert.ok(source.indexOf('app.use(csrfSyncProtection.csrfSynchronisedProtection)')<mount);
 assert.ok(source.indexOf('app.use(setUserDataMiddleware)')<mount);
 assert.ok(source.indexOf('app.use(cookieSession(')<mount);
 assert.ok(mount<source.indexOf('stsyncPageFence.middleware(request'));
 assert.equal(source.includes('stsyncControl.begin('),false);
 assert.ok(source.includes('controlTransport: stsyncControlEnabled'));
});
test('browser helper emits only unsupported and never renews/calls controller (DOM/fetch doubles)',async()=>{
 const {readFile}=await import('node:fs/promises');
 const source=await readFile(new URL('public/scripts/stsync-control-report.js', candidate),'utf8');
 const oldDocument=globalThis.document,oldFetch=globalThis.fetch;
 const calls=[];
 globalThis.document={querySelectorAll:selector=>[{getAttribute:()=>selector.includes('boot')?'boot':'doc'}]};
 globalThis.fetch=async(path,options)=>{
  calls.push({path,options});
  if(path==='/csrf-token')return {ok:true,json:async()=>({token:'csrf'})};
  if(path.endsWith('/poll'))return {ok:true,status:200,json:async()=>({bootId:'boot',document:'doc',job:'job',round:'round',nonce:'nonce',sequence:1,command:'report-only',deadline:Date.now()+1000})};
  return {ok:true};
 };
 try{
  const helper=await import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`);
  assert.equal((await helper.reportUnsupportedControlRound()).state,'unsupported');
  assert.equal(JSON.parse(calls[2].options.body).claim,'unsupported');
  await assert.rejects(helper.reportUnsupportedControlRound());
 }finally{globalThis.document=oldDocument;globalThis.fetch=oldFetch;}
});

test('closed fence after ACK rejects private claim consumption',async t=>{
 const f=await fixture(t),r=f.begin(),p=await f.send();
 assert.equal((await f.send('/ack',f.ack(p.body))).status,200);await r.result;
 f.pageFence.closeAdmission();assert.throws(()=>r.takeClaim());
});
