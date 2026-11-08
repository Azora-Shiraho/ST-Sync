import test from 'node:test';
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import vm from 'node:vm';
import { pathToFileURL } from 'node:url';
const candidate = process.env.STSYNC_PATCHED_TREE;
if (!candidate) throw new Error('Missing patched fixture');
const base = pathToFileURL(`${candidate}/`);
const {createGenerationOwnership,requireSupportedNormalGeneration} = await import(new URL('public/scripts/stsync-generation-ownership.js', base));
const main=await readFile(new URL('public/script.js',base),'utf8');
const read=p=>readFile(new URL(p,base),'utf8');
const stats=await read('public/scripts/stats.js'), tokens=await read('public/scripts/tokenizers.js');
function extract(s,a,b='\n/**'){const i=s.indexOf(a);assert(i>=0,a);const j=s.indexOf(b,i);assert(j>i,b);return s.slice(i,j).replace(/^export /gm,'');}
function ctx(extra={}){const c=vm.createContext({console,getRequestHeaders:()=>({}),...extra});
    // Explicit ordinary-mode storage driver bindings for extracted save functions.
    // These retain the driver's Promise/rejection; storage ownership is tested separately.
    c.tokenCacheWriter={setItem:(...args)=>c.objectStore.setItem(...args)};c.tokenCacheLifecycle={closed:false};
    c.promptWriter={setItem:(...args)=>c.promptStorage.setItem(...args)};c.itemizedPromptsLifecycle={closed:false};
    return c;
}
const defer=()=>{let resolve;const promise=new Promise(r=>resolve=r);return {promise,resolve};};
const turn=()=>new Promise(r=>setImmediate(r));
test('private owners: no forgery, cross-authority use or reuse; stop denies roots but accepts already-owned children',async()=>{
 const a=createGenerationOwnership(), b=createGenerationOwnership();const ready=defer(), wait=defer();let retained;
 const run=a.controller.run(async owner=>{retained=owner;ready.resolve();await wait.promise;await a.access.child(owner,async()=>42);});
 await ready.promise;a.controller.stop();assert.throws(()=>a.access.assert({}),/invalid/);assert.throws(()=>b.access.assert(retained),/invalid/);
 await assert.rejects(a.controller.run(()=>1),/closed/);wait.resolve();await run;await a.controller.drain();assert.throws(()=>a.access.assert(retained),/invalid/);
});
test('unawaited registered child keeps drain pending and child rejection is sticky',async()=>{
 const a=createGenerationOwnership();const wait=defer();let done=false;
 const root=a.controller.run(owner=>{a.access.child(owner,async()=>{await wait.promise;throw Error('child failure');});});
 a.controller.stop();const drain=a.controller.drain().then(()=>{done=true;});await turn();assert.equal(done,false);wait.resolve();await assert.rejects(root,/child failure/);await assert.rejects(drain,/child failure/);await assert.rejects(a.controller.drain(),/child failure/);
});
test('actual strict statistics wrapper waits actual getStats/statMesProcess/updateStats and rejects HTTP failure',async()=>{
 for(const status of [200,500]){
 const a=createGenerationOwnership(),wait=defer();let done=false,updates=0;
 const c=ctx({generationOwnership:a.access,characters:[{avatar:'avatar'}],this_chid:0,fetch:async url=>url.endsWith('/get')?{ok:true,json:async()=>({avatar:{total_gen_time:0,user_msg_count:0,user_word_count:0,non_user_msg_count:0,non_user_word_count:0,date_first_chat:1}})}:(updates++,await wait.promise,{status})});
 vm.runInContext([extract(stats,'async function getStats('),extract(stats,'function calculateGenTime('),extract(stats,'async function updateStats('),extract(stats,'function countWords('),extract(stats,'async function statMesProcess(','\nexport function initStats'),'var charStats={};',extract(main,'export async function saveGenerationStatisticsForSync(','\nexport function ensureSwipes')].join('\n'),c);
 const run=a.controller.run(owner=>c.saveGenerationStatisticsForSync(owner,{mes:'hello',is_user:true},'user','')).then(()=>{done=true;});
 await turn();assert.equal(updates,1);assert.equal(done,false);wait.resolve();if(status===200)await run;else await assert.rejects(run,/Statistics update rejected/);
 }
});
test('actual strict token-cache wrapper waits real storage Promise and propagates failure',async()=>{
 const a=createGenerationOwnership(),wait=defer();let done=false;
 const c=ctx({generationOwnership:a.access,tokenCache:{},objectStore:{setItem:()=>wait.promise}});
 vm.runInContext(extract(tokens,'export async function saveTokenCache(','\nasync function resetTokenCache')+'\n'+extract(main,'export async function saveGenerationTokenCacheForSync(','\n// Fixed offline application binding.'),c);
 const run=a.controller.run(owner=>c.saveGenerationTokenCacheForSync(owner)).then(()=>{done=true;});await turn();assert.equal(done,false);wait.resolve();await run;
 c.objectStore.setItem=async()=>{throw Error('disk');};await assert.rejects(a.controller.run(owner=>c.saveGenerationTokenCacheForSync(owner)),/disk/);
});
test('ordinary page cannot admit a strict normal generation or mint a capability',async()=>{
 const c=ctx({requireSupportedNormalGeneration});vm.runInContext(extract(main,'export async function generateNormalForSync(','\nexport async function Generate'),c);
 await assert.rejects(c.generateNormalForSync(),/offline-startup-phase:ordinary:expected:ready/);
});

