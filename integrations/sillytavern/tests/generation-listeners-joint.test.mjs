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
  freezeCoreGenerationContext:profile.freezeCoreGenerationContext});
 c.power_user.reasoning={auto_parse:true,prefix:'<think>',suffix:'</think>'};
 const shared={};for(const name of ['settingsReady','main_api','streamingProcessor','this_chid','selected_group','chat','chat_metadata','getCurrentChatId'])Object.defineProperty(shared,name,{enumerable:true,get:()=>c[name],set:value=>{c[name]=value;}});
 const renderOptions={sourceRoot:candidate,event_types:api.event_types,eventSource:api.eventSource,
  registerCoreGenerationListener:api.registerCoreGenerationListener,isCoreGenerationProfileEnabled:api.isCoreGenerationProfileEnabled,
  globals:{console:quiet},appState:shared};
 const macros=harness(renderOptions);macros.load('macros.js');vm.runInContext('initMacros()',macros.c);
 const stateMacros=harness(renderOptions);stateMacros.load('macros/definitions/state-macros.js');vm.runInContext('registerStateMacros()',stateMacros.c);
 const reasoning=reasoningSetup({registerCoreGenerationListener:api.registerCoreGenerationListener,event_types:api.event_types,
  sharedAppState:{chat:c.chat,chat_metadata:c.chat_metadata,characters:c.characters,power_user:c.power_user,eventSource:api.eventSource,getCurrentChatId:()=>c.getCurrentChatId()}});
 // Live imported app state and the exact strict persistence function used by Generate.
 for(const name of ['main_api','this_chid','selected_group','chat','chat_metadata','characters','power_user','saveChatConditional'])
  Object.defineProperty(reasoning.c,name,{configurable:true,get:()=>c[name],set:value=>{c[name]=value;}});
 const manager=harness(renderOptions);prompt(manager);
 const logprobs=harness(renderOptions);logprobs.load('logprobs.js');vm.runInContext('initLogprobs()',logprobs.c);
 Object.assign(state.modules,{macros,stateMacros,reasoning,promptManager:manager,logprobs});
 for(const [path,name]of [['macros.js','macros'],['macros/definitions/state-macros.js','stateMacros'],['reasoning.js','reasoning'],['PromptManager.js','promptManager'],['logprobs.js','logprobs']]){
  await mkdir(join(directory,'public/scripts',path,'..'),{recursive:true});
  await writeFile(join(directory,'public/scripts',path),`export function getStsyncCoreGenerationBindings(){return globalThis[${JSON.stringify(key)}].modules[${JSON.stringify(name)}].getStsyncCoreGenerationBindings();}`);
 }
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
 assert.equal(f.receipt.productionEligible,false);assert.equal(f.receipt.core.roster.length,16);
 assert.equal(f.receipt.core.roster.reduce((n,r)=>n+r.slots.length,0),7);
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
 await assert.rejects(f.run(),/single-operation-only/);assert.equal(f.requests.filter(([url])=>url==='/api/chats/save').length,4);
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
 for(let n=0;n<30&&!reached;n++)await turn();assert(reached);
 assert.equal(complete,false);assert.equal(f.requests.filter(([url])=>url==='/api/chats/save').length,1);
 assert.equal(f.manager.counters.fired,0);gate.resolve();
 for(let n=0;n<30&&!f.manager.counters.scheduled;n++)await turn();
 assert.equal(complete,false);assert.equal(f.manager.counters.scheduled,1);assert.equal(f.manager.counters.fired,0);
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
 const run=f.run();run.catch(()=>{});for(let n=0;n<30&&!reached;n++)await turn();assert(reached);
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
