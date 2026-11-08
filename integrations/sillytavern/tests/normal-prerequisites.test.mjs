import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import vm from 'node:vm';
import path from 'node:path';
const candidate = process.env.STSYNC_PATCHED_TREE;
const original = process.env.STSYNC_UPSTREAM_TREE;
if (!candidate || !original) throw new Error('Missing pinned candidate/source trees');
const read = (root, name) => readFile(path.join(root, name), 'utf8');
const main = await read(candidate, 'public/script.js');
const baseEmitter = await read(original, 'public/lib/eventemitter.js');
const emitter = await read(candidate, 'public/lib/eventemitter.js');
const stats = await read(candidate, 'public/scripts/stats.js');
const oldStats = await read(original, 'public/scripts/stats.js');
const tokens = await read(candidate, 'public/scripts/tokenizers.js');
const prompts = await read(candidate, 'public/scripts/itemized-prompts.js');
const extract=(s,a,b='\n/**')=>{const i=s.indexOf(a);assert(i>=0,a);const j=s.indexOf(b,i);assert(j>i,b);return s.slice(i,j).replace(/^export /gm,'');};
const deferred=()=>{let resolve;const promise=new Promise(r=>resolve=r);return{resolve,promise};};
const turn=()=>new Promise(r=>setImmediate(r));
function context(extra={}) {const c={ getCurrentChatId:()=> 'chat', console:{log(){},error(){},trace(){},debug(){}},localStorage:{getItem:()=>null}, ...extra};
    // Explicit ordinary-mode storage driver bindings for extracted save functions.
    // These retain the driver's Promise/rejection; storage ownership is tested separately.
    c.tokenCacheWriter={setItem:(...args)=>c.objectStore.setItem(...args)};c.tokenCacheLifecycle={closed:false};
    c.promptWriter={setItem:(...args)=>c.promptStorage.setItem(...args)};c.itemizedPromptsLifecycle={closed:false};
vm.createContext(c);return c;}
async function loadEmitter(c, source = emitter) {
 const cache = new Map();
 const create = (name, contents) => {
  const module = new vm.SourceTextModule(contents, { context: c, identifier: name });
  cache.set(name, module);
  return module;
 };
 const root = path.resolve(candidate);
 const entry = path.join(root, 'public/lib/eventemitter.js');
 const module = create(entry, source);
 await module.link(async (specifier, referencing) => {
  const name = path.resolve(path.dirname(referencing.identifier), specifier);
  assert.ok(name.startsWith(root + path.sep));
  if (!cache.has(name)) create(name, await readFile(name, 'utf8'));
  return cache.get(name);
 });
 await module.evaluate();
 c.EventEmitter = module.namespace.EventEmitter;
 const ownership = cache.get(path.join(root, 'public/lib/st-sync-event-ownership.js'));
 if (ownership) { c.isAudited = ownership.namespace.isAudited; c.emitOwned = ownership.namespace.emitOwned; }
 const profile = cache.get(path.join(root, 'public/scripts/stsync-core-event-profile.js'));
 if (profile) { c.isCoreProfileEmitter = profile.namespace.isCoreProfileEmitter; c.requireCoreProfileReady = profile.namespace.requireCoreProfileReady; }
}
function statsCode(s) {return [extract(s,'async function getStats('),extract(s,'function calculateGenTime('),extract(s,'async function updateStats('),extract(s,'function countWords('),extract(s,'async function statMesProcess(', '\nexport function initStats'),'var charStats = {};'].join('\n');}
const data={avatar:{total_gen_time:0,user_msg_count:0,user_word_count:0,non_user_msg_count:0,non_user_word_count:0,date_first_chat:1}};
const args=[{mes:'hello',is_user:true},'user',[{avatar:'avatar'}],0,''];
test('actual upstream normal hideStopButton returns before GENERATION_ENDED listener completes',async()=>{
 const wait=deferred();let finished=false;let display='flex';const c=context({chat:[],event_types:{GENERATION_ENDED:'ended'},$(){return{css(arg){if(typeof arg==='object')display=arg.display;return display;}};}});
 await loadEmitter(c, baseEmitter);vm.runInContext('var eventSource = new EventEmitter();\n'+extract(main,'function hideStopButton(','\nclass StreamingProcessor'),c);
 c.eventSource.on('ended',async()=>{await wait.promise;finished=true;});c.hideStopButton();await turn();assert.equal(finished,false);wait.resolve();await turn();assert.equal(finished,true);
});
test('actual upstream emitter swallows failures; strict method rejects unknown identity before listeners and propagates known failures',async()=>{
 const c=context();await loadEmitter(c);vm.runInContext('var bus=new EventEmitter();',c);let called=0;
 const fn=async()=>{called++;throw Error('failed listener');};c.bus.on('event',fn);
 await c.bus.emit('event');assert.equal(called,1);
 await assert.rejects(c.bus.emitStrict('event',[]),/Unverified/);assert.equal(called,1);
 await assert.rejects(c.bus.emitStrict('event',[fn]),/failed listener/);assert.equal(called,2);
});
test('actual old statMesProcess finishes while update request is pending; strict descendant waits',async()=>{
 for(const [source,strict]of [[oldStats,false],[stats,true]]){
  const wait=deferred();let updateStarted=false,done=false;
  const c=context({getRequestHeaders:()=>({}),fetch:async url=>{if(url.endsWith('/get'))return{ok:true,json:async()=>structuredClone(data)};updateStarted=true;await wait.promise;return{status:200};}});
  vm.runInContext(statsCode(source),c);const run=c.statMesProcess(...args,{strict}).then(()=>{done=true;});await turn();assert.equal(updateStarted,true);assert.equal(done,!strict);wait.resolve();await run;
 }
});
test('strict actual stats propagates HTTP update failure and missing character; ordinary path keeps its legacy result',async()=>{
 const c=context({getRequestHeaders:()=>({}),fetch:async url=>url.endsWith('/get')?{ok:true,json:async()=>structuredClone(data)}:{status:500}});vm.runInContext(statsCode(stats),c);
 await assert.rejects(c.statMesProcess(...args,{strict:true}),/Statistics update rejected/);
 await assert.rejects(c.statMesProcess(args[0],'user',[],0,'',{strict:true}),/context missing/);
 await c.statMesProcess(...args);await turn();
});
test('strict actual token and prompt saves await storage; failures no longer resolve as success',async()=>{
 const wait=deferred();const c=context({tokenCache:{},objectStore:{setItem:()=>wait.promise},itemizedPrompts:[],promptStorage:{setItem:async()=>{throw Error('disk');}},event_types:{ITEMIZED_PROMPTS_SAVED:'saved'}});
 await loadEmitter(c);vm.runInContext('var eventSource=new EventEmitter();\n'+extract(tokens,'export async function saveTokenCache()'.replace('()','('),'\nasync function resetTokenCache')+'\n'+extract(prompts,'export async function saveItemizedPrompts('),c);
 let done=false;const run=c.saveTokenCache({strict:true}).then(()=>{done=true;});await turn();assert.equal(done,false);wait.resolve();await run;
 c.objectStore.setItem=async()=>{throw Error('cache');};await assert.rejects(c.saveTokenCache({strict:true}),/cache/);await c.saveTokenCache();
 await assert.rejects(c.saveItemizedPrompts('chat',{strict:true}),/disk/);await c.saveItemizedPrompts('chat');
 await assert.rejects(c.saveItemizedPrompts(null,{strict:true}),/context missing/);
});
test('actual prompt strict save waits real event emitter listener and rejects unverified listeners',async()=>{
 const wait=deferred();let done=false;const c=context({itemizedPrompts:[],promptStorage:{setItem:async()=>{}},event_types:{ITEMIZED_PROMPTS_SAVED:'saved'}});
 await loadEmitter(c);vm.runInContext('var eventSource=new EventEmitter();\n'+extract(prompts,'export async function saveItemizedPrompts('),c);
 const fn=()=>wait.promise;c.eventSource.on('saved',fn);await assert.rejects(c.saveItemizedPrompts('chat',{strict:true}),/Unverified/);
 const run=c.saveItemizedPrompts('chat',{strict:true,permittedListeners:[fn]}).then(()=>{done=true;});await turn();assert.equal(done,false);wait.resolve();await run;
});
test('known listener identity alone still cannot certify work detached by listener',async()=>{
 const wait=deferred();let changed=false;const c=context();await loadEmitter(c);vm.runInContext('var bus=new EventEmitter();',c);
 const fn=()=>{void wait.promise.then(()=>{changed=true;});};c.bus.on('event',fn);await c.bus.emitStrict('event',[fn]);assert.equal(changed,false);wait.resolve();await turn();assert.equal(changed,true);
});

test('actual once wrapper detaches its async listener even when that wrapper identity is permitted', async () => {
 const wait = deferred(); let finished = false; const c = context();
 await loadEmitter(c);vm.runInContext('var bus=new EventEmitter();', c);
 c.bus.once('event', async () => { await wait.promise; finished = true; });
 const wrapper = c.bus.events.event[0];
 await c.bus.emitStrict('event', [wrapper]);
 assert.equal(finished, false);
 assert.equal(c.bus.events.event.length, 0);
 wait.resolve(); await turn(); assert.equal(finished, true);
});