for (const value of [undefined,null,false,0,'']) for (const level of [0,1,2]) test(`falsy failure ${String(value)} depth ${level} stays failed`,async()=>{
 const a=createGenerationOwnership();
 const action=(owner,depth)=>depth?a.access.child(owner,child=>action(child,depth-1)):Promise.reject(value);
 const run=a.controller.run(owner=>action(owner,level));
 const rejected=await run.then(()=>({bad:true}),reason=>({reason}));assert.equal(rejected.bad,undefined);assert.equal(rejected.reason,value);
 a.controller.stop();const drained=await a.controller.drain().then(()=>({bad:true}),reason=>({reason}));assert.equal(drained.bad,undefined);assert.equal(drained.reason,value);
});
test('bounded drain invalidates live scopes and rejects reentrant sync drain',async()=>{
 const a=createGenerationOwnership();let owner;const wait=defer();const root=a.controller.run(o=>{owner=o;return wait.promise;});await turn();a.controller.stop();await assert.rejects(a.controller.drain({timeoutMs:10}),/timeout/);assert.throws(()=>a.access.assert(owner),/timeout/);wait.resolve();await assert.rejects(root,/timeout/);
 const b=createGenerationOwnership();await assert.rejects(b.controller.run(()=>{b.controller.stop();return b.controller.drain();}),/reentrant/);
 assert.throws(()=>createGenerationOwnership().controller.run(null),/factory/);
});
const {EventEmitter}=await import(new URL('public/lib/eventemitter.js',base));
const {requireOwnedReady,emitOwned}=await import(new URL('public/lib/st-sync-event-ownership.js',base));
function endContext(authority,bus,store){
 let display='flex';
 const c=ctx({generationOwnership:authority.access,requireOwnedReady,emitOwned,eventSource:bus,event_types:{GENERATION_ENDED:'ended'},chat:[{}],streamingProcessor:null,is_send_press:true,document:{body:{dataset:{generating:'true'}}},$(){return{css(arg){if(typeof arg==='object'){display=arg.display;return;}return display;}}},showSwipeButtons(){},setGenerationProgress(){},flushEphemeralStoppingStrings(){},flushWIInjections(){},tokenCache:{},objectStore:store});
 vm.runInContext([extract(main,'function hideStopButton(','\nclass StreamingProcessor'),extract(main,'export function activateSendButtons('),extract(main,'function unblockGeneration(','\nexport function getNextMessageId'),extract(tokens,'export async function saveTokenCache(','\nasync function resetTokenCache')].join('\n'),c);
 return c;
}
test('actual unblockGeneration -> activateSendButtons -> hideStopButton waits real audited event descendants and actual cache storage',async()=>{
 const a=createGenerationOwnership(),bus=new EventEmitter([],{audited:true}),wait=defer();let writes=0,done=false;
 const c=endContext(a,bus,{setItem:()=>{writes++;return wait.promise;}});
 bus.onOwned('ended',scope=>{scope.spawn(()=>c.saveTokenCache({strict:true}));},{id:'test-owned-cache-descendant'});bus.freezeOwnedRegistry();
 const run=a.controller.run(owner=>c.unblockGeneration('normal',owner)).then(()=>{done=true;});await turn();assert.equal(writes,1);assert.equal(done,false);assert.equal(c.is_send_press,false);assert.equal(c.document.body.dataset.generating,undefined);
 a.controller.stop();wait.resolve();await run;await a.controller.drain();await bus.drainOwnedEvents();
});
test('actual ended chain rejects storage descendant failure including falsy errors',async()=>{
 for(const reason of [Error('storage'),undefined,false,0]){
 const a=createGenerationOwnership(),bus=new EventEmitter([],{audited:true});const c=endContext(a,bus,{setItem:()=>Promise.reject(reason)});
 bus.onOwned('ended',scope=>{scope.spawn(()=>c.saveTokenCache({strict:true}));},{id:'test-cache-failure'});bus.freezeOwnedRegistry();
 const outcome=await a.controller.run(owner=>c.unblockGeneration('normal',owner)).then(()=>({bad:true}),error=>({error}));assert.equal(outcome.bad,undefined);assert.equal(outcome.error,reason);
 a.controller.stop();const drained=await a.controller.drain().then(()=>({bad:true}),error=>({error}));assert.equal(drained.bad,undefined);assert.equal(drained.error,reason);
 }
});
test('strict ended chain refuses ordinary eventSource before UI mutation; default branch remains synchronous',async()=>{
 const a=createGenerationOwnership(),bus=new EventEmitter();const c=endContext(a,bus,{setItem:async()=>{}});
 await assert.rejects(a.controller.run(owner=>c.unblockGeneration('normal',owner)),/not enabled/);assert.equal(c.is_send_press,true);assert.equal(c.document.body.dataset.generating,'true');
 const old=globalThis.localStorage;globalThis.localStorage={getItem:()=>null};try{assert.equal(c.unblockGeneration('normal'),undefined);await turn();assert.equal(c.is_send_press,false);}finally{globalThis.localStorage=old;}
});
test('root rejection closes admission immediately even while its child remains pending',async()=>{
 const a=createGenerationOwnership(),wait=defer();let leaked;const error=Error('root-first');
 const root=a.controller.run(owner=>{leaked=owner;a.access.child(owner,()=>wait.promise);throw error;});
 await turn();await assert.rejects(a.controller.run(()=>42),/admission-closed/);assert.throws(()=>a.access.assert(leaked),e=>e===error);
 wait.resolve();await assert.rejects(root,e=>e===error);await assert.rejects(a.controller.drain(),e=>e===error);
});
test('hidden stop button cannot hide unfrozen, closed, absent-roster or failed event source',async()=>{
 for(const phase of ['registering','closed','absent','failed']){
  const a=createGenerationOwnership(),bus=new EventEmitter([],{audited:true});
  if(phase!=='absent')bus.onOwned('ended',()=>{if(phase==='failed')throw Error('event-failed');},{id:'phase-test'});
  if(phase!=='registering')bus.freezeOwnedRegistry();
  if(phase==='closed')await bus.drainOwnedEvents();
  if(phase==='failed')await assert.rejects(bus.emit('ended'),/event-failed/);
  const c=endContext(a,bus,{setItem:async()=>{}});c.$().css({display:'none'});
  await assert.rejects(a.controller.run(owner=>c.unblockGeneration('normal',owner)));
  assert.equal(c.is_send_press,true);assert.equal(c.document.body.dataset.generating,'true');
 }
});
