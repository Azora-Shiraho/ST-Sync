import fs from 'node:fs';
import test from 'node:test';import assert from 'node:assert/strict';import {EventEmitter} from 'node:events';import path from 'node:path';import {pathToFileURL} from 'node:url';
const {createPinnedPrivateCommandHost}=await import(pathToFileURL(path.join(process.env.STSYNC_PATCHED_TREE,'src/stsync/pinned-scoped-command.mjs')));
function fixture({accepts=()=>true}={}){const channel=new EventEmitter();Object.assign(channel,{connected:true,channel:{},send(v,done){sent.push(v);done?.();return true;}});const sent=[],begins=[];let cancelled=0,stops=0,closed=0;let resolve,reject;const result=new Promise((a,b)=>{resolve=a;reject=b;});result.catch(()=>{});const receipt={};
 const pageFence={isCurrent(){return true;},isCurrentSession(){return true;},controlDocument(document,user,session){assert.equal(document,'D'.repeat(43));assert.equal(user,'alice');assert.equal(session,'session');return {document,user,session,bootId:'boot'};},closeAdmission(){closed++;}};
 const command={state:'open',begin(args){begins.push(args);return {result,accepts,cancel(){cancelled++;reject(Error('cancel'));}};}};
 const server={async stopAndDrain(){stops++;}};const host=createPinnedPrivateCommandHost({command,pageFence,server,channel,randomToken:()=> 'H'.repeat(43)});
 const register=()=>host.register({user:{profile:{handle:'alice'}},session:{stsyncDocumentSession:'session'}},'<head><meta name="stsync-page-ticket" content="'+ 'D'.repeat(43)+'">');
 return {host,channel,sent,begins,register,resolve:()=>resolve(receipt),get stops(){return stops;},get closed(){return closed;},get cancelled(){return cancelled;}};
}
const tick=()=>new Promise(r=>setImmediate(r));const begin={kind:'begin-scoped',page:'H'.repeat(43),job:'test',timeoutMs:1000};
test('inherited live IPC is mandatory',()=>{assert.throws(()=>createPinnedPrivateCommandHost({channel:{connected:false}}),/ipc-required/);});
test('only fixed offline HTML selects scheduler-capable command entry',()=>{const f=fixture();const html='<script src="scripts/stsync-input-fence-early.js"></script><script type="module" src="scripts/stsync-offline-entry.js"></script>';assert.match(f.host.template(html),/stsync-scoped-command-entry/);for(const bad of ['',html+html,html.replace('stsync-input-fence-early','unknown')])assert.throws(()=>f.host.template(bad));});
test('prepared fixed candidate HTML passes the same startup template gate',()=>{
 const html=fs.readFileSync(path.join(process.env.STSYNC_PATCHED_TREE,'public/index.html'),'utf8');
 const f=fixture();const result=f.host.template(html);
 assert.equal((result.match(/<script type="module"/g)||[]).length,1);
 assert.equal((result.match(/scripts\/stsync-scoped-command-entry.js/g)||[]).length,1);
 assert.ok(result.indexOf('scripts/stsync-input-fence-early.js')<result.indexOf('<script type="module"'));
 for(const bad of [html.replace('scripts/stsync-input-fence-early.js','scripts/unknown.js'),html+html,html.replace('scripts/stsync-offline-entry.js','script.js')])assert.throws(()=>f.host.template(bad),/private-command-html-required/);
});
test('private page handles omit session, document, nonce and receipts',()=>{const f=fixture();f.register();assert.deepEqual(Object.keys(f.sent[0]).sort(),['kind','page','productionEligible','user']);assert.equal(JSON.stringify(f.sent).includes('session'),false);});
test('unknown handles and extra fields cannot create a command; actual channel can begin only once',async()=>{const f=fixture();f.register();f.channel.emit('message',{...begin,page:'X'.repeat(43)});f.channel.emit('message',{...begin,document:'forged'});assert.equal(f.begins.length,0);f.channel.emit('message',begin);f.channel.emit('message',begin);assert.equal(f.begins.length,1);f.resolve();await tick();assert.equal(f.sent.at(-1).kind,'private-command-claimed');assert.equal(f.sent.at(-1).exportReady,false);});
test('disconnect cancels the actual round and closes admissions',async()=>{const f=fixture();f.register();f.channel.emit('message',begin);f.channel.connected=false;f.channel.emit('disconnect');await tick();assert.equal(f.cancelled,1);assert.equal(f.closed,1);assert.equal(f.stops,1);assert.throws(f.register);});
test('send backpressure fails closed even before a round exists',async()=>{const f=fixture();f.channel.send=()=>false;assert.throws(f.register,/disconnected/);await tick();assert.equal(f.closed,1);assert.equal(f.stops,1);});

