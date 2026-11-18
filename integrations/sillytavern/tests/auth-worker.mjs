import assert from 'node:assert/strict';
import {EventEmitter} from 'node:events';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import vm from 'node:vm';
import {spawnSync} from 'node:child_process';
import {createRequire} from 'node:module';
import {pathToFileURL,fileURLToPath} from 'node:url';
const root=pathToFileURL(path.resolve(process.env.STSYNC_PATCHED_TREE || new URL('../runtime/',import.meta.url).pathname)+'/');
const {pinnedAuthorization:host}=await import(new URL('src/stsync/pinned-authorization.mjs',root));
const {CandidatePageFence}=await import(new URL('src/stsync/page-fence.mjs',root));
const {createPinnedScopedCommandControl}=await import(new URL('src/stsync/pinned-scoped-command.mjs',root));
const mode=process.argv[2];
const temp=fs.mkdtempSync(path.join(os.tmpdir(),'stsync-account-host-'));
const vendor=path.resolve(process.env.STSYNC_VENDOR || new URL('./vendor/node-persist/',import.meta.url).pathname);
fs.mkdirSync(path.join(temp,'node_modules'));fs.symlinkSync(vendor,path.join(temp,'node_modules/node-persist'));
const require=createRequire(path.join(temp,'fixture.cjs'));const storage=require('node-persist');
const read=p=>fs.readFileSync(new URL(p,root),'utf8');
const users=read('src/users.js');
function fn(name){const start=users.search(new RegExp('export (?:async )?function '+name+'\\('));assert.ok(start>=0);const tail=users.slice(start);return tail.slice(0,tail.search(/^}/m)+1).replace('export ','').replaceAll('import.meta.url',JSON.stringify(import.meta.url));}
const color=new Proxy({}, {get:()=>x=>x});
const ctx={storage,crypto,path,setImmediate,console:{log(){},warn(){},error(){},info(){}},color,KEY_PREFIX:'user:',ENABLE_ACCOUNTS:mode==='unsupported'?undefined:!mode.startsWith('single-user'),AUTHELIA_AUTH:false,AUTHENTIK_AUTH:false,PER_USER_BASIC_AUTH:false,
 getConfigValue:()=>false,pinnedAuthorization:host,stsyncAuthorizationRequire:()=>require,toKey:x=>'user:'+x,toAvatarKey:x=>'avatar:'+x,getUserDirectories:()=>({root:temp}),getIpAddress:()=> 'fixture',PREFER_REAL_IP_HEADER:false,
 loginLimiter:{async consume(){},async delete(){}},RateLimiterRes:class {},resetLimiter:{async get(){return null},async consume(){},async delete(){}},getPasswordSalt:()=> 'new-salt',requireAdminMiddleware(){},slugify:x=>x,
 DEFAULT_USER:{handle:'default',password:'',salt:'',enabled:true},MFA_CACHE:new Map(),RESET_CACHE:new Map(),fsPromises:fs.promises,ensurePublicDirectoriesExist:async()=>{},checkForNewContent:async()=>{},retryAfter:r=>r};
