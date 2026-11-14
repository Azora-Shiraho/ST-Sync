// Genuine normal Generate/persistence + shared emitter and real core callbacks.
// VM extraction and fixed-path ESM bridges are explicit import-graph boundaries;
// DOM, HTTP, model response, tokenizer and storage adapters remain test doubles.
// Startup sealing is real; browser startup and extension loader execution are NOT proved.
import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import { mkdtemp, mkdir, cp, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { randomUUID } from 'node:crypto';
import { strictSetup } from './helpers/normal-generation-fixture.mjs';
import { harness, prompt } from './helpers/core-render-fixture.mjs';
import { setup as reasoningSetup, deferred } from './helpers/reasoning-event-fixture.mjs';
const candidate=process.env.STSYNC_PATCHED_TREE;
if(!candidate)throw Error('STSYNC_PATCHED_TREE required');
const turn=()=>new Promise(r=>setImmediate(r));
const quiet={debug(){},trace(){},warn(){},error(){},log(){}};
globalThis.localStorage={getItem:()=>null};
async function fixture(t,options={}) {
 const h=strictSetup({generationBody:{choices:[{text:'<think>idea</think>answer'}]},...options}),c=h.c;
 const directory=await mkdtemp(join(tmpdir(),'stsync-generation-listeners-'));
 const key='stsyncJoint_'+randomUUID();
 const state=globalThis[key]={modules:{},app:c};
 t.after(async()=>{delete globalThis[key];await rm(directory,{recursive:true,force:true});});
 await writeFile(join(directory,'package.json'),'{"type":"module"}');
 for(const name of ['public/lib/eventemitter.js','public/lib/st-sync-event-ownership.js','public/scripts/events.js','public/scripts/stsync-core-event-bootstrap.js','public/scripts/stsync-core-event-profile.js','public/scripts/stsync-offline-startup.js','public/scripts/stsync-generation-ownership.js']) {
  await mkdir(join(directory,name,'..'),{recursive:true});await cp(join(candidate,name),join(directory,name));
 }
 const load=name=>import(pathToFileURL(join(directory,name)).href);
 const bootstrap=await load('public/scripts/stsync-core-event-bootstrap.js');bootstrap.selectOfflineGenerationStartup();
 const api=await load('public/scripts/events.js');
 const profile=await load('public/scripts/stsync-core-event-profile.js');
 const ownership=await load('public/lib/st-sync-event-ownership.js');
 Object.assign(c,{settingsReady:true,event_types:api.event_types,eventSource:api.eventSource,
  requireOwnedReady:ownership.requireOwnedReady,emitOwned:ownership.emitOwned,
  requireCoreProfileReady:profile.requireCoreProfileReady,isCoreProfileEmitter:profile.isCoreProfileEmitter,
  assertLiveCoreEventScope:profile.assertLiveCoreEventScope,freezeCoreGenerationContext:profile.freezeCoreGenerationContext});
 c.power_user.experimental_macro_engine = options.experimentalMacroEngine ?? false;
 c.power_user.reasoning={auto_parse:true,prefix:'<think>',suffix:'</think>'};
 const shared={};for(const name of ['settingsReady','main_api','streamingProcessor','this_chid','selected_group','chat','chat_metadata','getCurrentChatId'])Object.defineProperty(shared,name,{enumerable:true,get:()=>c[name],set:value=>{c[name]=value;}});
 const renderOptions={sourceRoot:candidate,event_types:api.event_types,eventSource:api.eventSource,
  registerCoreGenerationListener:api.registerCoreGenerationListener,isCoreGenerationProfileEnabled:api.isCoreGenerationProfileEnabled,
  globals:{console:quiet,power_user:c.power_user},appState:shared};
 const macros=harness(renderOptions);macros.load('macros.js');vm.runInContext('initMacros()',macros.c);
 const stateMacros=harness(renderOptions);stateMacros.load('macros/definitions/state-macros.js');vm.runInContext('registerStateMacros()',stateMacros.c);
 const manager=harness(renderOptions);prompt(manager);
 const reasoning=reasoningSetup({registerCoreGenerationListener:api.registerCoreGenerationListener,event_types:api.event_types,
  sharedAppState:{chat:c.chat,chat_metadata:c.chat_metadata,characters:c.characters,power_user:c.power_user,eventSource:api.eventSource,getCurrentChatId:()=>c.getCurrentChatId()}});
 // Live imported app state and the exact strict persistence function used by Generate.
 for(const name of ['main_api','this_chid','selected_group','chat','chat_metadata','characters','power_user','saveChatConditional','saveCoreEventChat'])
  Object.defineProperty(reasoning.c,name,{configurable:true,get:()=>c[name],set:value=>{c[name]=value;}});
 const logprobs=harness(renderOptions);logprobs.load('logprobs.js');vm.runInContext('initLogprobs()',logprobs.c);
 Object.assign(state.modules,{macros,stateMacros,reasoning,promptManager:manager,logprobs});
 for(const [path,name]of [['macros.js','macros'],['macros/definitions/state-macros.js','stateMacros'],['reasoning.js','reasoning'],['PromptManager.js','promptManager'],['logprobs.js','logprobs']]){
  await mkdir(join(directory,'public/scripts',path,'..'),{recursive:true});
  await writeFile(join(directory,'public/scripts',path),`export function getStsyncCoreGenerationBindings(){return globalThis[${JSON.stringify(key)}].modules[${JSON.stringify(name)}].getStsyncCoreGenerationBindings();}${name === 'macros' ? `export function getStsyncMacroEngineProfile(){return globalThis[${JSON.stringify(key)}].modules.macros.getStsyncMacroEngineProfile();}` : ''}`);
 }
 await writeFile(join(directory,'public/scripts/power-user.js'),`export const power_user=globalThis[${JSON.stringify(key)}].modules.macros.c.power_user;`);
 await writeFile(join(directory,'public/script.js'),`const state=globalThis[${JSON.stringify(key)}].app;
 export let main_api=state.main_api,settingsReady=state.settingsReady,this_chid=state.this_chid,streamingProcessor=state.streamingProcessor,chat=state.chat,chat_metadata=state.chat_metadata;
 export const getCurrentChatId=()=>state.getCurrentChatId();
 export function refreshState(){main_api=state.main_api;settingsReady=state.settingsReady;this_chid=state.this_chid;streamingProcessor=state.streamingProcessor;chat=state.chat;chat_metadata=state.chat_metadata;}`);
 await writeFile(join(directory,'public/scripts/group-chats.js'),'export let selected_group=null;');
 // Explicit extension-loader boundary, not a claim that the real loader was initialized.
 await writeFile(join(directory,'public/scripts/extensions.js'),'export function assertStsyncOptionalExtensionsExcluded() {}');
 const app=await load('public/script.js'),startup=await load('public/scripts/stsync-offline-startup.js');
 const receipt=await startup.completeOfflineGenerationStartup();
 const generation=await load('public/scripts/stsync-generation-ownership.js');
 Object.assign(c,{requireSupportedNormalGeneration:generation.requireSupportedNormalGeneration,runSupportedNormalGeneration:generation.runSupportedNormalGeneration,generationOwnership:generation.generationOwnership,authority:{controller:generation.normalGenerationLifecycle}});
 const tick=async()=>{await turn();await manager.tick();await logprobs.tick();await turn();};
 const settle=async promise=>{let done=false;const watched=promise.finally(()=>{done=true;});watched.catch(()=>{});for(let n=0;n<100&&!done;n++)await tick();assert(done,'joint operation did not settle');return watched;};
 return {...h,...api,profile,receipt,macros,stateMacros,reasoning,manager,logprobs,app,tick,settle};
}
test('real Generate uses startup seal, six core callbacks and strict persistence on one shared chat',async t=>{
 const f=await fixture(t);
 assert.equal(f.receipt.productionEligible,false);assert.equal(f.receipt.core.roster.length,19);
 assert.equal(f.receipt.core.roster.reduce((n,r)=>n+r.slots.length,0),10);
 const pending=new f.reasoning.c.PromptReasoning();pending.prefixIncomplete=true;pending.prefixReasoningFormatted='';
 f.c.compressRequest=async request=>{if(JSON.parse(request.body).chat?.at(-1)?.extra?.reasoning==='idea')pending.prefixReasoningFormatted='pending';return request;};
 assert.equal(String(await f.settle(f.run())),'<think>idea</think>answer');
 assert.equal(f.c.chat.length,2);assert.equal(f.c.chat[1].mes,'answer');assert.equal(f.c.chat[1].extra.reasoning,'idea');
 assert.equal(vm.runInContext("MacrosParser.get('lastGenerationType')",f.macros.c)(),'normal');
 assert.equal(f.stateMacros.macros.get('lastGenerationType')(),'normal');
 assert.equal(f.manager.counters.fired,1);assert.equal(f.logprobs.counters.uiVisibilityChecks,1);
 assert.equal(pending.prefixReasoningFormatted,'pending');assert.equal(f.reasoning.c.PromptReasoning.getLatestPrefix(),'');
 const saves=f.requests.filter(([url])=>url==='/api/chats/save');assert.equal(saves.length,4);
 assert.equal(JSON.parse(saves.at(-1)[1].body).chat[2].extra.reasoning,'idea');
 assert.equal(f.requests.filter(([url])=>url==='/api/stats/update').length,2);
 assert.equal(f.requests.filter(([url])=>url==='/api/backends/text-completions/generate').length,1);
 assert.deepEqual(f.stores.map(([name])=>name),['tokens','prompts']);
 f.c.$('#send_textarea').val('second round');
 assert.equal(String(await f.settle(f.run())),'<think>idea</think>answer');assert.equal(f.c.chat.length,4);assert.equal(f.requests.filter(([url])=>url==='/api/chats/save').length,8);
 f.c.authority.controller.stop();assert.equal((await f.c.authority.controller.drain()).productionEligible,false);
 assert.equal((await f.drainCoreGenerationEvents()).fullStateComplete,false);
});
for(const cache of ['tokens','prompts'])test(`real ${cache} persistence stays owned after real ended callback`,async t=>{
 const gate=deferred();let reached=false;
 const f=await fixture(t,{[cache==='tokens'?'tokenStore':'promptStore']:async()=>{reached=true;await gate.promise;}});
 const pending=new f.reasoning.c.PromptReasoning();pending.prefixIncomplete=true;pending.prefixReasoningFormatted='';
 f.c.compressRequest=async request=>{if(JSON.parse(request.body).chat?.at(-1)?.extra?.reasoning==='idea')pending.prefixReasoningFormatted='pending';return request;};
 let complete=false;const run=f.run().then(value=>{complete=true;return value;});
 for(let n=0;n<30&&!reached;n++)await f.tick();assert(reached);
 assert.equal(pending.prefixReasoningFormatted,'pending');assert.equal(f.reasoning.c.PromptReasoning.getLatestPrefix(),'');assert.equal(f.c.is_send_press,false);
 f.c.authority.controller.stop();let drained=false;const drain=f.c.authority.controller.drain().then(()=>{drained=true;});
 await f.tick();assert.equal(complete,false);assert.equal(drained,false);
 gate.resolve();await f.settle(run);await drain;await f.drainCoreGenerationEvents();
});
test('real reasoning compression child and real render timer children hold normal generation',async t=>{
 const f=await fixture(t),gate=deferred();let reached=false,complete=false;
 f.c.compressRequest=async request=>{const body=JSON.parse(request.body);if(body.chat?.at(-1)?.extra?.reasoning==='idea'&&!reached){reached=true;await gate.promise;}return request;};
 const run=f.run().then(value=>{complete=true;return value;});
 // Pinned startup registers PromptManager first: its owned timer must finish
 // before the actual reasoning callback can reach its asynchronous save child.
 for(let n=0;n<30&&!f.manager.counters.scheduled;n++)await turn();
 assert.equal(complete,false);assert.equal(reached,false);assert.equal(f.manager.counters.scheduled,1);assert.equal(f.manager.counters.fired,0);
 for(let n=0;n<30&&!reached;n++)await f.tick();assert(reached);
 assert.equal(complete,false);assert.equal(f.requests.filter(([url])=>url==='/api/chats/save').length,1);
 assert.equal(f.manager.counters.fired,1);gate.resolve();
 await f.settle(run);assert.equal(f.manager.counters.fired,1);assert.equal(f.logprobs.counters.uiVisibilityChecks,1);
});
for(const drift of ['composer','context'])test(`real joint normal chain refuses ${drift} drift during ping before persistence`,async t=>{
 const f=await fixture(t);
 f.c.pingServer=async()=>{if(drift==='composer')f.c.$().val('/unexpected');else{f.c.getCurrentChatId=()=> 'other';f.app.refreshState();}return true;};
 await assert.rejects(f.settle(f.run()),/changed|unsupported/);assert.equal(f.requests.length,0);assert.equal(f.stores.length,0);
 f.c.authority.controller.stop();await assert.rejects(f.c.authority.controller.drain());
});
test('real reasoning descendant rejects changed context before strict HTTP save',async t=>{
 const f=await fixture(t),gate=deferred();let reached=false;
 f.c.compressRequest=async request=>{if(JSON.parse(request.body).chat?.at(-1)?.extra?.reasoning==='idea'){reached=true;await gate.promise;}return request;};
 const run=f.run();run.catch(()=>{});for(let n=0;n<30&&!reached;n++)await f.tick();assert(reached);
 f.c.getCurrentChatId=()=> 'other';f.app.refreshState();gate.resolve();
 await assert.rejects(f.settle(run),/changed/);
 assert.equal(f.requests.filter(([url])=>url==='/api/chats/save').length,1);
 assert.equal(f.stores.length,0);f.c.authority.controller.stop();await assert.rejects(f.c.authority.controller.drain());await assert.rejects(f.drainCoreGenerationEvents());
});
test('real ended callback descendant failure is sticky and prevents cache success',async t=>{
 const f=await fixture(t);f.reasoning.c.PromptReasoning.clearLatest=()=>{throw Error('ended-cleanup-failed');};
 await assert.rejects(f.settle(f.run()),/ended-cleanup-failed/);assert.equal(f.stores.length,0);
 f.c.authority.controller.stop();await assert.rejects(f.c.authority.controller.drain(),/ended-cleanup-failed/);await assert.rejects(f.drainCoreGenerationEvents(),/ended-cleanup-failed/);
});
test('actual strict reasoning save rejection poisons generation and shared core completion',async t=>{
 const f=await fixture(t,{request:async(url,request)=>{if(url==='/api/chats/save'&&JSON.parse(request.body).chat?.at(-1)?.extra?.reasoning==='idea')throw Error('reasoning-save-failed');}});
 await assert.rejects(f.settle(f.run()),/chat-save-failed/);assert.equal(f.stores.length,0);
 f.c.authority.controller.stop();await assert.rejects(f.c.authority.controller.drain(),/chat-save-failed/);await assert.rejects(f.drainCoreGenerationEvents(),/chat-save-failed/);
});

test('actual editor roster owns PromptManager/logprobs timers and safe updated reasoning',async t=>{
 const f=await fixture(t);f.profile.freezeCoreGenerationContext();
 f.c.power_user.reasoning.auto_parse=false;f.c.chat.push({mes:'edit target',extra:{}});
 const slots=f.profile.requireCoreProfileReady(f.eventSource,[f.event_types.MESSAGE_EDITED,f.event_types.MESSAGE_UPDATED,f.event_types.MESSAGE_REASONING_EDITED]);
 assert.deepEqual(slots.map(x=>x.listeners.length),[2,1,0]);
 let done=false;const pending=f.eventSource.emit(f.event_types.MESSAGE_EDITED,0).then(()=>done=true);
 await turn();assert.equal(done,false);await f.settle(pending);
 assert.equal(f.manager.counters.fired,1);assert.equal(f.logprobs.counters.uiVisibilityChecks,1);
 await f.eventSource.emit(f.event_types.MESSAGE_UPDATED,0);
 await f.eventSource.emit(f.event_types.MESSAGE_REASONING_EDITED,0);
 assert.equal(f.requests.length,0);
});
test('unknown edit listener and raw reasoning listener are rejected',async t=>{
 for(const type of ['MESSAGE_EDITED','MESSAGE_UPDATED','MESSAGE_REASONING_EDITED']){
 const f=await fixture(t);assert.throws(()=>f.eventSource.on(f.event_types[type],()=>{}),/unclassified/);
 }
});
test('actual editor timer context drift and render error poison completion',async t=>{
 for(const mode of ['stale','throw']){
 const f=await fixture(t);f.profile.freezeCoreGenerationContext();
 if(mode==='throw')f.logprobs.c.$=()=>{throw Error('actual edit render failed');};
 const pending=f.eventSource.emit(f.event_types.MESSAGE_EDITED,0);pending.catch(()=>{});await turn();
 if(mode==='stale')f.c.getCurrentChatId=()=>'other';
 await assert.rejects(f.settle(pending),mode==='throw'?/actual edit render failed/:/context/);
 await assert.rejects(f.profile.drainCoreGenerationEvents(),/failed|context/);
 }
});
test('actual updated callback permits only no-mutation parser branches and preserves legacy autosave',async()=>{
 for(const message of [{mes:''},{mes:'...'},{mes:'plain answer'},{mes:'<think>x</think>body',extra:{reasoning:'existing'}}]){
 const h=reasoningSetup();h.c.chat=[message];h.c.document.querySelector=()=>({});
 h.callbacks.MESSAGE_UPDATED(h.scope,0);assert.equal(h.requests.length,0);assert.equal(h.debounce,0);assert.equal(h.updates,0);
 }
 const h=reasoningSetup();const before=JSON.stringify(h.c.chat);h.c.document.querySelector=()=>({});
 assert.throws(()=>h.callbacks.MESSAGE_UPDATED(h.scope,0),/parser-mutation-unsupported/);assert.equal(JSON.stringify(h.c.chat),before);assert.equal(h.debounce,0);
 h.scope.active=false;assert.throws(()=>h.callbacks.MESSAGE_UPDATED(h.scope,0),/expired/);
 const old=reasoningSetup({owned:false});old.c.document.querySelector=()=>({});old.callbacks.MESSAGE_UPDATED(0);
 assert.equal(old.debounce,1);assert.equal(old.updates,1);assert.equal(old.c.chat[0].mes,'answer');
});

test('actual event-save entry rejects forged scopes and completed authentic scope',async t=>{
 const f=await fixture(t);const save=f.c.saveCoreEventChat;let captured;
 f.c.saveCoreEventChat=(scope,options)=>{captured=scope;f.profile.assertLiveCoreEventScope(scope);return save(scope,options);};
 await assert.rejects(save({assert(){},assertContext(){}},{assertContext(){}}),/unowned-or-expired/);
 assert.equal(f.requests.length,0);
 await f.settle(f.run());assert.ok(captured);
 assert.throws(()=>f.profile.assertLiveCoreEventScope(captured),/unowned-or-expired/);
 const count=f.requests.length;await assert.rejects(save(captured),/unowned-or-expired/);assert.equal(f.requests.length,count);
});
test('accepted actual generation reasoning save drains after ordinary scheduler admission closes',async t=>{
 const gate=deferred();let entered=false;
 const f=await fixture(t,{request:async url=>{if(url==='/api/backends/text-completions/generate'){entered=true;await gate.promise;}}});
 const running=f.run();running.catch(()=>{});for(let i=0;i<30&&!entered;i++)await f.tick();assert.ok(entered);
 // Scheduler double models closed admission; the sibling controller suite uses
 // the actual scheduler lifecycle. No callback is substituted in this test.
 f.c.coreSaveScheduler={active:true,direct(){throw Error('ordinary admission closed');},ordinary(){throw Error('ordinary admission closed');}};
 await assert.rejects(f.c.saveChatConditional(),/ordinary admission closed/);
 gate.resolve();await f.settle(running);
 assert.equal(f.c.chat.at(-1).extra.reasoning,'idea');
 assert.ok(f.requests.some(([url])=>url==='/api/chats/save'));
});
test('authentic event scope validates context after save awaits and becomes invalid after failure',async t=>{
 const f=await fixture(t);let captured;const save=f.c.saveCoreEventChat;
 f.c.saveCoreEventChat=(scope,options)=>{captured=scope;return save(scope,options);};
 f.c.compressRequest=async request=>{if(JSON.parse(request.body).chat?.at(-1)?.extra?.reasoning==='idea')f.c.this_chid=9;return request;};
 await assert.rejects(f.settle(f.run()),/context|save|chat/);
 assert.ok(captured);assert.throws(()=>f.profile.assertLiveCoreEventScope(captured),/unowned-or-expired|context/);
 assert.equal(f.requests.filter(([url,request])=>url==='/api/chats/save' && JSON.parse(request.body).chat?.at(-1)?.extra?.reasoning==='idea').length,0);
});

test('synchronous abort revokes pending real render timers and preserves first falsy failure',async t=>{
 for(const reason of [undefined,null,false,0,'']){
 const f=await fixture(t);f.profile.freezeCoreGenerationContext();
 const pending=f.eventSource.emit(f.event_types.MESSAGE_EDITED,0);
 const outcome=pending.then(()=>({ok:true}),error=>({ok:false,error}));
 await turn();assert.equal(f.manager.counters.scheduled,1);
 f.profile.abortCoreGenerationEvents(reason);
 f.profile.abortCoreGenerationEvents(new Error('later failure'));
 // Run the actually queued timer: its issued child scope must reject before render.
 await f.tick();await turn();
 const result=await outcome;assert.equal(result.ok,false);assert.equal(result.error,reason);
 assert.equal(f.logprobs.counters.uiVisibilityChecks,0);assert.equal(f.requests.length,0);
 const drain=await f.profile.drainCoreGenerationEvents().then(()=>({ok:true}),error=>({ok:false,error}));
 assert.equal(drain.ok,false);assert.equal(drain.error,reason);
 }
});
test('synchronous abort prevents a real reasoning save after compression has awaited',async t=>{
 const f=await fixture(t);const wait=deferred();let entered=false;
 f.c.compressRequest=async request=>{
  if(JSON.parse(request.body).chat?.at(-1)?.extra?.reasoning==='idea'){entered=true;await wait.promise;}
  return request;
 };
 const running=f.run();const outcome=running.then(()=>({ok:true}),error=>({ok:false,error}));
 for(let i=0;i<50&&!entered;i++)await f.tick();assert.ok(entered);
 const failure=new Error('synchronous controller abort');f.profile.abortCoreGenerationEvents(failure);
 wait.resolve();const result=await f.settle(outcome);assert.equal(result.ok,false);
 assert.equal(f.requests.filter(([url,request])=>url==='/api/chats/save' && JSON.parse(request.body).chat?.at(-1)?.extra?.reasoning==='idea').length,0);
});

test('rejected unsupported entry does not consume a future normal generation',async t=>{const f=await fixture(t);f.c.textgen_settings.streaming=true;await assert.rejects(f.run(),/scope-unsupported/);assert.equal(f.requests.length,0);f.c.textgen_settings.streaming=false;assert.equal(String(await f.settle(f.run())),'<think>idea</think>answer');});
