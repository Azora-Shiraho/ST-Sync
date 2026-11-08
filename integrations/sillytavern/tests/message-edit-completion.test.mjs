import test from 'node:test';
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
function setup({ failure, reasoningVisible=true, unknown=false }={}) {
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
    // Explicit ordinary-mode driver bindings; strict save awaits and failures remain real.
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
test('actual main Done waits reasoning + owned descendants + strict final server and caches',async()=>{
    const {c,log,message,run}=setup(); const p=run(); await sleep(2);
    assert.throws(()=>c.messageEditAuto(c.div),/frozen/); assert.equal(log.includes('server'),false);
    const result=await p;assert.equal(result.status,'saved'); assert.equal(result.fullApplication,false);
    assert.equal(message.mes,'new message');assert.equal(message.swipes[0],'new message');assert.equal(message.extra.reasoning,'new reasoning');
    assert.deepEqual(log.filter(x=>/child|server|token|prompt|CLICK/.test(x)),['edited-child','reasoning-child','updated-child','server','token','prompt','prompts-child']);
    assert.equal(c.this_edit_mes_id,undefined);assert.throws(()=>c.gate.assert(),/frozen/);
});
for(const failure of ['edited','reasoning','updated','server','throw-server','token','prompt','prompts','preflight']) test('failure stays closed: '+failure,async()=>{
    const {c,log,run}=setup({failure});await assert.rejects(run(), new RegExp(failure==='preflight'?'ready|open|frozen':failure==='throw-server'?'chat-save-failed':failure==='server'?'edit-chat-save-failed':failure));assert.throws(()=>c.gate.assert(),/frozen/);assert.equal(c.this_edit_mes_id,0);assert.equal(log.includes('show'),false);await assert.rejects(run(),/already-used/);
});
test('ordinary global event source rejects before model mutation',async()=>{const {message,run}=setup({unknown:true});await assert.rejects(run(),/not enabled/);assert.equal(message.mes,'old');});
test('active ordinary task rejects before mutation and no public owner bypass',async()=>{const {c,message,run}=setup();const release=c.gate.enter();await assert.rejects(run(),/in-flight/);release();assert.equal(message.mes,'old');assert.throws(()=>c.gate.assert({}),/owner-invalid/);});
test('no reasoning editor remains usable',async()=>{const {run,log}=setup({reasoningVisible:false});await run();assert.equal(log.includes('reasoning-child'),false);});
test('actual ordinary messageEditCancelImpl preserves visible reasoning cancel click',async()=>{
    const {c,log}=setup();
    c.chatElement={children:()=>({filter:()=>c.div})};
    vm.runInContext(fn(script,'messageEditCancelImpl'),c);
    await c.messageEditCancelImpl(0);
    assert.ok(log.includes('CLICK'));assert.equal(c.this_edit_mes_id,undefined);
});
function registerReasoning(c) {
    const handlers=new Map();c.document={};c.$=()=>({on:(event,selector,handler)=>handlers.set(selector,handler)});
    c.t=x=>x[0];c.Popup={show:{confirm:()=>new Promise(resolve=>{c.confirm=resolve;})}};
    vm.runInContext(fn(reasoning,'setReasoningEventHandlers'),c);c.setReasoningEventHandlers();return handlers;
}
test('actual reasoning delete awaiting confirmation blocks freeze',async()=>{
    const {c,message,run}=setup();const handlers=registerReasoning(c);
    const pending=handlers.get('.mes_reasoning_delete').call({}, {stopPropagation(){},preventDefault(){}});
    await assert.rejects(run(),/in-flight/);c.confirm(true);await assert.rejects(pending,/frozen/);
    assert.equal(message.extra.reasoning,'old reasoning');
});
test('actual reasoning add awaiting save blocks freeze',async()=>{
    const {c,run}=setup();c.div.find('.reasoning_edit_textarea').length=0;const handlers=registerReasoning(c);let resolve;
    c.saveChat=()=>new Promise(r=>{resolve=r;});
    const pending=handlers.get('.mes_edit_add_reasoning').call({});
    let error;pending.catch(e=>{error=e;});
    for(let i=0;i<20 && !resolve && !error;i++)await sleep(1);
    if(error)throw error;assert.ok(resolve,'server save began');
    await assert.rejects(run(),/in-flight/);resolve({schema:1,status:'saved',scope:'server-save-only'});await pending;
});
test('actual scheduler pending save drains before final message mutation',async()=>{
    const {c,log,message,run}=setup();
    c.scheduler.schedule('pending',null,()=>null,async()=>{assert.equal(message.mes,'old');await sleep(7);log.push('queued-save');return {schema:1,status:'saved',scope:'server-save-only'};},9999);
    await run();assert.ok(log.indexOf('queued-save')<log.indexOf('edited-child'));
});
test('failed queued save blocks edit before mutation',async()=>{
    const {c,message,run}=setup();c.scheduler.schedule('pending',null,()=>null,async()=>({schema:1,status:'failed',reason:'queued-failed',scope:'server-save-only'}),9999);
    await assert.rejects(run(),/queued-failed/);assert.equal(message.mes,'old');
});
test('mutable emitter emit method cannot replace actual owned dispatch',async()=>{const {c,run,log}=setup();c.eventSource.emit=async()=>{};await run();assert.ok(log.includes('updated-child'));});
test('changed chat identity after awaited descendant is rejected',async()=>{const {c,run}=setup();const p=run();await sleep(2);c.getCurrentChatId=()=> 'other';await assert.rejects(p,/context-changed/);});
test('forged success schema cannot finish strict edit',async()=>{const {c,run}=setup();c.saveChat=async()=>({status:'saved'});await assert.rejects(run(),/edit-chat-save-failed/);});
