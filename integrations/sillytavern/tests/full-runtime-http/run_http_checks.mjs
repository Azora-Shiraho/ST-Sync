// Invoked only by the explicit Python entry, with a one-use stdin capability.
// This is a controlled private-directory contract, not a same-UID security boundary.
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import net from 'node:net';
import http from 'node:http';
import {spawn} from 'node:child_process';
import {createRequire} from 'node:module';
const hash=data=>crypto.createHash('sha256').update(data).digest('hex');
const wait=ms=>new Promise(r=>setTimeout(r,ms));
class FixtureFailure extends Error {}
function check(condition,label){if(!condition)throw new FixtureFailure(label);}
export function markSuccess(report,isCancelled){
 check(!isCancelled(),'Run cancelled before success');
 report.success=true;
}
export async function finishAfterCleanup({cleanup,verify,isCancelled,report,priorError}){
 try{
  await cleanup();
  if(priorError)throw priorError;
  check(!isCancelled(),'Run cancelled during final cleanup');
  verify();
  markSuccess(report,isCancelled);
 }catch(error){report.success=false;throw error;}
}
async function main(){
let cancelled=false;const cancellation=new AbortController();
for(const signal of ['SIGINT','SIGTERM'])process.on(signal,()=>{cancelled=true;cancellation.abort();});
if(process.argv[2]!=='--execute'){
 console.log('Not executed. Use the explicit Python entry; no fixture was started.');
 process.exit(0);
}
check(process.argv.length===5,'Only prepared manifest and digest arguments are accepted');
check(process.platform==='linux' && process.version==='v24.22.1','Fixed Linux Node runtime required');
function checked(file,directory=false){
 check(path.isAbsolute(file) && path.normalize(file)===file,'Absolute canonical path required');
 for(let item=file;;item=path.dirname(item)){
  check(!fs.lstatSync(item).isSymbolicLink(),'Symlink path rejected');
  if(item===path.dirname(item))break;
 }
 const st=fs.statSync(file);
 check(directory?st.isDirectory():st.isFile()&&st.nlink===1,'Unexpected path type');
 return file;
}
const preparedPath=checked(process.argv[3]);
check(fs.statSync(preparedPath).size<16*1024*1024,'Prepared manifest exceeds budget');
const prepared=fs.readFileSync(preparedPath);
check(hash(prepared)===process.argv[4],'Prepared manifest digest mismatch');
const manifest=JSON.parse(prepared);
const run=path.dirname(preparedPath),root=run;
check(path.basename(preparedPath)==='prepared.json' && manifest.root===run,'Unexpected prepared root');
const rootStat=fs.statSync(checked(run,true));
check(rootStat.uid===process.getuid() && (rootStat.mode&0o777)===0o700,'Private owned root required');
check(hash(fs.readFileSync(checked(import.meta.filename)))===manifest.entryDigests.nodeHarness,'Harness changed after preparation');
check(manifest.schema===1 && manifest.scope==='fixed-full-server-loopback-http' && manifest.parentPid===process.ppid,'Prepared parent contract mismatch');
const capability=fs.readFileSync(0);
check(capability.length===32 && hash(capability)===manifest.launchTokenSha256,'Missing one-use parent launch capability');
capability.fill(0);
check(manifest.sourceCommit==='06bde939fb1e9c4c8d8641d810f0a916b5bce127' && manifest.gitRootTree==='9218207b1e3bfe78224afe10e71ece3b8e79f572','Fixed source mismatch');
check(manifest.baselineSha256==='91ab40e83993362f18a90651b72cee6f128f2518db2e86c841e088c3ce42a934','Fixed baseline mismatch');
check(manifest.nodeSha256==='61ab14cd750fc24d5db53490ec5fc40f756e4b6e136b78cf7004265471d9bd1d' && hash(fs.readFileSync(checked(process.execPath)))===manifest.nodeSha256,'Node binary mismatch');
for(const key of ['productionEnabled','sourceQualified','exportReady','instanceBootstrap'])check(manifest[key]===false,'Qualification must remain false');
check(manifest.dependencies.lockedPaths===829 && manifest.dependencies.uniqueArchives===754 && manifest.installedFiles.length===24245,'Fixed dependency counts required');
const result={schema:1,scope:'complete-fixed-server-real-loopback-http-no-browser',success:false,runs:[],browserExecuted:false,fullDomainDrainVerified:false,productionEnabled:false,sourceQualified:false,exportReady:false,instanceBootstrap:false};
function relative(name){
 check(typeof name==='string' && name.length>0 && !/[\\\x00-\x1f\x7f:?#%]/.test(name) && name.split('/').every(x=>x && x!=='.' && x!=='..'),'Unsafe prepared relative path');
 return name;
}
function verifyFiles(work,rows){
 const seen=new Set();
 for(const row of rows){
  const name=relative(row.path);check(!seen.has(name),'Repeated prepared file');seen.add(name);
  const data=fs.readFileSync(checked(path.join(work,name)));
  check(data.length===row.bytes && hash(data)===row.sha256,'Prepared file bytes changed');
 }
}
function environment(){
 return {PATH:path.dirname(process.execPath),HOME:path.join(run,'home'),TMPDIR:path.join(run,'tmp'),XDG_CACHE_HOME:path.join(run,'cache'),XDG_CONFIG_HOME:path.join(run,'config'),LANG:'C.UTF-8',LC_ALL:'C.UTF-8',TZ:'UTC'};
}
// The controller itself must have been started without inherited injection/proxy settings.
for(const key of Object.keys(process.env))check(Object.hasOwn(environment(),key),'Unexpected inherited environment setting');
async function choosePort(){const server=net.createServer();await new Promise((resolve,reject)=>{server.once('error',reject);server.listen(0,'127.0.0.1',resolve);});const port=server.address().port;await new Promise(r=>server.close(r));return port;}
async function portClosed(port){
 return await new Promise(resolve=>{
  const socket=net.createConnection({host:'127.0.0.1',port});socket.setTimeout(1000);
  socket.once('connect',()=>{socket.destroy();resolve(false);});
  socket.once('error',error=>resolve(error.code==='ECONNREFUSED'));
  socket.once('timeout',()=>{socket.destroy();resolve(false);});
 });
}
function ownsListener(child,port){
 if(child.exitCode!==null || child.signalCode!==null || !child.pid)return false;
 const sockets=new Set();
 try{
  for(const fd of fs.readdirSync(`/proc/${child.pid}/fd`)){
   try{const value=fs.readlinkSync(`/proc/${child.pid}/fd/${fd}`).match(/^socket:\[(\d+)\]$/);if(value)sockets.add(value[1]);}catch{}
  }
  const address='0100007F:'+port.toString(16).toUpperCase().padStart(4,'0');
  return fs.readFileSync(`/proc/${child.pid}/net/tcp`,'utf8').trim().split('\n').slice(1).some(line=>{const fields=line.trim().split(/\s+/);return fields[1]===address && fields[3]==='0A' && sockets.has(fields[9]);});
 }catch{return false;}
}
async function stop(child,port,report){
 // Never enumerate/kill listeners or arbitrary PIDs. Only this ChildProcess handle.
 if(child.exitCode===null && child.signalCode===null){
  child.kill('SIGTERM');
  // Allow the coordinator's 5-second deadline to report failure before forced cleanup.
  for(let n=0;n<200 && child.exitCode===null && child.signalCode===null;n++)await wait(50);
  if(child.exitCode===null && child.signalCode===null){child.kill('SIGKILL');for(let n=0;n<100 && child.exitCode===null && child.signalCode===null;n++)await wait(50);}
 }
 const closed=await portClosed(port);
 const outcome={pid:child.pid,exitCode:child.exitCode,signal:child.signalCode,port,portClosed:closed};
 report.processes.push(outcome);
 check(child.exitCode===0 && child.signalCode===null,'Owned process did not exit cleanly');
 if(['candidate','private-parent'].includes(report.variant)) { report.privateCoordinatorInvoked=true; report.shutdownScope='nine fixed server controllers; no browser or external-writer proof'; }
 check(closed,'Port still open or closure uncertain; no other process was killed');
}
async function test(variant){
 check(!cancelled,'Run cancelled before creating fixture');
 const scoped=['candidate','private-parent'].includes(variant);
 const sourceVariant=variant==='stock'?'stock':'candidate';
 const work=path.join(run,sourceVariant),dataRoot=path.join(run,variant+'-data'),configPath=path.join(run,variant+'-config.json');
 const report={variant,ready:false,cases:[],processes:[],success:false,privateCoordinatorInvoked:false};result.runs.push(report);
 verifyFiles(work,manifest.variants[sourceVariant]);verifyFiles(work,manifest.installedFiles);
 fs.mkdirSync(dataRoot,{mode:0o700});
 const require=createRequire(path.join(work,'package.json')),storage=require('node-persist');
 const handle='runtime-fixture';const password=crypto.randomBytes(24).toString('base64url'),salt=crypto.randomBytes(16).toString('base64');
 const store=storage.create({dir:path.join(dataRoot,'_storage'),ttl:false,expiredInterval:0,writeQueue:false});
 await store.init();await store.setItem('user:'+handle,{handle,name:'Isolated runtime fixture',created:Date.now(),password:crypto.scryptSync(password.normalize(),salt,64).toString('base64'),salt,enabled:true,admin:true});
 store.stopWriteQueueInterval();store.stopExpiredKeysInterval();
 fs.mkdirSync(path.join(dataRoot,handle),{mode:0o700});
 fs.copyFileSync(path.join(work,'default/content/settings.json'),path.join(dataRoot,handle,'settings.json'));
 const port=await choosePort(),origin='http://127.0.0.1:'+port;
 const config={dataRoot,listen:false,listenAddress:{ipv4:'127.0.0.1',ipv6:'[::1]'},protocol:{ipv4:true,ipv6:false},browserLaunch:{enabled:false},port,heartbeatInterval:1,enableUserAccounts:true,disableCsrfProtection:false,securityOverride:false,enableServerPlugins:false,enableServerPluginsAutoUpdate:false,enableDownloadableTokenizers:false,extensions:{enabled:false,autoUpdate:false,models:{autoDownload:false}},skipContentCheck:true,logging:{enableAccessLog:false},requestProxy:{enabled:false},enableCorsProxy:false};
 fs.writeFileSync(configPath,JSON.stringify(config,null,2)+'\n',{flag:'wx',mode:0o600});
 report.port=port;report.dataRoot=dataRoot;
 const serverEnv=environment();
 if(scoped)Object.assign(serverEnv,{STSYNC_OFFLINE_SCOPED_DRAIN:'1',STSYNC_OFFLINE_SCOPED_COMMAND:'1',STSYNC_OFFLINE_CONTROL_ORIGIN:origin});
 if(variant==='private-parent')serverEnv.STSYNC_OFFLINE_PRIVATE_PARENT='1';
 const parentMessages=[];
 let childError;
 function startServer(withIpc=true){
  // Raw application output is intentionally not persisted: it may include secrets.
  const child=spawn(process.execPath,['server.js','--configPath',configPath,'--dataRoot',dataRoot,'--port',String(port),'--listen','false','--listenAddressIPv4','127.0.0.1','--enableIPv4','true','--enableIPv6','false','--browserLaunchEnabled','false'],{cwd:work,env:serverEnv,stdio:variant==='private-parent'&&withIpc?['ignore','ignore','ignore','ipc']:'ignore'});
  child.on('message',value=>parentMessages.push(value));
  childError=undefined;child.on('error',()=>{childError=true;});return child;
 }
 if(variant==='private-parent') {
  const rejected=startServer(false);
  for(let i=0;i<200&&rejected.exitCode===null&&rejected.signalCode===null;i++)await wait(50);
  if(rejected.exitCode===null&&rejected.signalCode===null){rejected.kill('SIGKILL');await new Promise(resolve=>rejected.once('exit',resolve));throw new FixtureFailure('Private host without IPC failed to refuse startup');}
  check(rejected.exitCode===1&&await portClosed(port),'Missing private IPC must reject before listening');report.privateIpcRequiredVerified=true;
 }
 let child=startServer(),httpError;
 async function parentMessage(kind){for(let i=0;i<250;i++){const index=parentMessages.findIndex(x=>x.kind===kind);if(index>=0)return parentMessages.splice(index,1)[0];check(child.exitCode===null,'Private child exited');await wait(20);}throw new FixtureFailure('Private IPC response timeout: '+kind);}
 const parentSend=value=>new Promise((resolve,reject)=>child.send(value,error=>error?reject(error):resolve()));
 const cookies=new Map();let csrf,page;
 async function request(route,{method='GET',body,headers={},cookieOverride,updateCookies=true}={}){
  check(!cancelled,'Run cancelled');
  check(ownsListener(child,port),'Request target is not the owned loopback listener');
  const cookie=cookieOverride??[...cookies.values()].join('; ');
  const response=await fetch(origin+route,{method,headers:{...(cookie?{cookie}:{}),...(body!==undefined?{'content-type':'application/json'}:{}),...headers},body:body===undefined?undefined:JSON.stringify(body),redirect:'manual',signal:AbortSignal.any([cancellation.signal,AbortSignal.timeout(12000)])});
  if(updateCookies)for(const value of response.headers.getSetCookie()){const pair=value.split(';')[0];cookies.set(pair.split('=')[0],pair);}
  const text=await response.text();let json;try{json=JSON.parse(text);}catch{}
  return {status:response.status,text,json,headers:response.headers};
 }
 const post=(route,body={},extra={})=>request(route,{method:'POST',body,headers:{'x-csrf-token':csrf,...(page?{'x-stsync-page':page}:{}),...extra}});
 const record=(label,response,expected)=>{report.cases.push({label,status:response.status,expected});check(response.status===expected,label+': '+response.status+' != '+expected);};
 try{
  for(let i=0;i<120;i++){
   check(!cancelled,'Run cancelled during readiness');
   if(childError)throw Error('Owned process could not start');
   if(child.exitCode!==null||child.signalCode!==null)throw Error('Server exited before readiness: '+child.exitCode+'/'+child.signalCode);
   try{const r=await request('/csrf-token');if(r.status===200&&r.json?.token){csrf=r.json.token;report.ready=true;break;}}catch{}
   await wait(250);
  }
  check(report.ready,'Server did not become ready');
  record('anonymous private request with valid CSRF',await post('/api/ping'),403);
  record('login rejects missing CSRF',await request('/api/users/login',{method:'POST',body:{handle,password}}),403);
  record('password login',await post('/api/users/login',{handle,password}),200);
  record('authenticated write rejects missing CSRF',await request('/api/settings/save',{method:'POST',body:{should_not_write:true}}),403);
  if(scoped)record('private route rejects missing page ticket',await post('/api/ping'),409);
  const document=await request('/');record('authenticated full HTML document',document,200);
  check(document.text.includes('<title>SillyTavern</title>'),'Expected official HTML title');
  if(scoped){
   page=document.text.match(/<meta name="stsync-page-ticket" content="([A-Za-z0-9_-]{43})">/)?.[1];
   check(page,'Candidate page ticket missing');check(document.text.includes(variant==='private-parent'?'scripts/stsync-scoped-command-entry.js':'scripts/stsync-offline-entry.js'),'Offline startup HTML missing');
   check(document.headers.get('cache-control')?.includes('no-store'),'Page cache admission policy missing');report.pageTicketIssued=true;
  } else { check(!document.text.includes('<meta name="stsync-page-ticket"'),'Default mode unexpectedly enabled page fencing'); report.defaultModeWithoutScopedDrain=true; }
  record('authenticated ping',await post('/api/ping'),204);
  const lib=await request('/lib.js');record('real Webpack bundle served',lib,200);report.bundle={bytes:Buffer.byteLength(lib.text),sha256:hash(lib.text)};check(report.bundle.sha256===manifest.bundleSha256 && report.bundle.bytes===1947206 && !lib.headers.get('content-type')?.includes('text/html'),'Official compiled bundle mismatch');
  const bundleDirectory=path.join(dataRoot,'_webpack');const compiled=fs.readdirSync(bundleDirectory).map(name=>path.join(bundleDirectory,name,'output/lib.js')).filter(name=>fs.existsSync(name));check(compiled.some(name=>hash(fs.readFileSync(checked(name)))===report.bundle.sha256),'Served bundle has no matching generated file');
  const settings=await post('/api/settings/get');record('real settings route reads fixture',settings,200);check(typeof settings.json?.settings==='string','Settings shape mismatch');
  record('real characters route',await post('/api/characters/all'),200);
  record('real groups route',await post('/api/groups/all'),200);
  record('real stats route',await post('/api/stats/get'),200);
  const payload={...JSON.parse(settings.json.settings),stsync_isolated_fixture:variant+'-saved'};
  const saved=await post('/api/settings/save',payload);record('official settings writer saves and persists',saved,200);check(saved.json?.result==='ok','Save must explicitly succeed');
  const file=path.join(dataRoot,handle,'settings.json');check(JSON.parse(fs.readFileSync(file)).stsync_isolated_fixture===payload.stsync_isolated_fixture,'Settings not on disk');
  if(variant==='private-parent') {
   const boot=document.text.match(/<meta name="stsync-control-boot" content="([^"]+)">/)?.[1];check(boot,'Private boot identity missing');
   const identity={bootId:boot,document:page};
   const controlHeaders={origin,'sec-fetch-site':'same-origin'};
   record('HTTP cannot initiate a private round',await post('/api/stsync-scoped-command/begin',{...identity,job:'forged'},controlHeaders),409);
   const ready=await parentMessage('private-page-ready');
   check(Object.keys(ready).sort().join()==='kind,page,productionEligible,user'&&ready.user===handle&&ready.productionEligible===false,'Private registration leaked or changed shape');
   await parentSend({kind:'begin-scoped',page:'X'.repeat(43),job:'wrong-page',timeoutMs:5000});
   await parentMessage('private-command-rejected');
   record('forged page handle cannot queue a round',await post('/api/stsync-scoped-command/poll',{...identity,sequence:0},controlHeaders),409);
   await parentSend({kind:'begin-scoped',page:ready.page,job:'private-loop',timeoutMs:30000});
   await parentMessage('private-command-started');
   const first=await post('/api/stsync-scoped-command/poll',{...identity,sequence:0},controlHeaders);record('inherited private parent queues real command',first,200);
   check(first.json?.command==='freeze-drain-scoped','Private command missing');
   const ack=sequence=>({...identity,job:first.json.job,round:first.json.round,nonce:first.json.nonce,sequence,claim:'success'});
   // Deliberately synthetic browser claims: test real authentication/IPC/drain only.
   record('first synthetic browser claim starts actual nine-controller drain',await post('/api/stsync-scoped-command/ack',ack(1),controlHeaders),200);
   let recheck;
   for(let i=0;i<200;i++){recheck=await post('/api/stsync-scoped-command/poll',{...identity,sequence:2},controlHeaders);if(recheck.status!==204)break;await wait(20);}
   record('actual server drain permits second phase',recheck,200);check(recheck.json?.command==='recheck-scoped','Recheck missing');
   record('second synthetic claim remains non-production',await post('/api/stsync-scoped-command/ack',ack(3),controlHeaders),200);
   const claimed=await parentMessage('private-command-claimed');
   check(claimed.productionEligible===false&&claimed.fullStateComplete===false&&claimed.exportReady===false,'Private host upgraded an untrusted claim');
   check(claimed.observation==='at-send-only'&&Number.isSafeInteger(claimed.deadline),'Private observation lifetime missing');
   await parentSend({kind:'recheck-scoped',job:'private-loop'});check((await parentMessage('private-command-observation')).current===true,'Private live recheck failed');
   record('actual logout revokes completed private observation',await post('/api/users/logout'),204);
   await parentSend({kind:'recheck-scoped',job:'private-loop'});check((await parentMessage('private-command-observation')).current===false,'Revoked private claim remained current');
   report.privateRevocationObserved=true;
   report.privateParentRoundVerified=true;report.syntheticBrowserClaims=true;report.schedulerEntrySelected=true;
  } else if(variant==='candidate'){
   const before=hash(fs.readFileSync(file));record('invalid page ticket rejects before settings writer',await post('/api/settings/save',{forbidden:true},{'x-stsync-page':'A'.repeat(43)}),409);check(hash(fs.readFileSync(file))===before,'Rejected save changed disk');
   const oldCookie=[...cookies.values()].join('; ');record('real logout',await post('/api/users/logout'),204);
   const revoked=await request('/api/settings/save',{method:'POST',body:{forbidden:true},headers:{'x-csrf-token':csrf,'x-stsync-page':page},cookieOverride:oldCookie,updateCookies:false});record('replayed signed session loses candidate grant after logout',revoked,409);check(hash(fs.readFileSync(file))===before,'Revoked save changed disk');report.revokedPageCannotWrite=true;
   const freshCsrf=await request('/csrf-token');check(freshCsrf.status===200&&freshCsrf.json?.token,'Fresh CSRF after logout');csrf=freshCsrf.json.token;
   record('password login before restart',await post('/api/users/login',{handle,password}),200);
   const priorDocument=await request('/');record('fresh page before restart',priorDocument,200);
   page=priorDocument.text.match(/<meta name="stsync-page-ticket" content="([A-Za-z0-9_-]{43})">/)?.[1];check(page,'Fresh page ticket missing');
   record('fresh page works before restart',await post('/api/ping'),204);
   const staleCookie=[...cookies.values()].join('; '),staleCsrf=csrf,stalePage=page;
   await stop(child,port,report);child=startServer();let restarted=false;
   for(let n=0;n<120;n++){
    check(!cancelled,'Run cancelled during readiness');
   if(childError)throw Error('Owned process could not start');if(child.exitCode!==null||child.signalCode!==null)throw Error('Restart exited early');
    try{const r=await request('/csrf-token');if(r.status===200&&r.json?.token){csrf=r.json.token;restarted=true;break;}}catch{}
    await wait(250);
   }
   check(restarted,'Restart did not become ready');
   const stale=await request('/api/settings/save',{method:'POST',body:{forbidden:true},headers:{'x-csrf-token':staleCsrf,'x-stsync-page':stalePage},cookieOverride:staleCookie,updateCookies:false});
   record('previous boot page cannot write',stale,409);check(hash(fs.readFileSync(file))===before,'Previous boot changed disk');
   record('password login after restart',await post('/api/users/login',{handle,password}),200);
   const newDocument=await request('/');record('new boot page admission',newDocument,200);page=newDocument.text.match(/<meta name="stsync-page-ticket" content="([A-Za-z0-9_-]{43})">/)?.[1];check(page&&page!==stalePage,'New boot must issue different ticket');
   record('new boot authenticated page works',await post('/api/ping'),204);
   const resumed={...payload,stsync_isolated_fixture:'candidate-resumed-save'};
   const resumedSave=await post('/api/settings/save',resumed);check(resumedSave.status===200 && resumedSave.json?.result==='ok','New boot settings save failed');
   check(JSON.parse(fs.readFileSync(file)).stsync_isolated_fixture===resumed.stsync_isolated_fixture,'New boot save not persisted');report.restartSettingsSaveVerified=true;
   // Keep an actual multipart temporary-file writer admitted across SIGTERM.
   const boundary='stsync-owned-slow-'+crypto.randomBytes(8).toString('hex');
   const payloadText=JSON.stringify({chat_metadata:{fixture:true}})+'\n'+JSON.stringify({mes:'shutdown-upload-'+ 'x'.repeat(32768)})+'\n';
   const uploadNames=()=>fs.existsSync(path.join(dataRoot,'_uploads'))?fs.readdirSync(path.join(dataRoot,'_uploads')):[];
   const beforeFiles=new Set(uploadNames());
   let uploadRequest;
   const uploaded=new Promise((resolve,reject)=>{
    uploadRequest=http.request(origin+'/api/chats/group/import',{method:'POST',headers:{cookie:[...cookies.values()].join('; '),'x-csrf-token':csrf,'x-stsync-page':page,'content-type':'multipart/form-data; boundary='+boundary}},response=>{
     const chunks=[];response.on('data',chunk=>chunks.push(chunk));response.on('end',()=>{try{resolve({status:response.statusCode,json:JSON.parse(Buffer.concat(chunks).toString())});}catch{reject(new FixtureFailure('Owned multipart response invalid'));}});response.on('error',reject);
    });uploadRequest.on('error',reject);
   });
   uploaded.catch(()=>{});
   uploadRequest.write('--'+boundary+'\r\nContent-Disposition: form-data; name="avatar"; filename="shutdown.jsonl"\r\nContent-Type: application/octet-stream\r\n\r\n'+payloadText);
   try {
    let staged=false;
    for(let i=0;i<100;i++) { check(!cancelled,'Run cancelled during staged upload');
     staged=uploadNames().some(name=>!beforeFiles.has(name)&&fs.statSync(path.join(dataRoot,'_uploads',name)).size>0);
     if(staged)break;await wait(20);
    }
    check(staged,'Real multipart temporary write did not begin');
    child.kill('SIGTERM'); await wait(100);
    check(child.exitCode===null&&child.signalCode===null,'Signal exited before owned multipart finished');
    uploadRequest.end('\r\n--'+boundary+'--\r\n');
    const completed=await Promise.race([uploaded,wait(8000).then(()=>{throw new FixtureFailure('Owned multipart completion timeout');})]);
    record('real multipart completes across SIGTERM',completed,200);
    check(typeof completed.json?.res==='string'&&!/[\\/]/.test(completed.json.res),'Unexpected imported name');
    check(fs.readFileSync(path.join(dataRoot,handle,'group chats',completed.json.res+'.jsonl'),'utf8')===payloadText,'Signal upload content not committed');
    for(let i=0;i<200&&child.exitCode===null&&child.signalCode===null;i++)await wait(25);
    check(child.exitCode===0&&child.signalCode===null,'Signal upload shutdown did not exit cleanly');
    check(uploadNames().every(name=>beforeFiles.has(name)),'Owned multipart temporary file leaked');
    report.realMultipartSignalDrainVerified=true;report.restartOldPageRejected=true;
   } finally { uploadRequest.destroy(); }

  }else record('real logout',await post('/api/users/logout'),204);
  report.httpAssertionsPassed=report.cases.length;
  check(report.cases.length===(variant==='candidate'?24:variant==='private-parent'?20:13),'HTTP scenario count drift');
 }catch(error){httpError=error;}
 await finishAfterCleanup({cleanup:()=>stop(child,port,report),priorError:httpError,
  verify:()=>{verifyFiles(work,manifest.variants[sourceVariant]);verifyFiles(work,manifest.installedFiles);report.runtimeBytesReverified=true;},
  isCancelled:()=>cancelled,report});
 console.log(variant+' full server: '+report.cases.length+' checks plus cleanup passed');
}
try{
 for(const variant of ['stock','candidate-default','candidate','private-parent'])await test(variant);
 markSuccess(result,()=>cancelled);
}catch(error){
 // Persist only a controlled diagnostic label, never HTTP bodies/headers or tokens.
 result.failureType=error.name;result.failureLabel=error instanceof FixtureFailure?error.message:(error.code||'unclassified runtime failure');result.success=false;console.error('Full HTTP fixture failed; raw service logs and credentials were not persisted.');process.exitCode=1;
}finally{
 fs.writeFileSync(path.join(run,'evidence/http-results.json'),JSON.stringify(result,null,2)+'\n',{flag:'wx',mode:0o600});
}

}
if(process.argv[1] && path.resolve(process.argv[1])===import.meta.filename)await main();
