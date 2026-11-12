import fs from 'node:fs';
import vm from 'node:vm';
import assert from 'node:assert/strict';
import { pathToFileURL } from 'node:url';
const root = new URL('../../', import.meta.url);
const sourceRoot = process.env.STSYNC_PATCHED_TREE ? pathToFileURL(process.env.STSYNC_PATCHED_TREE.replace(/\/$/,'') + '/') : root;
const prerequisiteRoot = process.env.STSYNC_PATCHED_TREE ? sourceRoot : new URL('../stsync-continuity-stage5-20261108/build/browserownership-final-bytes/patched-fixture/',root);
const script=fs.readFileSync(new URL('public/script.js',sourceRoot),'utf8');
const reasoning=fs.readFileSync(new URL('public/scripts/reasoning.js',sourceRoot),'utf8');
const upstream=process.env.STSYNC_UPSTREAM_TREE
 ? pathToFileURL(process.env.STSYNC_UPSTREAM_TREE.replace(/\/$/,'')+'/public/scripts/extensions/regex/engine.js')
 : new URL('../generation-listener-inventory-20261108/sources/public/scripts/extensions/regex/engine.js',root);
const regex=fs.readFileSync(upstream,'utf8');
// Fixed source region boundaries preserve complete actual bodies; no reconstructed saves.
const region=(s,a,b)=>s.slice(s.indexOf(a),s.indexOf(b,s.indexOf(a))).replaceAll(/^export /gm,'');
const sources=[
 region(reasoning,'export class PromptReasoning','function loadReasoningSettings()'),
 fs.readFileSync(new URL('public/scripts/stsync-save-result.js',prerequisiteRoot),'utf8').replace('export ',''),
 region(reasoning,'export function parseReasoningFromString','/**\n * Formats reasoning'),
 region(reasoning,'// Callback identities are populated','/**\n * Loads reasoning templates'),
 region(script,'export function syncMesToSwipe','/**\n * Syncs swipe data back'),
 region(script,'export async function saveChat({','/**\n * Processes the avatar'),
 region(script,'export function coreSaveContext()','/**\n * Saves the chat to the server.\n * @param {FormData}'),
 region(regex,'export function getRegexedString','/**\n * Runs the provided regex script'),
];
export function deferred(){let resolve,reject;const promise=new Promise((a,b)=>{resolve=a;reject=b;});return {promise,resolve,reject};}
export function setup({owned=true, registerCoreGenerationListener, event_types, sharedAppState={}, initialize=true}={}){
 const callbacks={}, legacy={}, requests=[];let debounce=0,clears=0,updates=0;
 const c={ console:{debug(){},warn(){},error(){}},structuredClone,Date,Promise,JSON,
  main_api:'textgenerationwebui',selected_group:null,this_chid:0,chatId:'a',
  characters:[{chat:'a',name:'Alice',avatar:'a.png'}],name2:'Alice',neutralCharacterName:'Assistant',
  chat:[{mes:'<think>idea</think>answer',extra:{},swipe_id:0,swipes:['old'],swipe_info:[{}]}],chat_metadata:{tainted:true},
  power_user:{reasoning:{auto_parse:true,prefix:'<think>',suffix:'</think>'}},
  ReasoningType:{Parsed:'parsed'},regex_placement:{REASONING:5},extension_settings:{disabledExtensions:['regex']},
  escapeRegex:s=>s.replace(/[.*+?^${}()|[\]\\]/g,'\\$&'),trimSpaces:s=>s.trim(),
  PromptReasoning:{getLatestPrefix:()=>'',clearLatest:()=>{clears++;}},
  event_types:Object.fromEntries(['MESSAGE_RECEIVED','MESSAGE_UPDATED','GENERATION_ENDED','GENERATION_STOPPED','CHAT_CHANGED','IMPERSONATE_READY'].map(k=>[k,k])),
  eventSource:{on:(e,cb)=>{legacy[e]=cb;},makeFirst:(e,cb)=>{legacy[e]=cb;}},
  registerCoreGenerationListener:(slot,event,old,cb)=>{callbacks[event]=owned?cb:old;},
  document:{querySelector:()=>null},saveChatDebounced:()=>{debounce++;},updateMessageBlock:()=>{updates++;},
  getCurrentChatId:()=>c.chatId,coreSaveScheduler:{active:false,ordinary(){}},isChatSaving:false,
  waitUntilCondition:async predicate=>{assert.equal(predicate(),true);},DEFAULT_SAVE_EDIT_TIMEOUT:50,cancelDebouncedChatSave(){},
  syncSaveResult:(strict,status,reason=null)=>strict?{schema:1,status,reason,scope:'server-save-only'}:undefined,
  getRequestHeaders:()=>({}),compressRequest:async options=>options,
  fetch:async(url,options)=>{requests.push({url,options});return {ok:true,json:async()=>({ok:true})};},
  saveTokenCache:()=>{throw Error('unexpected cache export');},saveItemizedPrompts:()=>{throw Error('unexpected cache export');},
 };
 Object.assign(c,sharedAppState);
 // Standalone callback tests use an explicit save-authority boundary double.
 // Joint tests replace it with the real live-scope checked script entry.
 c.saveCoreEventChat ??= (scope,options) => { scope.assert(); return c.saveChatConditional(options); };
 if(registerCoreGenerationListener)c.registerCoreGenerationListener=registerCoreGenerationListener;
 if(event_types)c.event_types=event_types;
 vm.createContext(c);vm.runInContext(sources.join('\n')+'\n'+(initialize?'registerReasoningAppEvents();':'')+'globalThis.PromptReasoning = PromptReasoning;globalThis.getStsyncCoreGenerationBindings = getStsyncCoreGenerationBindings;',c);
 const scope={active:true,assert(){if(!this.active)throw Error('expired');},spawn(work){this.assert();return Promise.resolve().then(()=>{this.assert();return work(this);});}};
 return {c,scope,callbacks,legacy,requests,getStsyncCoreGenerationBindings:c.getStsyncCoreGenerationBindings,get debounce(){return debounce;},get clears(){return clears;},get updates(){return updates;},run(){return callbacks.MESSAGE_RECEIVED(scope,0);}};
}

export { script, reasoning, region, root, prerequisiteRoot };
