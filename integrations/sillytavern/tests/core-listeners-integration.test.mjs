// Joint isolated fixture: real shared emitter/profile and real callback bodies.
// Fixed import paths use test module bridges to the actual VM-initialized module getters,
// not synthetic callback identities. Browser startup, DOM, HTTP and import environment are boundaries.
import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import { mkdtemp, mkdir, cp, writeFile, readFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { randomUUID, createHash } from 'node:crypto';
import { runFirstLoadOrder } from './helpers/first-load-order-fixture.mjs';
import { harness, prompt } from './helpers/core-render-fixture.mjs';
import { setup, deferred, script, region } from './helpers/reasoning-event-fixture.mjs';
const candidate = process.env.STSYNC_PATCHED_TREE;
if (!candidate) throw new Error('Missing patched tree');
const turn = () => new Promise(resolve => setImmediate(resolve));
const quiet = { debug(){}, trace(){}, warn(){}, error(){}, log(){} };
globalThis.localStorage = { getItem: () => null };
async function fixture(t, { experimental = false, powerUser: suppliedPowerUser, failMacroSystem = false, actualStartupChain = false, reverseReceived = false, beforeSeal } = {}) {
 const directory = await mkdtemp(join(tmpdir(), 'stsync-core-listener-joint-'));
 const key = 'stsyncJoint_' + randomUUID();
 const state = globalThis[key] = { modules: {} };
 t.after(async () => { delete globalThis[key]; await rm(directory, {recursive:true,force:true}); });
 await writeFile(join(directory, 'package.json'), '{"type":"module"}');
 for (const name of ['public/lib/eventemitter.js','public/lib/st-sync-event-ownership.js','public/scripts/events.js','public/scripts/stsync-core-event-bootstrap.js','public/scripts/stsync-core-event-profile.js']) {
  await mkdir(join(directory, name, '..'), {recursive:true});
  await cp(join(candidate,name),join(directory,name));
 }
 const load = name => import(pathToFileURL(join(directory,name)).href);
 await (await load('public/scripts/stsync-core-event-bootstrap.js')).selectOfflineCoreEventProfile();
 const api = await load('public/scripts/events.js');
 const shared = { settingsReady:true, main_api:'textgenerationwebui', streamingProcessor:null, this_chid:0, chatId:'a', selected_group:null };
 const powerUser = suppliedPowerUser ?? { experimental_macro_engine: experimental };
 const renderOptions = { sourceRoot:candidate, event_types:api.event_types, eventSource:api.eventSource,
  registerCoreGenerationListener:api.registerCoreGenerationListener, isCoreGenerationProfileEnabled:api.isCoreGenerationProfileEnabled,
  globals:{console:quiet,power_user:powerUser}, appState:shared };
 const macros = harness(renderOptions); macros.load('macros.js');
 if(failMacroSystem){macros.c.initRegisterMacros=()=>{throw Error('injected macro-system initialization failure')};assert.throws(()=>vm.runInContext('initMacros()',macros.c),/injected macro-system initialization failure/);}
 else if(!actualStartupChain) vm.runInContext('initMacros()',macros.c);
 const stateMacros = harness(renderOptions); stateMacros.load('macros/definitions/state-macros.js');if(!actualStartupChain)vm.runInContext('registerStateMacros()',stateMacros.c);
 const manager = harness(renderOptions); if(!actualStartupChain && !reverseReceived)prompt(manager);
 const reasoning = setup({ initialize:!actualStartupChain, registerCoreGenerationListener:api.registerCoreGenerationListener,event_types:api.event_types,
  sharedAppState:{ ...shared, eventSource:api.eventSource } });
 if(reverseReceived)prompt(manager);
 // ESM import bridges preserve the same real message/state references and callable getter.
 reasoning.c.assertLiveCoreEventScope = (await load('public/scripts/stsync-core-event-profile.js')).assertLiveCoreEventScope;
 vm.runInContext(region(script,'export async function saveCoreEventChat(', '\n/**'),reasoning.c);
 state.app = reasoning.c;
 Object.assign(shared,{chat:reasoning.c.chat,chat_metadata:reasoning.c.chat_metadata,getCurrentChatId:()=>reasoning.c.getCurrentChatId()});
 const logprobs = harness(renderOptions); logprobs.load('logprobs.js');if(!actualStartupChain)vm.runInContext('initLogprobs()',logprobs.c);
 let startupTrace;
 if(actualStartupChain){
  macros.c.initRegisterMacros=()=>vm.runInContext('registerStateMacros()',stateMacros.c);
  startupTrace=await runFirstLoadOrder({manager,reasoning,candidate,upstream:process.env.STSYNC_UPSTREAM_TREE,initMacros:()=>vm.runInContext('initMacros()',macros.c),initLogprobs:()=>vm.runInContext('initLogprobs()',logprobs.c)});
 }
 Object.assign(state.modules,{macros,stateMacros,reasoning,promptManager:manager,logprobs});
 for (const [path,name] of [['macros.js','macros'],['macros/definitions/state-macros.js','stateMacros'],['reasoning.js','reasoning'],['PromptManager.js','promptManager'],['logprobs.js','logprobs']]) {
  await mkdir(join(directory,'public/scripts',path,'..'),{recursive:true});
  await writeFile(join(directory,'public/scripts',path),`export function getStsyncCoreGenerationBindings(){return globalThis[${JSON.stringify(key)}].modules[${JSON.stringify(name)}].getStsyncCoreGenerationBindings();}${name === 'macros' ? `export function getStsyncMacroEngineProfile(){return globalThis[${JSON.stringify(key)}].modules.macros.getStsyncMacroEngineProfile();}` : ''}`);
 }
 await writeFile(join(directory,'public/scripts/power-user.js'),`export const power_user=globalThis[${JSON.stringify(key)}].modules.macros.c.power_user;`);
 await writeFile(join(directory,'public/script.js'),`const state=globalThis[${JSON.stringify(key)}].app;
 export let main_api=state.main_api,settingsReady=state.settingsReady,this_chid=state.this_chid,streamingProcessor=state.streamingProcessor;
 export const chat=state.chat,chat_metadata=state.chat_metadata,getCurrentChatId=()=>state.getCurrentChatId();
 export function refreshState(){main_api=state.main_api;settingsReady=state.settingsReady;this_chid=state.this_chid;streamingProcessor=state.streamingProcessor;}`);
 await writeFile(join(directory,'public/scripts/group-chats.js'),`export let selected_group=null;`);
 const app = await load('public/script.js');
 if (beforeSeal) await beforeSeal({state,macros,stateMacros,reasoning,manager,logprobs,powerUser,api});
 const receipt = await api.sealCoreGenerationProfile();
 const tick = async () => { await turn(); await manager.tick(); await logprobs.tick(); await turn(); };
 return {...api,receipt,startupTrace,powerUser,macros,stateMacros,reasoning,manager,logprobs,shared,app,load,tick};
}
test('all six real normal-path callbacks share exact roster and actual save/render descendants',async t=>{
 const f=await fixture(t), a=f.event_types;
 assert.equal(f.receipt.roster.length,19);
 assert.equal(f.receipt.roster.reduce((n,row)=>n+row.slots.length,0),10);
 await f.eventSource.emit(a.GENERATION_STARTED,'normal',{},false);
 assert.equal(vm.runInContext("MacrosParser.get('lastGenerationType')",f.macros.c)(),'normal');
 assert.equal(f.stateMacros.macros.get('lastGenerationType')(),'normal');
 const gate=deferred();f.reasoning.c.compressRequest=async request=>{await gate.promise;return request;};
 let complete=false;const received=f.eventSource.emit(a.MESSAGE_RECEIVED,0).then(()=>{complete=true;});
 await turn();assert.equal(f.reasoning.requests.length,0);assert.equal(complete,false);
 gate.resolve();await f.tick();await received;
 assert.equal(f.reasoning.requests.length,1);assert.equal(f.reasoning.c.chat[0].mes,'answer');
 assert.equal(JSON.parse(f.reasoning.requests[0].options.body).chat[1].extra.reasoning,'idea');
 assert.equal(f.manager.counters.fired,1);
 const rendered=f.eventSource.emit(a.CHARACTER_MESSAGE_RENDERED,0);await f.tick();await rendered;
 assert.equal(f.logprobs.counters.uiVisibilityChecks,1);
 const pending=new f.reasoning.c.PromptReasoning();pending.prefixIncomplete=true;pending.prefixReasoningFormatted='pending';
 await f.eventSource.emit(a.GENERATION_ENDED);assert.equal(f.reasoning.c.PromptReasoning.getLatestPrefix(),'');
 await f.eventSource.emit(a.ITEMIZED_PROMPTS_SAVED,{chatId:'a'});
 assert.equal((await f.drainCoreGenerationEvents()).fullStateComplete,false);
});
test('closing shared admission still drains actual accepted reasoning save and later render child',async t=>{
 const f=await fixture(t), gate=deferred();
 f.reasoning.c.compressRequest=async request=>{await gate.promise;return request;};
 const received=f.eventSource.emit(f.event_types.MESSAGE_RECEIVED,0);await turn();
 let drained=false;const drain=f.drainCoreGenerationEvents().then(()=>{drained=true;});
 await turn();assert.equal(drained,false);gate.resolve();await f.tick();await received;await drain;
 assert.equal(f.reasoning.requests.length,1);assert.equal(f.manager.counters.fired,1);
});
test('real reasoning context change during compression cannot send another chat or seal success',async t=>{
 const f=await fixture(t),gate=deferred();f.reasoning.c.compressRequest=async request=>{await gate.promise;return request;};
 const received=f.eventSource.emit(f.event_types.MESSAGE_RECEIVED,0);await f.tick();await turn();f.reasoning.c.chatId='other';gate.resolve();
 await assert.rejects(received);assert.equal(f.reasoning.requests.length,0);await assert.rejects(f.drainCoreGenerationEvents());
});
test('actual logprobs timer failure poisons shared completion even when rejection is falsy',async t=>{
 const f=await fixture(t);f.logprobs.c.$=()=>{throw null;};
 const emitted=f.eventSource.emit(f.event_types.CHARACTER_MESSAGE_RENDERED,0);
 const outcome=emitted.then(()=>({saved:true}),reason=>({reason}));await f.tick();
 assert.deepEqual(await outcome,{reason:null});
 assert.deepEqual(await f.drainCoreGenerationEvents().then(()=>({saved:true}),reason=>({reason})),{reason:null});
});
test('actual strict generation ended chain delegates to real shared profile and reasoning cleanup',async t=>{
 const f=await fixture(t);
 const {createGenerationOwnership}=await import(pathToFileURL(join(candidate,'public/scripts/stsync-generation-ownership.js')).href);
 const {requireOwnedReady,emitOwned}=await f.load('public/lib/st-sync-event-ownership.js');
 const authority=createGenerationOwnership();let display='flex';
 const c=vm.createContext({console:quiet,generationOwnership:authority.access,requireOwnedReady,emitOwned,eventSource:f.eventSource,event_types:f.event_types,
  chat:f.reasoning.c.chat,is_send_press:true,streamingProcessor:null,document:{body:{dataset:{generating:'true'}}},
  $(){return{css(arg){if(typeof arg==='object'){display=arg.display;return;}return display;}}},showSwipeButtons(){},setGenerationProgress(){},flushEphemeralStoppingStrings(){},flushWIInjections(){}});
 const extract=(start,end='\n/**')=>region(script,start,end);
 vm.runInContext([extract('function hideStopButton(','\nclass StreamingProcessor'),extract('export function activateSendButtons('),extract('function unblockGeneration(','\nexport function getNextMessageId')].join('\n'),c);
 const pending=new f.reasoning.c.PromptReasoning();pending.prefixIncomplete=true;pending.prefixReasoningFormatted='pending';
 await authority.controller.run(owner=>c.unblockGeneration('normal',owner));
 assert.equal(f.reasoning.c.PromptReasoning.getLatestPrefix(),'');assert.equal(c.is_send_press,false);
 authority.controller.stop();await authority.controller.drain();await f.drainCoreGenerationEvents();
});
test('unknown dynamic once cannot reuse a successfully sealed real core roster',async t=>{
 const f=await fixture(t);
 assert.throws(()=>f.eventSource.once(f.event_types.GENERATION_ENDED,()=>{}),/unclassified/);
 await assert.rejects(f.drainCoreGenerationEvents(),/unclassified/);
});

// These cases execute actual macro initializer/callback bodies plus the actual
// shared profile. VM import bridges and non-macro DOM adapters remain explicit
// test boundaries; this is not a complete browser startup claim.
for (const experimental of [true, false]) {
 test(`actual ${experimental ? 'new' : 'legacy'} macro mode seals only its exact initialized roster`, async t => {
  const f=await fixture(t,{experimental});
  assert.equal(f.powerUser.experimental_macro_engine,experimental);
  const mode=f.macros.getStsyncMacroEngineProfile();
  assert.equal(mode.initialized,true);assert.equal(mode.experimental,experimental);assert.ok(Object.isFrozen(mode));
  const generation=f.receipt.roster.find(row=>row.event==='generation_started');
  assert.deepEqual([...generation.slots],experimental?['stateMacros.lastGenerationType']:['macros.lastGenerationType','stateMacros.lastGenerationType']);
  assert.equal(f.receipt.roster.reduce((n,row)=>n+row.slots.length,0),experimental?9:10);
  assert.equal(Object.keys(f.macros.getStsyncCoreGenerationBindings()).length,experimental?0:1);
  await f.eventSource.emit(f.event_types.GENERATION_STARTED,'swipe',{},false);
  assert.equal(f.stateMacros.macros.get('lastGenerationType')(),'swipe');
  if(!experimental)assert.equal(vm.runInContext("MacrosParser.get('lastGenerationType')",f.macros.c)(),'swipe');
  await f.eventSource.emit(f.event_types.GENERATION_STARTED,'quiet',{},true);
  assert.equal(f.stateMacros.macros.get('lastGenerationType')(),'swipe');
  await f.drainCoreGenerationEvents();
 });
 test(`sealed ${experimental ? 'new' : 'legacy'} macro mode rejects and latches switching`, async t => {
  const f=await fixture(t,{experimental});
  f.powerUser.experimental_macro_engine=experimental;
  assert.throws(()=>{f.powerUser.experimental_macro_engine=!experimental;},/core-profile-macro-engine-transition/);
  assert.equal(f.powerUser.experimental_macro_engine,experimental,'Do not rewrite the selected user preference');
  await assert.rejects(f.eventSource.emit(f.event_types.GENERATION_STARTED,'normal',{},false),/core-profile/);
  await assert.rejects(f.drainCoreGenerationEvents(),/core-profile/);
 });
 test(`mode changed after actual ${experimental ? 'new' : 'legacy'} initialization is rejected at seal`, async t => {
  await assert.rejects(fixture(t,{experimental,beforeSeal:({powerUser})=>{powerUser.experimental_macro_engine=!experimental;}}),/core-profile-macro-engine-initialization-mismatch/);
 });
}
test('new mode refuses an additional legacy macro identity instead of accepting a generic count',async t=>{
 await assert.rejects(fixture(t,{experimental:true,beforeSeal:({macros,stateMacros})=>{
  const real=stateMacros.getStsyncCoreGenerationBindings()['stateMacros.lastGenerationType'];
  macros.getStsyncCoreGenerationBindings=()=>Object.freeze({'macros.lastGenerationType':real});
 }}),/core-profile-module-slot-mismatch/);
});
test('new mode still requires the actual state macro identity',async t=>{
 await assert.rejects(fixture(t,{experimental:true,beforeSeal:({stateMacros})=>{stateMacros.getStsyncCoreGenerationBindings=()=>Object.freeze({});}}),/core-profile-module-slot-mismatch/);
});
test('legacy mode cannot pass by presenting a new-mode empty legacy binding map',async t=>{
 await assert.rejects(fixture(t,{experimental:false,beforeSeal:({macros})=>{macros.getStsyncCoreGenerationBindings=()=>Object.freeze({});}}),/core-profile-module-slot-mismatch/);
});
test('same-slot wrong actual callback identity rejects seal',async t=>{
 await assert.rejects(fixture(t,{experimental:false,beforeSeal:({macros,stateMacros})=>{
  const wrong=stateMacros.getStsyncCoreGenerationBindings()['stateMacros.lastGenerationType'];
  macros.getStsyncCoreGenerationBindings=()=>Object.freeze({'macros.lastGenerationType':wrong});
 }}),/roster-mismatch/);
});

// Read and execute the pinned upstream default object, not a replacement true flag.
test('actual pinned upstream default power_user selects new-engine startup without preference rewrite',async t=>{
 const upstream=process.env.STSYNC_UPSTREAM_TREE;
 assert.ok(upstream,'STSYNC_UPSTREAM_TREE must point at the pinned official upstream checkout');
 const raw=await readFile(join(upstream,'public/scripts/power-user.js'),'utf8');
 assert.equal(createHash('sha256').update(raw).digest('hex'),'bb62dd0116183cdc2a06a0cf98dd18496da1619c48254053bcf2c69ef97bcb7f');
 const start=raw.indexOf('export const power_user = {');
 const end=raw.indexOf('\n};\n\nlet themes',start);
 assert.ok(start>=0&&end>start);
 const expression=raw.slice(start,end+3).replace('export const power_user =','globalThis.power_user =');
 const enumValue=new Proxy({}, {get:()=>0});
 const context={document:{documentElement:{}},getComputedStyle:()=>({getPropertyValue:()=>''})};
 for(const name of ['tokenizers','avatar_styles','chat_styles','send_on_enter_options','tag_import_setting','tag_sort_mode','names_behavior_types','extension_prompt_types','extension_prompt_roles','persona_description_positions','AUTOCOMPLETE_STATE','AUTOCOMPLETE_WIDTH','AUTOCOMPLETE_SELECT_KEY','MEDIA_DISPLAY','IMAGE_OVERSWIPE'])context[name]=enumValue;
 for(const name of ['defaultToastPosition','defaultStoryString','defaultChatStart','defaultExampleSeparator','DEFAULT_REASONING_TEMPLATE'])context[name]='';
 vm.createContext(context);vm.runInContext(expression,context);
 const powerUser=context.power_user;
 assert.equal(powerUser.experimental_macro_engine,true);
 const f=await fixture(t,{powerUser,actualStartupChain:true});
 assert.equal(powerUser.experimental_macro_engine,true);
 assert.deepEqual([...f.receipt.roster.find(row=>row.event==='generation_started').slots],['stateMacros.lastGenerationType']);
 await f.eventSource.emit(f.event_types.GENERATION_STARTED,'normal',{},false);
 assert.equal(f.stateMacros.macros.get('lastGenerationType')(),'normal');
 await f.drainCoreGenerationEvents();
});

for(const experimental of [true,false])test(`partial ${experimental?'new':'legacy'} macro initialization cannot seal a profile`,async t=>{
 await assert.rejects(fixture(t,{experimental,failMacroSystem:true}),/core-profile-macro-engine-initialization-mismatch/);
});
for(const value of ['true',1,undefined])test(`non-boolean macro preference ${String(value)} cannot certify initialization`,async t=>{
 await assert.rejects(fixture(t,{powerUser:{experimental_macro_engine:value}}),/core-profile-macro-engine-initialization-mismatch/);
});
test('replacing the captured mode proof after seal invalidates the live profile',async t=>{
 const f=await fixture(t,{experimental:true}),proof=f.macros.getStsyncMacroEngineProfile();
 f.macros.getStsyncMacroEngineProfile=()=>Object.freeze({...proof});
 await assert.rejects(f.eventSource.emit(f.event_types.GENERATION_STARTED,'normal',{},false),/core-profile-macro-engine-identity-changed/);
 await assert.rejects(f.drainCoreGenerationEvents(),/core-profile-macro-engine-identity-changed/);
});

for(const experimental of [false,true])test(`actual firstLoadInit/settings/API/PromptManager chain pins all ordered rosters (new macros=${experimental})`,async t=>{
 const f=await fixture(t,{experimental,actualStartupChain:true});
 assert.deepEqual(f.startupTrace,['PromptManager.init','initMacros','initLogprobs','initReasoning','completeOfflineGenerationStartup']);
 const slots=event=>f.receipt.roster.find(row=>row.event===event).slots;
 assert.deepEqual(slots('message_received'),['promptManager.messageReceived','reasoning.messageReceived']);
 assert.deepEqual(slots('message_edited'),['promptManager.messageEdited','logprobs.messageEdited']);
 assert.deepEqual(slots('generation_started'),experimental?['stateMacros.lastGenerationType']:['macros.lastGenerationType','stateMacros.lastGenerationType']);
 assert.equal(f.receipt.roster.reduce((n,row)=>n+row.slots.length,0),experimental?9:10);
 assert.equal(f.receipt.productionEligible,false);
});

for(const experimental of [false,true])test(`real callback identities with reversed received registration reject (new macros=${experimental})`,async t=>{
 await assert.rejects(fixture(t,{experimental,reverseReceived:true}),/core-profile-roster-mismatch:message_received/);
});
