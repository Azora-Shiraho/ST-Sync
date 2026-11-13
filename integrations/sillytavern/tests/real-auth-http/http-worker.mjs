import {prepareFixture,copyVerifiedPersist,installRequireBoundary} from './verify-fixture.mjs';
const dependencyRoot=prepareFixture();
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import vm from 'node:vm';
import {spawnSync} from 'node:child_process';
import {createRequire} from 'node:module';
import {pathToFileURL} from 'node:url';
if(!process.env.STSYNC_PATCHED_TREE)throw new Error('Set STSYNC_PATCHED_TREE to the verified offline candidate');
const root=pathToFileURL(path.resolve(process.env.STSYNC_PATCHED_TREE)+'/');
const {pinnedAuthorization:host}=await import(new URL('src/stsync/pinned-authorization.mjs',root));
const {CandidatePageFence}=await import(new URL('src/stsync/page-fence.mjs',root));
const {createPinnedScopedCommandControl}=await import(new URL('src/stsync/pinned-scoped-command.mjs',root));
const mode=process.argv[2] || 'success';
const temp=fs.mkdtempSync(path.join(os.tmpdir(),'stsync-account-host-'));
const vendor=path.resolve(process.env.STSYNC_VENDOR || new URL('../authorization-host-20261108/tests/vendor/node-persist/',import.meta.url).pathname);
fs.mkdirSync(path.join(temp,'node_modules'));copyVerifiedPersist(vendor,path.join(temp,'node_modules/node-persist'));
const requireBoundary=await installRequireBoundary([dependencyRoot,path.join(temp,'node_modules/node-persist')]);
const require=createRequire(path.join(temp,'fixture.cjs'));const storage=require('node-persist');
const read=p=>fs.readFileSync(new URL(p,root),'utf8');
const users=read('src/users.js');
function fn(name){const start=users.search(new RegExp('export (?:async )?function '+name+'\\('));assert.ok(start>=0);const tail=users.slice(start);return tail.slice(0,tail.search(/^}/m)+1).replace('export ','').replaceAll('import.meta.url',JSON.stringify(import.meta.url));}
const color=new Proxy({}, {get:()=>x=>x});
const ctx={storage,crypto,path,console:{log(){},warn(){},error(...args){console.error(...args)},info(){}},color,KEY_PREFIX:'user:',ENABLE_ACCOUNTS:mode!=='unsupported',AUTHELIA_AUTH:false,AUTHENTIK_AUTH:false,PER_USER_BASIC_AUTH:false,
 getConfigValue:()=>false,pinnedAuthorization:host,stsyncAuthorizationRequire:()=>require,toKey:x=>'user:'+x,toAvatarKey:x=>'avatar:'+x,getUserDirectories:()=>({root:temp}),getIpAddress:()=> 'fixture',PREFER_REAL_IP_HEADER:false,
 loginLimiter:{async consume(){},async delete(){}},RateLimiterRes:class {},resetLimiter:{async get(){return null},async consume(){},async delete(){}},getPasswordSalt:()=> 'new-salt',requireAdminMiddleware(){},slugify:x=>x,
 DEFAULT_USER:{handle:'default',password:'',salt:'',enabled:true},MFA_CACHE:new Map(),RESET_CACHE:new Map(),fsPromises:fs.promises,ensurePublicDirectoriesExist:async()=>{},checkForNewContent:async()=>{},retryAfter:r=>r};
