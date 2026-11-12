// Genuine normal Generate/persistence + shared emitter and real core callbacks.
// VM extraction and fixed-path ESM bridges are explicit import-graph boundaries;
// DOM, HTTP, model response, tokenizer and storage adapters remain test doubles.
// Startup sealing is real; browser startup and extension loader execution are NOT proved.
import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import { mkdtemp, mkdir, cp, writeFile, rm, readFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { randomUUID } from 'node:crypto';
import { strictSetup } from './normal-generation-fixture.mjs';
import { harness, prompt } from './core-render-fixture.mjs';
import { setup as reasoningSetup, deferred } from './reasoning-event-fixture.mjs';
const candidate=process.env.STSYNC_PATCHED_TREE;
if(!candidate)throw Error('STSYNC_PATCHED_TREE required');
const turn=()=>new Promise(r=>setImmediate(r));
const quiet={debug(){},trace(){},warn(){},error(){},log(){}};
globalThis.localStorage={getItem:()=>null};
export async function generationListenersFixture(t,options={}) {
 const h=strictSetup({generationBody:{choices:[{text:'<think>idea</think>answer'}]},...options}),c=h.c;
 const directory=await mkdtemp(join(tmpdir(),'stsync-generation-listeners-'));
 const key='stsyncJoint_'+randomUUID();
 const state=globalThis[key]={modules:{},app:c};
 t.after(async()=>{delete globalThis[key];await rm(directory,{recursive:true,force:true});});
 await writeFile(join(directory,'package.json'),'{"type":"module"}');
 for(const name of ['public/lib/eventemitter.js','public/lib/st-sync-event-ownership.js','public/scripts/events.js','public/scripts/stsync-core-event-bootstrap.js','public/scripts/stsync-core-event-profile.js','public/scripts/stsync-offline-startup.js','public/scripts/stsync-generation-ownership.js','public/scripts/sync-edit-completion.js','public/scripts/stsync-browser-storage.js','public/scripts/stsync-cache-participant.js','public/scripts/stsync-input-fence.js','public/scripts/stsync-draft-storage.js']) {
  await mkdir(join(directory,name,'..'),{recursive:true});await cp(join(candidate,name),join(directory,name));
 }
 const load=name=>import(pathToFileURL(join(directory,name)).href);
 const bootstrap=await load('public/scripts/stsync-core-event-bootstrap.js');
 // The real first-head classic script and private bridge run against an explicit DOM double.
 const handlers=new Map();
 const doc={};const root={ownerDocument:doc,isConnected:true,contains:value=>value===doc.body};
 const body={ownerDocument:doc,isConnected:true,inert:false};
 Object.assign(doc,{documentElement:root,body});
 const host={document:doc,addEventListener(kind,fn){const list=handlers.get(kind)??[];list.push(fn);handlers.set(kind,list);}};
 doc.defaultView=host;
 const domContext=vm.createContext({window:host,document:doc,MutationObserver:class{observe(){}},setTimeout,clearTimeout});
 vm.runInContext(await readFile(join(candidate,'public/scripts/stsync-input-fence-early.js'),'utf8'),domContext,
  {importModuleDynamically:()=>load('public/scripts/stsync-input-fence.js')});
 const inputModule=await load('public/scripts/stsync-input-fence.js');
 const inputFence=await inputModule.claimEarlyInputFence();
 bootstrap.bindOfflineStartupInputFence(inputFence);inputFence.activate();bootstrap.selectOfflineGenerationStartup();
 const dispatchNativeInput=(kind='input')=>{let prevented=false,stopped=false;
  const event={cancelable:true,stopImmediatePropagation(){stopped=true;},preventDefault(){prevented=true;}};
  for(const handler of handlers.get(kind)??[]){handler(event);if(stopped)break;}
  return {prevented,stopped};};
 const api=await load('public/scripts/events.js');
 const profile=await load('public/scripts/stsync-core-event-profile.js');
 const ownership=await load('public/lib/st-sync-event-ownership.js');
 Object.assign(c,{settingsReady:true,event_types:api.event_types,eventSource:api.eventSource,
  requireOwnedReady:ownership.requireOwnedReady,emitOwned:ownership.emitOwned,
  requireCoreProfileReady:profile.requireCoreProfileReady,isCoreProfileEmitter:profile.isCoreProfileEmitter,
  freezeCoreGenerationContext:profile.freezeCoreGenerationContext,assertLiveCoreEventScope:profile.assertLiveCoreEventScope});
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
 // Actual cache save functions already execute in Generate's VM. Their writers now
 // use the genuine fixed storage module and the same private generation/edit owners.
 const edit=await load('public/scripts/sync-edit-completion.js');
 const storage=await load('public/scripts/stsync-browser-storage.js');
 c.editCompletionGate=edit.editCompletionGate;
 c.tokenCacheWriter=storage.createCacheWriter(c.objectStore,()=>c.getCurrentChatId(),()=>c.tokenCache);
 c.tokenCacheLifecycle=c.tokenCacheWriter.lifecycle;
 c.promptWriter=storage.createCacheWriter(c.promptStorage,()=>c.getCurrentChatId(),()=>c.itemizedPrompts);
 c.itemizedPromptsLifecycle=c.promptWriter.lifecycle;
 for(const [file,name] of [['tokenizers.js','tokenCacheLifecycle'],['itemized-prompts.js','itemizedPromptsLifecycle']])
  await writeFile(join(directory,'public/scripts',file),`export const ${name}=globalThis[${JSON.stringify(key)}].app.${name};`);
 const {browserCacheParticipant}=await load('public/scripts/stsync-cache-participant.js');
 // Actual Ross composer block/listener with explicit DOM/localStorage boundaries.
 const {createDraftWriter}=await load('public/scripts/stsync-draft-storage.js');
 const ross=await readFile(join(candidate,'public/scripts/RossAscends-mods.js'),'utf8');
 const drafts=new Map(),draftWrites=[];
 const composer={value:'hello',isConnected:true,ownerDocument:doc,style:{},
  addEventListener(kind,callback){this.listener=callback;},
  dispatchEvent(event){Object.defineProperty(event,'target',{value:this});if(!dispatchNativeInput(event.type).stopped)this.listener(event);return true;}};
 doc.getElementById=id=>id==='send_textarea'?composer:null;
 doc.body.dataset={};
 const originalDollar=c.$;
 c.$=selector=>{const result=originalDollar(selector);if(selector==='#send_textarea'){
  result.val=function(value){if(value===undefined)return composer.value;composer.value=value;return this;};result[0]=composer;
 }return result;};
 Object.assign(c,{createDraftWriter,document:doc,sendTextArea:composer,cssAutofit:true,
  Event:class{constructor(type){this.type=type;}},active_group:null,active_character:'char',
  getCurrentUserHandle:()=> 'alice',debounce_timeout:{standard:100000},debounce:fn=>fn,
  localStorage:{setItem(key,value){options.draftWrite?.(key,value);draftWrites.push([key,value]);drafts.set(key,value);},getItem:key=>drafts.get(key)??null}});
 // createDraftWriter uses the actual module timer; long delay is cancelled by drain.
 vm.runInContext(ross.slice(ross.indexOf('const getUserInputKey'),ross.indexOf('// Make the DIV')).replace(/^export /gm,'')+
  '\n'+ross.slice(ross.indexOf('    draftWriter.bind(sendTextArea);'),ross.indexOf('\n    restoreUserInput();',ross.indexOf('    draftWriter.bind(sendTextArea);')))+
  '\nvar jointDraftParticipant=draftStorageParticipant;',c);
 const draftStorageParticipant=c.jointDraftParticipant;
 t.after(()=>draftStorageParticipant.abort(Error('fixture disposed')));

 const tick=async()=>{await turn();await manager.tick();await logprobs.tick();await turn();};
 // Real filesystem operations can outlive any fixed number of event-loop turns
 // under the parallel suite. Pump UI timers until the observed promise settles,
 // with a wall-clock deadline and no background pump after return/rejection.
 const settle=async(promise,{timeoutMs=15000}={})=>{
  let done=false,timer;
  const watched=Promise.resolve(promise).finally(()=>{done=true;});
  watched.catch(()=>{});
  const deadline=new Promise((_,reject)=>{
   timer=setTimeout(()=>{done=true;reject(Error('joint operation did not settle before deadline'));},timeoutMs);
  });
  deadline.catch(()=>{});
  try {
   while(!done) {
    await tick();
    if(!done) {
     let yieldTimer;
     try {await Promise.race([watched,deadline,new Promise(resolve=>{yieldTimer=setTimeout(resolve,1);})]);}
     finally {clearTimeout(yieldTimer);}
    }
   }
   return await Promise.race([watched,deadline]);
  } finally {done=true;clearTimeout(timer);}
 };
 return {...h,...api,inputFence,browserCacheParticipant,draftStorageParticipant,composer,drafts,draftWrites,dispatchNativeInput,domDouble:{doc,body,root},profile,receipt,macros,stateMacros,reasoning,manager,logprobs,app,tick,settle};
}