test('resolved-but-revoked or throwing receipt checks explicitly fail and close',async()=>{for(const accepts of [()=>false,()=>{throw Error('revoked');}]){const f=fixture({accepts});f.register();f.channel.emit('message',begin);f.resolve();await tick();assert.equal(f.sent.at(-1).kind,'private-command-failed');assert.equal(f.closed,1);}});
test('private recheck is an explicit live observation, never persistent authority',async()=>{let live=true;const f=fixture({accepts:()=>live});f.register();f.channel.emit('message',begin);f.resolve();await tick();assert.equal(f.sent.at(-1).observation,'at-send-only');f.channel.emit('message',{kind:'recheck-scoped',job:'test'});assert.equal(f.sent.at(-1).current,true);live=false;f.channel.emit('message',{kind:'recheck-scoped',job:'test'});assert.equal(f.sent.at(-1).current,false);assert.equal(f.closed,1);});
test('deadline notifies parent and invalidates a completed observation',async()=>{const f=fixture();f.register();f.channel.emit('message',{...begin,timeoutMs:20});f.resolve();await tick();await new Promise(r=>setTimeout(r,35));assert.equal(f.sent.at(-1).kind,'private-command-invalidated');assert.equal(f.closed,1);});

test('actual startup refusal sets failure status despite stock server.js catch',async()=>{
 const fs=await import('node:fs'),vm=await import('node:vm');
 const source=fs.readFileSync(path.join(process.env.STSYNC_PATCHED_TREE,'src/server-main.js'),'utf8');
 const start=source.indexOf('const stsyncCommandEnabled ='),end=source.indexOf('if (stsyncCommandEnabled &&',start);
 assert.ok(start>=0&&end>start);
 const fakeProcess={env:{STSYNC_OFFLINE_PRIVATE_PARENT:'1',STSYNC_OFFLINE_SCOPED_COMMAND:'1'}};
 assert.throws(()=>vm.runInNewContext(source.slice(start,end),{process:fakeProcess}),/private-parent-ipc-required/);
 assert.equal(fakeProcess.exitCode,1);
});

test('correlated observations bind challenge and monotonically increasing sequence', async () => {
 const f=fixture();f.register();f.channel.emit('message',begin);f.resolve();await tick();
 f.channel.emit('message',{kind:'observe-scoped-v1',job:'test',challenge:'C'.repeat(43),sequence:1});
 assert.deepEqual(f.sent.at(-1),{kind:'private-command-observation-v1',job:'test',challenge:'C'.repeat(43),sequence:1,current:true,observation:'at-send-only',productionEligible:false,fullStateComplete:false,exportReady:false});
 f.channel.emit('message',{kind:'observe-scoped-v1',job:'test',challenge:'D'.repeat(43),sequence:2});
 assert.equal(f.sent.at(-1).sequence,2);f.channel.emit('disconnect');
});
test('replayed or foreign observation is terminal and cannot be repaired by another request', async () => {
 for(const bad of [{job:'other',sequence:1},{job:'test',sequence:2},{job:'test',sequence:0},{job:'test',sequence:1,challenge:'bad'}]){
  const f=fixture();f.register();f.channel.emit('message',begin);f.resolve();await tick();
  f.channel.emit('message',{kind:'observe-scoped-v1',job:'test',challenge:'C'.repeat(43),sequence:1,...bad});
  assert.equal(f.closed,1);const count=f.sent.length;
  f.channel.emit('message',{kind:'observe-scoped-v1',job:'test',challenge:'C'.repeat(43),sequence:1});
  assert.equal(f.sent.length,count);
 }
});
test('delayed timeout callback cannot publish a late resolved claim', async () => {
 const f=fixture();f.register();f.channel.emit('message',{...begin,timeoutMs:1});
 const end=performance.now()+20;while(performance.now()<end){}
 f.resolve();await tick();assert.equal(f.sent.some(m=>m.kind==='private-command-claimed'),false);
 assert.equal(f.closed,1);
});
test('late synchronous recheck fails even before timeout callback executes', async () => {
 const f=fixture();f.register();f.channel.emit('message',{...begin,timeoutMs:30});f.resolve();await tick();
 const end=performance.now()+40;while(performance.now()<end){}
 f.channel.emit('message',{kind:'recheck-scoped',job:'test'});
 assert.equal(f.sent.at(-1).current,false);assert.equal(f.closed,1);
});

test('current page lookup binds challenge and user before capture',()=>{const f=fixture();f.register();const challenge='C'.repeat(43);f.channel.emit('message',{kind:'request-current-page-v1',user:'alice',challenge});assert.deepEqual(f.sent.at(-1),{kind:'private-current-page-v1',user:'alice',page:'H'.repeat(43),challenge,productionEligible:false});f.channel.emit('message',{kind:'request-current-page-v1',user:'other',challenge});assert.equal(f.sent.at(-1).page,null);});