vm.createContext(ctx);for(const name of ['getPasswordHash','getAccountVersion','getAllUserHandles','initUserStorage','setUserDataMiddleware'])vm.runInContext(fn(name),ctx);
// Same-realm async functions preserve the application's promise scheduling.
if(mode==='single-user-first-start'){
 ctx.pinnedAuthorization={...host,initialize(...args){
  const i=storage.defaultInstance;console.log('first-start storage guard',JSON.stringify({instance:!!i,ttl:i?.options.ttl,expiredInterval:i?.options.expiredInterval,processingWriteQueue:i?.processingWriteQueue,queueKeys:Object.keys(i?.q??{}).length}));
  return host.initialize(...args);
 }};
 const names=Object.keys(ctx);
 ctx.initUserStorage=Function(...names,fn('initUserStorage')+';return initUserStorage;')(...names.map(k=>ctx[k]));
}
const account={handle:'alice',enabled:true,admin:true,created:1,password:mode==='passwordless-account'?'':ctx.getPasswordHash('pw','salt'),salt:'salt',name:'Alice'};
const other={...account,handle:'bob',admin:false};
function response(){return {code:200,value:null,status(n){this.code=n;return this},json(x){this.value=x;return this},sendStatus(n){this.code=n;return this},end(){return this},set(){return this}}}
function route(file,name){const text=read('src/endpoints/'+file);const start=text.indexOf("router.post('/"+name+"'");assert.ok(start>=0);const end=text.indexOf('\n});',start)+4;const c={...ctx,router:{post(_path,...handlers){c.handler=handlers.at(-1)}}};vm.createContext(c);vm.runInContext(text.slice(start,end),c);return c.handler;}
async function login(){const request={method:'POST',path:'/login',body:{handle:'alice',password:'pw'},session:{csrfToken:'fixture-csrf'}};const res=response();await route('users-public.js','login')(request,res);assert.equal(res.code,200);assert.match(request.session.stsyncAuthorization,/^[\w-]{43}$/);return request;}
async function observe(request){request.path='/';request.method='GET';const res=response();let next=false;await ctx.setUserDataMiddleware(request,res,()=>next=true);assert.equal(next,true);assert.equal(res.code,200);}
const tick=()=>new Promise(r=>setImmediate(r));
let drainRelease;const done=Symbol('done');
try {
 if(mode!=='single-user-first-start'){await storage.init({dir:path.join(temp,'_storage'),ttl:false,expiredInterval:0,writeQueue:false});await storage.setItem('user:alice',account);await storage.setItem('user:bob',other);storage.stopWriteQueueInterval();}
 else assert.equal(fs.existsSync(path.join(temp,'_storage')),false);
 // Execute the fixed actual initUserStorage, not an injected authorization callback.
 if(mode==='unsupported'){await assert.rejects(ctx.initUserStorage(temp));assert.equal(host.state,'terminal');console.log('PASS',mode);throw done;}
 await ctx.initUserStorage(temp);
 if(mode==='ordinary'){
  assert.equal(host.enabled,false);assert.equal(host.state,'uninitialized');
  const request={method:'POST',path:'/login',body:{handle:'alice',password:'pw'},session:{csrfToken:'fixture-csrf'}};const res=response();await route('users-public.js','login')(request,res);assert.equal(res.code,200);assert.equal(request.session.stsyncAuthorization,undefined);await observe(request);
  const page=new CandidatePageFence();assert.match(page.renderDocument(request,'<head></head>'),/stsync-page-ticket/);assert.throws(()=>createPinnedScopedCommandControl({}));
  host.terminate();assert.equal(host.state,'uninitialized');console.log('PASS',mode);throw done;
 }
 assert.equal(host.state,'ready');
 if(mode==='single-user-first-start'){
  assert.deepEqual(await storage.getItem('user:default'),ctx.DEFAULT_USER);
  assert.equal(storage.defaultInstance.processingWriteQueue,false);
  assert.equal(Object.keys(storage.defaultInstance.q).length,0);
 }
 if(mode.startsWith('single-user')){
  assert.equal(host.accountMode,'single');
  const request={method:'GET',path:'/',body:{handle:'bob'},session:{csrfToken:'fixture-csrf'}};
  await observe(request);
  assert.equal(request.user.profile,ctx.DEFAULT_USER);
  assert.equal(request.session.handle,ctx.DEFAULT_USER.handle);
  const fence=new CandidatePageFence();const html=fence.renderDocument(request,'<head></head>');
  assert.equal(html.includes('stsync-account-mode'),false);
  const doc=html.match(/stsync-page-ticket" content="([^"]+)/)[1];
  const binding=fence.controlDocument(doc,ctx.DEFAULT_USER.handle,request.session.stsyncDocumentSession);
  const now=Date.now;Date.now=()=>now()+300001;
  try{assert.equal(host.current(binding),true);assert.equal(host.reauthenticateDocument,undefined);}finally{Date.now=now;}
  assert.throws(()=>fence.controlDocument(doc,'bob',request.session.stsyncDocumentSession));
  const clone={...ctx.DEFAULT_USER};assert.throws(()=>host.acceptDefaultUser({...request,user:{profile:clone}},clone));
  if(mode==='single-user-mutation'){
   request.session.handle='bob';assert.equal(host.currentSession(binding),false);assert.equal(host.state,'terminal');
  }else{
   host.logout(request);assert.equal(host.currentSession(binding),false);
  }
  console.log('PASS',mode);throw done;
 }
 if(mode==='wrong-password'){
  const req={method:'POST',path:'/login',body:{handle:'alice',password:'bad'},session:{csrfToken:'fixture-csrf'}};
  const res=response();await route('users-public.js','login')(req,res);assert.equal(res.code,403);
  assert.equal(req.session.stsyncAuthorization,undefined);assert.equal(host.state,'ready');console.log('PASS',mode);throw done;
 }
 if(mode==='restart-replay'){
  const old=JSON.parse(process.argv[3]);const request={method:'GET',path:'/',session:{...old},body:{handle:'bob'}};
  await observe(request);assert.notEqual(request.session.stsyncAuthorization,old.stsyncAuthorization);
  assert.equal(request.session.stsyncDocumentSession,undefined);
  assert.match(new CandidatePageFence().renderDocument(request,'<head></head>'),/stsync-page-ticket/);
  assert.equal(request.user.profile.handle,'alice');assert.equal(host.state,'ready');console.log('PASS',mode);throw done;
 }
 if(['existing-cookie-login','old-cookie-login'].includes(mode)){
  const request={method:'GET',path:'/',body:{handle:'bob'},session:{handle:'alice',version:ctx.getAccountVersion(account),csrfToken:'fixture-csrf',...(mode==='old-cookie-login'?{stsyncAuthorization:'old-boot-opaque-token',stsyncDocumentSession:'old-document'}:{})}};
  await observe(request);assert.equal(request.user.profile.handle,'alice');
  assert.match(request.session.stsyncAuthorization,/^[\w-]{43}$/);assert.equal(request.session.stsyncDocumentSession,undefined);
  assert.match(new CandidatePageFence().renderDocument(request,'<head></head>'),/stsync-page-ticket/);
  console.log('PASS',mode);throw done;
 }
 const request=await login();await observe(request);
 if(mode==='same-document-session'){
  const fence=new CandidatePageFence();const html=fence.renderDocument(request,'<head></head>');const doc=html.match(/stsync-page-ticket" content="([^"]+)/)[1];const binding=fence.controlDocument(doc,'alice',request.session.stsyncDocumentSession);
  const originalSession=request.session.stsyncDocumentSession,oldGrant=request.session.stsyncAuthorization;
  const now=Date.now;Date.now=()=>now()+600001;
  try{
   await observe(request);assert.equal(host.current(binding),true);assert.equal(host.state,'ready');
   assert.equal(request.session.stsyncDocumentSession,originalSession);assert.equal(request.session.stsyncAuthorization,oldGrant);
   assert.equal(host.reauthenticateDocument,undefined);assert.equal(host.needsPasswordLogin,undefined);
   assert.equal(host.current({...binding,user:'bob'}),false);
   const ordinary=Object.assign(new EventEmitter(),response());let admitted=false;fence.middleware({...request,headers:{'x-stsync-page':doc}},ordinary,()=>admitted=true);assert.equal(admitted,true);ordinary.emit('finish');
   host.logout(request);assert.equal(host.currentSession(binding),false);
   const res=response();let next=false;await ctx.setUserDataMiddleware(request,res,()=>next=true);assert.equal(next,false);assert.equal(res.code,403);
  }finally{Date.now=now;}
  console.log('PASS',mode);throw done;
 }
 if(mode==='session-version-changed'){
  request.session.version='old-version';const res=response();let next=false;await ctx.setUserDataMiddleware(request,res,()=>next=true);
  assert.equal(next,false);assert.equal(res.code,403);assert.equal(request.session,null);console.log('PASS',mode);throw done;
 }
 if(mode==='logout-writer-fence'){
  const page=new CandidatePageFence();const html=page.renderDocument(request,'<head></head>');const doc=html.match(/stsync-page-ticket\" content=\"([^\"]+)/)[1];
  const replay={...request,session:JSON.parse(JSON.stringify(request.session)),headers:{'x-stsync-page':doc}};
  await route('users-private.js','logout')(request,response());let passed=false;const res=response();page.middleware(replay,res,()=>passed=true);assert.equal(passed,false);assert.equal(res.code,409);console.log('PASS',mode);throw done;
 }
 if(mode==='logout-after-revocation'){
  host.terminate();request.method='POST';request.path='/api/users/logout';const res=response();let admitted=false;await ctx.setUserDataMiddleware(request,res,()=>admitted=true);assert.equal(admitted,true);
  request.path='/logout';await route('users-private.js','logout')(request,res);assert.equal(res.code,204);assert.equal(request.session,null);assert.equal(host.state,'terminal');console.log('PASS',mode);throw done;
 }

 if(mode==='grant-budget'){
  for(let i=1;i<16;i++)await login();
  await assert.rejects(login());assert.equal(host.state,'terminal');console.log('PASS',mode);throw done;
 }
 if(mode==='grant-release'){
  for(let i=0;i<32;i++){const fresh=await login();host.logout(fresh);}
  assert.equal(host.state,'ready');console.log('PASS',mode);throw done;
 }
 if(mode==='listener-budget'){
  const unsub=host.subscribe(()=>{});unsub();
  for(let i=0;i<128;i++)host.subscribe(()=>{});
  assert.throws(()=>host.subscribe(()=>{}));assert.equal(host.state,'terminal');console.log('PASS',mode);throw done;
 }
 if(mode==='document-budget' || mode==='document-release'){
  request.session.stsyncDocumentSession='test-document-session';
  const binding={bootId:'test-boot',user:'alice',session:'test-document-session'};
  for(let i=0;i<128;i++)host.bindDocument(request,{...binding,document:'document-'+i});
  if(mode==='document-budget'){assert.throws(()=>host.bindDocument(request,{...binding,document:'overflow'}));assert.equal(host.state,'terminal');}
  else {
   host.logout(request);const fresh=await login();await observe(fresh);fresh.session.stsyncDocumentSession='test-document-session';
   host.bindDocument(fresh,{...binding,document:'replacement'});assert.equal(host.state,'ready');
  }
  console.log('PASS',mode);throw done;
 }
 const cookieCopy=JSON.parse(JSON.stringify(request.session));
 if(mode==='old-boot'){
  const child=spawnSync(process.execPath,[fileURLToPath(new URL('./auth-worker.mjs',import.meta.url)),'restart-replay',JSON.stringify(cookieCopy)],{env:process.env,encoding:'utf8',timeout:10000});assert.equal(child.status,0,child.stderr);assert.match(child.stdout,/PASS restart-replay/);console.log('PASS',mode);throw done;
 }
 const fence=new CandidatePageFence();const html=fence.renderDocument(request,'<head></head>',{controlTransport:true});const document=html.match(/stsync-page-ticket" content="([^"]+)/)[1];
 const binding=fence.controlDocument(document,'alice',request.session.stsyncDocumentSession);assert.equal(host.current(binding),true);
 if(mode.startsWith('observation-')){
  const firstProfile=request.user.profile, firstSession=request.session;
  let fresh;const retained=[];
  const count=mode==='observation-budget'?4095:1300;
  for(let i=0;i<count;i++){
   fresh={session:JSON.parse(JSON.stringify(firstSession))};await observe(fresh);if(mode==='observation-budget')retained.push(fresh);
   assert.notEqual(fresh.user.profile,firstProfile);
   assert.notEqual(fresh.session,firstSession);
  }
  assert.equal(host.current(binding),true);
  if(mode==='observation-budget'){
   // Re-observing the same pair at the exact budget is not new retention.
   for(let i=0;i<16;i++)host.observeRequest(fresh);
   assert.equal(host.current(binding),true);
   await assert.rejects(observe({session:JSON.parse(JSON.stringify(firstSession))}));
   assert.equal(host.state,'terminal');assert.equal(host.current(binding),false);
  }else if(mode==='observation-old-profile'){
   firstProfile.enabled=false;assert.equal(host.current(binding),false);assert.equal(host.state,'terminal');
  }else if(mode==='observation-old-session'){
   firstSession.version='changed';assert.equal(host.current(binding),false);assert.equal(host.state,'terminal');
  }else if(mode==='observation-logout'){
   host.logout(fresh);assert.equal(host.current(binding),false);
   const res=response();let next=false;await ctx.setUserDataMiddleware({session:JSON.parse(JSON.stringify(firstSession))},res,()=>next=true);assert.equal(next,false);assert.equal(res.code,403);assert.equal(host.current(binding),false);
  }
  console.log('PASS',mode);throw done;
 }
 const server={async stopAndDrain(){fence.closeAdmission();if(mode==='during-drain')await new Promise(r=>drainRelease=r);return {schema:1,kind:'scoped-server-drain-result',productionEligible:false,fullApplicationConsistency:false,scopes:['settings','chats','stats','characters','groups','worldInfo','uploads','heartbeat','accessLog'].map(participant=>({participant,scope:'fixture-server-scope'}))}}};
 const control=createPinnedScopedCommandControl({pageFence:fence,server,origin:'http://localhost',csrfEnabled:true});
 const run=control.begin({document,user:'alice',session:binding.session,job:'auth-test',timeoutMs:mode==='timeout'?15:2000});
 async function call(url,body){const res=response();await control.handle({method:'POST',path:url,headers:{origin:'http://localhost','sec-fetch-site':'same-origin','content-type':'application/json','x-csrf-token':request.session?.csrfToken,'x-stsync-page':document},session:request.session,user:request.user,body},res);return res;}
 const poll=sequence=>call('/poll',{bootId:binding.bootId,document,sequence});
 const ack=c=>call('/ack',{bootId:c.bootId,document:c.document,job:c.job,round:c.round,nonce:c.nonce,sequence:c.sequence,claim:'success'});
 if(mode==='timeout'){await assert.rejects(run.result);assert.equal(control.state,'failed');console.log('PASS',mode);throw done;}
 if(mode.startsWith('mutation-')){
  const name=mode.slice(9);const file=['disable','enable','promote','demote','delete','create'].includes(name)?'users-admin.js':name==='recover-step2'?'users-public.js':'users-private.js';
  // Empty request is intentional: even a rejected account write revokes BEFORE its first await.
  const pending=route(file,name)({...request,body:{}},response());assert.equal(host.current(binding),false);assert.equal(control.state,'failed');await pending;await assert.rejects(run.result);console.log('PASS',mode);throw done;
 }
 if(mode==='store-alias'){
  const pending=storage.set('user:bob',{...other,enabled:false});assert.equal(host.current(binding),false);assert.equal(control.state,'failed');await assert.rejects(run.result);await pending;console.log('PASS',mode);throw done;
 }
 if(mode==='storage-failure'){
  const circular={};circular.self=circular;assert.throws(()=>storage.setItem('user:bob',circular));assert.equal(host.current(binding),false);await assert.rejects(run.result);console.log('PASS',mode);throw done;
 }
 const first=await poll(0);assert.equal(first.code,200);await ack(first.value);await tick();
 if(mode==='during-drain'){
  await route('users-private.js','logout')(request,response());assert.equal(control.state,'failed');await assert.rejects(run.result);drainRelease();await tick();assert.equal(control.state,'failed');console.log('PASS',mode);throw done;
 }
 const second=await poll(2);assert.equal(second.value.command,'recheck-scoped');await ack(second.value);const receipt=await run.result;assert.equal(run.accepts(receipt),true);assert.equal(receipt.exportReady,false);
 if(mode==='fenced-account-intent'){
  host.beforeWriterFence({method:'POST',path:'/change-password'});assert.equal(run.accepts(receipt),false);assert.equal(control.state,'failed');
 } else if(mode==='reader-tamper'){
  storage.defaultInstance.readFile=async()=>({value:account});assert.equal(run.accepts(receipt),false);assert.equal(control.state,'failed');
 } else if(mode==='profile-mutation'){
  request.user.profile.enabled=false;assert.equal(run.accepts(receipt),false);assert.equal(control.state,'failed');
 } else if(mode.startsWith('actual-')){
  const name=mode.slice(7);const res=response();const pending=route(name==='change-password'?'users-private.js':'users-admin.js',name)({...request,body:{handle:'bob',newPassword:'new-pass'}},res);
  assert.equal(run.accepts(receipt),false);assert.equal(control.state,'failed');await pending;assert.equal(res.code,204);
  const stored=await storage.getItem('user:bob');if(name==='disable')assert.equal(stored.enabled,false);if(name==='delete')assert.equal(stored,undefined);if(name==='change-password')assert.equal(stored.password,ctx.getPasswordHash('new-pass','new-salt'));
 } else if(mode==='after-ack'){
  await route('users-private.js','logout')(request,response());assert.equal(control.state,'failed');assert.equal(run.accepts(receipt),false);
  const replay={method:'GET',path:'/',session:cookieCopy};const res=response();let next=false;await ctx.setUserDataMiddleware(replay,res,()=>next=true);assert.equal(next,false);assert.equal(res.code,403);assert.throws(()=>new CandidatePageFence().renderDocument(replay,'<head></head>'));assert.equal(host.current(binding),false);
 } else {run.cancel();assert.equal(run.accepts(receipt),false);}
 console.log('PASS',mode);
} catch(e) {if(e!==done)throw e;} finally {storage.stopWriteQueueInterval?.();storage.stopExpiredKeysInterval?.();fs.rmSync(temp,{recursive:true,force:true});}