vm.createContext(ctx);for(const name of ['getPasswordHash','getAccountVersion','getAllUserHandles','initUserStorage','setUserDataMiddleware','requireLoginMiddleware'])vm.runInContext(fn(name),ctx);
const account={handle:'alice',enabled:true,admin:true,created:1,password:ctx.getPasswordHash('pw','salt'),salt:'salt',name:'Alice'};
const other={...account,handle:'bob',admin:false};
function response(){return {code:200,value:null,status(n){this.code=n;return this},json(x){this.value=x;return this},sendStatus(n){this.code=n;return this},end(){return this},set(){return this}}}
function route(file,name){const text=read('src/endpoints/'+file);const start=text.indexOf("router.post('/"+name+"'");assert.ok(start>=0);const end=text.indexOf('\n});',start)+4;const c={...ctx,router:{post(_path,...handlers){c.handler=handlers.at(-1)}}};vm.createContext(c);vm.runInContext(text.slice(start,end),c);return c.handler;}
import http from 'node:http';
const {default:cookieSession}=await import(pathToFileURL(path.join(dependencyRoot,'node_modules/cookie-session/index.js')));
const {csrfSync}=await import(pathToFileURL(path.join(dependencyRoot,'node_modules/csrf-sync/src/index.mjs')));
const fixtureSecret=crypto.randomBytes(32).toString('hex');
const layers=[];
// Minimal routing adapter, explicitly NOT Express. Requests and responses are real Node HTTP.
const app={use(fn){layers.push({fn});},get(url,fn){layers.push({method:'GET',url,fn});}};
const main=read('src/server-main.js');
const slice=main.slice(main.indexOf('app.use(cookieSession({'),main.indexOf('} else {',main.indexOf('// CSRF Protection //')));
vm.runInNewContext(slice+'}',{app,cookieSession,csrfSync,setUserDataMiddleware:ctx.setUserDataMiddleware,getCookieSessionName:()=> 'fixture-session',getSessionCookieAge:()=>300000,getCookieSecret:()=>fixtureSecret,globalThis:{DATA_ROOT:temp},cliArgs:{disableCsrf:false,enableCorsProxy:false},color,console});
const page=new CandidatePageFence();
const loginRoute=route('users-public.js','login'),logoutRoute=route('users-private.js','logout');
let lastBinding,writeCount=0,releaseDrain;
const serverDrain={async stopAndDrain(){page.closeAdmission();if(['during-drain','polling-budget'].includes(mode))await new Promise(r=>releaseDrain=r);return {schema:1,kind:'scoped-server-drain-result',productionEligible:false,fullApplicationConsistency:false,scopes:['settings','chats','stats','characters','groups','worldInfo','uploads','heartbeat','accessLog'].map(participant=>({participant,scope:'fixture-server-scope'}))};}};
let control;
app.get('/',(req,res)=>{try{const html=page.renderDocument(req,'<head></head>',{controlTransport:true});lastBinding=page.controlDocument(html.match(/stsync-page-ticket" content="([^"]+)/)[1],req.user.profile.handle,req.session.stsyncDocumentSession);res.end(html);}catch{res.status(503).end();}});
app.use((req,res,next)=>req.method==='POST'&&req.path==='/api/users/login'?(req.path='/login',loginRoute(req,res)):next());
app.use(ctx.requireLoginMiddleware);
app.use((req,res,next)=>{if(req.path.startsWith('/api/stsync-scoped-command/')){req.path=req.path.slice('/api/stsync-scoped-command'.length);return control.handle(req,res);}return next();});
const start=main.indexOf("if (stsyncCommand) app.use('/api/users'");const end=main.indexOf('\n});',start)+4;
vm.runInNewContext(main.slice(start,end),{stsyncCommand:{},app:{use(prefix,fn){app.use((req,res,next)=>{if(!req.path.startsWith(prefix+'/'))return next();const full=req.path;req.path=req.path.slice(prefix.length);return fn(req,res,()=>{req.path=full;return next();});});}},pinnedAuthorization:host,stsyncUsersPrivateRouter:logoutRoute});
app.use((req,res,next)=>page.middleware(req,res,next));
// Actual fixed ping writer handler; no claimed settings/atomic-file implementation.
const pingStart=main.indexOf("app.post('/api/ping'");const pingEnd=main.indexOf('\n});',pingStart)+4;
vm.runInNewContext(main.slice(pingStart,pingEnd),{app:{post(url,fn){app.use((req,res,next)=>{if(req.path!==url)return next();writeCount++;return fn(req,res);});}},Date});
app.use((req,res)=>res.sendStatus(404));
const srv=http.createServer(async(req,res)=>{
 req.path=new URL(req.url,'http://localhost').pathname;req.query=Object.fromEntries(new URL(req.url,'http://localhost').searchParams);
 res.status=n=>(res.statusCode=n,res);res.json=x=>{res.setHeader('content-type','application/json');res.end(JSON.stringify(x));return res;};res.send=x=>typeof x==='object'?res.json(x):(res.end(String(x)),res);res.sendStatus=n=>res.status(n).end();res.set=(k,v)=>(res.setHeader(k,v),res);
 let body='';for await(const chunk of req)body+=chunk;req.body=body?JSON.parse(body):{};
 let i=0;const next=err=>{if(err){res.status(err.status||500).json({error:err.code||'error'});return;}const layer=layers[i++];if(!layer)return res.sendStatus(404);if(layer.url&&(layer.url!==req.path||layer.method!==req.method))return next();try{const promise=layer.fn(req,res,next);if(promise?.catch)promise.catch(next);}catch(e){next(e);}};next();
});
const jar=new Map();let port;
async function call(url,{method='GET',body,csrf,ticket,cookie,save=true}={}){
 const headers={origin:`http://127.0.0.1:${port}`,'sec-fetch-site':'same-origin','content-type':'application/json'};
 const cookies=cookie??[...jar].map(([k,v])=>k+'='+v).join('; ');if(cookies)headers.cookie=cookies;if(csrf)headers['x-csrf-token']=csrf;if(ticket)headers['x-stsync-page']=ticket;
 return await new Promise((resolve,reject)=>{const r=http.request({host:'127.0.0.1',port,path:url,method,headers},res=>{let data='';res.on('data',x=>data+=x);res.on('end',()=>{if(save)for(const row of res.headers['set-cookie']||[]){const pair=row.split(';')[0],at=pair.indexOf('=');jar.set(pair.slice(0,at),pair.slice(at+1));}let value;try{value=JSON.parse(data)}catch{}resolve({code:res.statusCode,data,value,headers:res.headers});});});r.on('error',reject);r.end(body?JSON.stringify(body):undefined);});
}
try{
 await storage.init({dir:path.join(temp,'_storage'),ttl:false,expiredInterval:0,writeQueue:false});await storage.setItem('user:alice',account);storage.stopWriteQueueInterval();await ctx.initUserStorage(temp);
 await new Promise(r=>srv.listen(0,'127.0.0.1',r));port=srv.address().port;
 control=createPinnedScopedCommandControl({pageFence:page,server:serverDrain,origin:`http://127.0.0.1:${port}`,csrfEnabled:true});
 assert.equal((await call('/api/ping',{method:'POST'})).code,403);
 const csrf=(await call('/csrf-token')).value.token;assert.match(csrf,/^[a-f0-9]{64}$/);assert.equal(jar.size,2);
 // A valid CSRF token alone does not authenticate an anonymous signed session.
 assert.equal((await call('/api/ping',{method:'POST',csrf})).code,403);assert.equal(writeCount,0);
 assert.equal((await call('/api/users/login',{method:'POST',body:{handle:'alice',password:'pw'}})).code,403);
 assert.equal((await call('/api/users/login',{method:'POST',csrf:'wrong',body:{handle:'alice',password:'pw'}})).code,403);
 assert.equal((await call('/api/users/login',{method:'POST',csrf,body:{handle:'alice',password:'bad'}})).code,403);
 assert.equal((await call('/api/users/login',{method:'POST',csrf,body:{handle:'alice',password:'pw'}})).code,200);
 const document=await call('/');assert.equal(document.code,200,document.data);const ticket=lastBinding.document;
 const replay=[...jar].map(([k,v])=>k+'='+v).join('; ');
 assert.equal((await call('/api/ping?extend=1',{method:'POST',csrf})).code,409);
 assert.equal((await call('/api/ping?extend=1',{method:'POST',csrf,ticket})).code,204);assert.equal(writeCount,1);
 const signed=jar.get('fixture-session');const decoded=JSON.parse(Buffer.from(signed,'base64').toString());assert.equal(typeof decoded.touch,'number');assert.equal(decoded.handle,'alice');
 const tampered=Buffer.from(JSON.stringify({...decoded,handle:'mallory'})).toString('base64');
 assert.equal((await call('/api/ping',{method:'POST',csrf,ticket,cookie:[...jar].map(([k,v])=>k+'='+(k==='fixture-session'?tampered:v)).join('; '),save:false})).code,403);assert.equal(writeCount,1);
 assert.equal((await call('/api/ping',{method:'POST',csrf,ticket,cookie:'fixture-session='+signed,save:false})).code,403);assert.equal(writeCount,1);
 if(mode==='logout-open'){
  assert.equal((await call('/api/users/logout',{method:'POST',csrf})).code,204);
  assert.equal(jar.get('fixture-session'),'');
  const rejected=await call('/api/ping',{method:'POST',csrf,ticket,cookie:replay,save:false});assert.ok([403,409].includes(rejected.code));assert.equal(writeCount,1);
 }else{
  // This case measures the authorization request budget, not 600-request throughput.
  // Keep production's maximum 30s bound; ordinary cases retain their 5s deadline.
  const run=control.begin({...lastBinding,job:'real-http',timeoutMs:mode==='polling-budget'?30000:5000});run.result.catch(()=>{});
  const poll=sequence=>call('/api/stsync-scoped-command/poll',{method:'POST',csrf,ticket,body:{bootId:lastBinding.bootId,document:ticket,sequence}});
  const ack=c=>call('/api/stsync-scoped-command/ack',{method:'POST',csrf,ticket,body:{bootId:c.bootId,document:c.document,job:c.job,round:c.round,nonce:c.nonce,sequence:c.sequence,claim:'success'}});
  assert.equal((await call('/api/stsync-scoped-command/poll',{method:'POST',csrf:'wrong',ticket,body:{bootId:lastBinding.bootId,document:ticket,sequence:0}})).code,403);
  const first=await poll(0);assert.equal(first.code,200,first.data);assert.equal((await ack(first.value)).code,200);await new Promise(r=>setImmediate(r));
  assert.equal((await call('/api/ping',{method:'POST',csrf,ticket})).code,423);assert.equal(writeCount,1);
  if(mode==='polling-budget'){for(let i=0;i<600;i++)assert.equal((await poll(2)).code,204);assert.equal(host.state,'ready');releaseDrain();await new Promise(r=>setImmediate(r));}
  if(mode==='account-intent'){
   assert.equal((await call('/api/users/change-password',{method:'POST',csrf,ticket,body:{}})).code,423);await assert.rejects(run.result);assert.equal(host.state,'terminal');
  }else if(mode==='during-drain'){
   assert.equal((await call('/api/users/logout',{method:'POST',csrf})).code,204);await assert.rejects(run.result);releaseDrain();
  }else{
   const second=await poll(2);assert.equal(second.value.command,'recheck-scoped');await ack(second.value);const receipt=await run.result;assert.equal(run.accepts(receipt),true);assert.equal(receipt.exportReady,false);
   assert.equal((await call('/api/users/logout',{method:'POST',csrf:'wrong'})).code,403);assert.equal(run.accepts(receipt),true);
   assert.equal((await call('/api/users/logout',{method:'POST',csrf})).code,204);assert.equal(run.accepts(receipt),false);
  }
  assert.equal((await call('/api/ping',{method:'POST',csrf,ticket,cookie:replay,save:false})).code,423);assert.equal(writeCount,1);
 }
 assert.ok(requireBoundary.loaded.size>=15);
 console.log('PASS real-http',mode,'bounded CJS modules',requireBoundary.loaded.size);
}finally{requireBoundary.restore();srv.closeAllConnections();await new Promise(r=>srv.close(r));storage.stopWriteQueueInterval();host.terminate();fs.rmSync(temp,{recursive:true,force:true});fs.rmSync(dependencyRoot,{recursive:true,force:true});}
