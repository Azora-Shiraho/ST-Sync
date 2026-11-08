import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import { pathToFileURL } from 'node:url';
const candidate = process.env.STSYNC_PATCHED_TREE;
if (!candidate) throw new Error('Missing patched fixture');
const root = pathToFileURL(`${candidate}/`);
const { EventEmitter } = await import(new URL('public/lib/eventemitter.js', root));
const { requireOwnedReady, emitOwned, isAudited } = await import(new URL('public/lib/st-sync-event-ownership.js', root));
const { isCoreProfileEmitter, requireCoreProfileReady } = await import(new URL('public/scripts/stsync-core-event-profile.js', root));
const read = p => fs.readFileSync(new URL(p, root), 'utf8');
const script = read('public/script.js');
const reasoning = read('public/scripts/reasoning.js');
const baseline = 'public/scripts/';
function fn(src, name) {
    const re = new RegExp('(?:export )?(?:async )?function '+name+'\\(');
    const start=src.search(re); assert.ok(start>=0,name);
    const tail=src.slice(start); const end=tail.search(/^}/m);
    assert.ok(end>=0,name); return tail.slice(0,end+1).replace(/^export /,'');
}
const sleep = ms=>new Promise(r=>setTimeout(r,ms));
export function setup({ failure, reasoningVisible=true, unknown=false }={}) {
    const log=[]; const events=new EventEmitter([], {audited:true});
    for (const name of ['edited','updated','reasoning','prompts']) {
        events.onOwned(name,(scope)=>{scope.spawn(async()=>{await sleep(12); log.push(name+'-child'); if(failure===name) throw Error(name+'-failed');});},{id:name});
    }

    if(failure!=='preflight') events.freezeOwnedRegistry();
    const message={mes:'old',name:'bot',extra:{reasoning:'old reasoning'},swipe_id:0,swipes:['old']};
    const nodes={};
    function node(key) { return nodes[key]??=( {
        length: key==='.mes_reasoning_edit_done:visible' ? Number(reasoningVisible):1,
        0:{kind:key}, closest(){return node('root');}, find:node,
        attr(){return '0';}, val(){return key==='.reasoning_edit_textarea'?'new reasoning':'new message';}, text(){return 'old';},
        prop(){return this;}, addClass(){return this;}, empty(){return this;}, css(){return this;}, append(){return this;}, remove(){log.push('remove');return this;},
        trigger(){log.push('CLICK');return this;},
    }); }
    const c={console,setTimeout,clearTimeout, Promise, Object, WeakSet,
        chat:[message],chat_metadata:{},this_edit_mes_id:0,this_edit_mes_chname:'bot',getCurrentChatId:()=> 'chat-1',
        event_types:{MESSAGE_EDITED:'edited',MESSAGE_UPDATED:'updated',MESSAGE_REASONING_EDITED:'reasoning',ITEMIZED_PROMPTS_SAVED:'prompts'},
        eventSource:unknown ? new EventEmitter() : events,requireOwnedReady,emitOwned,isAudited,isCoreProfileEmitter,requireCoreProfileReady,
        extension_settings:{},characters:[{}],this_chid:0,getPresetManager:()=>null,power_user:{trim_spaces:false}, regex_placement:{AI_OUTPUT:'ai',REASONING:'reasoning'},system_message_types:{NARRATOR:'narrator'},
        getRegexedString:x=>x,substituteParams:x=>x,extractMessageBias:()=>'',removeMacros:x=>x,ensureSwipes:()=>{},
        messageFormatting:x=>x,appendMediaToMessage:()=>{},addCopyToCodeBlocks:()=>{},showSwipeButtons:()=>log.push('show'),
        getMessageFromJquery:()=>({message,messageId:0,messageBlock:node('root')}),
        closeReasoningDetailsWithoutContent:()=>{},updateMessageBlock:()=>log.push('render-reasoning'),ReasoningState:{Hidden:'hidden',Done:'done'},ReasoningType:{Edited:'edited',Manual:'manual'},
        coreSaveContext:()=>null,isChatSaving:false,waitUntilCondition:async()=>{},DEFAULT_SAVE_EDIT_TIMEOUT:1,selected_group:false,
        coreSaveScheduler:{active:false,ordinary(){}},cancelDebouncedChatSave:()=>{},
        saveChat:async({strict})=>{assert.equal(strict,true);log.push('server');if(failure==='throw-server')throw Error('server');return {schema:1,status:failure==='server'?'failed':'saved',scope:'server-save-only'};},
        syncSaveResult:(_s,status,reason)=>({status,reason}),
        tokenCache:{},objectStore:{setItem:async()=>{await sleep(4);log.push('token');if(failure==='token')throw Error('token');}},
        promptStorage:{setItem:async()=>{await sleep(4);log.push('prompt');if(failure==='prompt')throw Error('prompt');}},itemizedPrompts:[],
        div:node('root'),log,
    };
    // Explicit ordinary-mode storage driver bindings for extracted save functions.
    // These retain the driver's Promise/rejection; storage ownership is tested separately.
    c.tokenCacheWriter={setItem:(...args)=>c.objectStore.setItem(...args)};c.tokenCacheLifecycle={closed:false};
    c.promptWriter={setItem:(...args)=>c.promptStorage.setItem(...args)};c.itemizedPromptsLifecycle={closed:false};
    vm.createContext(c);
    let source=read('public/scripts/sync-edit-completion.js').replace('export const','const');
    for(const name of ['hasUnsupportedNormalRegex','createMessageEditCompletionCandidate','updateMessage','messageEditAuto','messageEditDone','messageEditDoneImpl','saveChatConditional','saveChatConditionalImpl']) source+='\n'+fn(script,name);
    source+='\n'+fn(reasoning,'completeReasoningEdit');
    // Nested original helper has one indentation level; normalize only for extraction.
    source+='\n'+fn(reasoning.replace(/^    /gm,''),'updateReasoningFromValue');
    source+='\n'+fn(read(baseline+'tokenizers.js'),'saveTokenCache');
    source+='\n'+fn(read('public/scripts/itemized-prompts.js'),'saveItemizedPrompts');
    source+='\n'+read(baseline+'stsync-save-scheduler.js').replace('export const','const');
    source+='\n coreSaveScheduler.enable({epoch:1,currentEpoch:()=>1}); globalThis.scheduler=coreSaveScheduler;';
    source+='\n globalThis.candidate=createMessageEditCompletionCandidate(); globalThis.gate=editCompletionGate;';
    vm.runInContext(source,c);return {c,log,message,run:()=>c.candidate.freezeAndComplete(c.div)};
}

// Existing generation VM must supply actual shared emitter/scheduler and UI bindings.
// This installs source functions, never replaces those generation dependencies.
export function installActualEditFunctions(c, { installReasoning = true, installStorage = false } = {}) {
    let source = read('public/scripts/sync-edit-completion.js').replace('export const', 'const');
    for (const name of ['saveCoreEventChat','createMessageEditCompletionCandidate','updateMessage','messageEditAuto','messageEditDone','messageEditDoneImpl']) source += '\n' + fn(script, name);
    if (installReasoning) {
        source += '\n' + fn(reasoning, 'completeReasoningEdit');
        source += '\n' + fn(reasoning.replace(/^    /gm, ''), 'updateReasoningFromValue');
    }
    if (installStorage) {
        for (const name of ['saveChatConditional','saveChatConditionalImpl']) source += '\n' + fn(script, name);
        source += '\n' + fn(read(baseline + 'tokenizers.js'), 'saveTokenCache');
        source += '\n' + fn(read('public/scripts/itemized-prompts.js'), 'saveItemizedPrompts');
    }
    source += '\n globalThis.editGate = editCompletionGate;';
    vm.runInContext(source, c);
    return c.createMessageEditCompletionCandidate();
}
