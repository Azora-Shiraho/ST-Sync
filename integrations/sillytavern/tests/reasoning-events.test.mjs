import fs from 'node:fs';
import vm from 'node:vm';
import assert from 'node:assert/strict';
import test from 'node:test';
import { setup, deferred, script, region, root, prerequisiteRoot } from './helpers/reasoning-event-fixture.mjs';
test('actual parser, swipe mutation and strict request descendants complete together',async()=>{
 const h=setup(), gate=deferred(); h.c.compressRequest=async o=>{await gate.promise;return o;};
 const p=h.run();await Promise.resolve();assert.equal(h.requests.length,0);assert.equal(h.c.chat[0].mes,'answer');assert.equal(h.c.chat[0].swipe_info[0].extra.reasoning,'idea');
 gate.resolve();const result=await p;assert.equal(result.scope,'server-save-only');assert.equal(h.debounce,0);assert.equal(h.requests.length,1);assert.equal(JSON.parse(h.requests[0].options.body).chat[1].mes,'answer');
});
test('pending busy save then context change prevents new target serialization and fetch',async()=>{
 const h=setup(),gate=deferred();h.c.waitUntilCondition=()=>gate.promise;const p=h.run();await Promise.resolve();h.c.chatId='b';gate.resolve();await assert.rejects(p);assert.equal(h.requests.length,0);assert.equal(h.c.characters[0].date_last_chat,undefined);
});
test('context change during compression prevents request',async()=>{
 const h=setup(),gate=deferred();h.c.compressRequest=async o=>{await gate.promise;return o;};const p=h.run();await Promise.resolve();await Promise.resolve();h.c.chatId='b';gate.resolve();await assert.rejects(p);assert.equal(h.requests.length,0);
});
test('context change during response JSON never returns successful receipt',async()=>{
 const h=setup(),gate=deferred();h.c.fetch=async()=>({ok:true,json:()=>gate.promise});const p=h.run();await new Promise(r=>setImmediate(r));h.c.chatId='b';gate.resolve({ok:true});await assert.rejects(p);
});
for(const value of [null,undefined,false,{}, {ok:false}])test('falsy or unconfirmed JSON rejected '+JSON.stringify(value),async()=>{
 const h=setup();h.c.fetch=async()=>({ok:true,json:async()=>value});await assert.rejects(h.run(),/unconfirmed/);
});
for(const reason of [undefined,null,false,Error('network')])test('rejection stays failure '+String(reason),async()=>{
 const h=setup();h.c.fetch=async()=>{throw reason;};await assert.rejects(h.run(),/save-failed/);
});
test('owned scope failure before callback prevents mutation',()=>{const h=setup();h.scope.active=false;assert.throws(()=>h.run());assert.equal(h.c.chat[0].mes,'<think>idea</think>answer');});
test('late child cannot persist after scope revoked',async()=>{const h=setup();const p=h.run();h.scope.active=false;await assert.rejects(p);assert.equal(h.requests.length,0);});
for(const mode of ['group','api','rendered','regex','not-last'])test('unsupported '+mode+' refused before mutation',()=>{
 const h=setup();if(mode==='group')h.c.selected_group='g';if(mode==='api')h.c.main_api='openai';if(mode==='rendered')h.c.document.querySelector=()=>({});if(mode==='regex')h.c.extension_settings.disabledExtensions=[];if(mode==='not-last')h.c.chat.push({mes:'other'});
 assert.throws(()=>h.run(),/unsupported/);assert.equal(h.c.chat[0].mes,'<think>idea</think>answer');assert.equal(h.requests.length,0);
});
test('ENDED and STOPPED actual callbacks clear actual latest state and reject stale owner',()=>{
 const h=setup();for(const event of ['GENERATION_ENDED','GENERATION_STOPPED']){const p=new h.c.PromptReasoning();p.prefixIncomplete=true;p.prefixReasoningFormatted='<think>pending';assert.equal(h.c.PromptReasoning.getLatestPrefix(),'<think>pending');h.callbacks[event](h.scope);assert.equal(h.c.PromptReasoning.getLatestPrefix(),'');}
 const p=new h.c.PromptReasoning();p.prefixIncomplete=true;p.prefixReasoningFormatted='preserved';h.scope.active=false;assert.throws(()=>h.callbacks.GENERATION_STOPPED(h.scope));assert.equal(h.c.PromptReasoning.getLatestPrefix(),'preserved');
});
test('default callback still schedules debounce and updates existing DOM',()=>{const h=setup({owned:false});h.c.document.querySelector=()=>({});h.callbacks.MESSAGE_RECEIVED(0);assert.equal(h.debounce,1);assert.equal(h.updates,1);assert.equal(h.requests.length,0);});
test('auto_parse false is no-save no-mutation',()=>{const h=setup();h.c.power_user.reasoning.auto_parse=false;assert.equal(h.run(),undefined);assert.equal(h.c.chat[0].mes,'<think>idea</think>answer');assert.equal(h.debounce,0);});
test('strict save rejects nonfunction guard and group before writes',async()=>{const h=setup();assert.equal((await h.c.saveChatConditional({strict:true,assertContext:false})).status,'failed');h.c.selected_group='g';assert.equal((await h.c.saveChatConditional({strict:true,assertContext:()=>{}})).status,'failed');assert.equal(h.requests.length,0);});
test('owned parser no-change path does not create unsaved extra',()=>{const h=setup();h.c.chat[0]={mes:'plain'};assert.equal(h.run(),undefined);assert.equal(Object.hasOwn(h.c.chat[0],'extra'),false);});
test('HTTP error and invalid JSON fail actual save',async()=>{for(const jsonError of [false,true]){const h=setup();h.c.fetch=async()=>({ok:jsonError,json:async()=>{throw Error('invalid JSON');}});await assert.rejects(h.run());}});
test('ordinary strict save refusal stays failed through actual scheduler drain',async()=>{
 const source=fs.readFileSync(new URL('public/scripts/stsync-save-scheduler.js',prerequisiteRoot),'utf8');
 const {coreSaveScheduler:scheduler}=await import('data:text/javascript,'+encodeURIComponent(source)+'#'+Math.random());
 const h=setup(),gate=deferred();scheduler.enable({epoch:1,currentEpoch:()=>1});h.c.coreSaveScheduler=scheduler;
 const prior=scheduler.direct('a',()=> 'a',async()=>{await gate.promise;return {schema:1,status:'saved',scope:'server-save-only'};});await Promise.resolve();
 const result=await h.c.saveChatConditional({strict:true});assert.equal(result.status,'failed');assert.match(result.reason,/direct-save-during-save/);gate.resolve();await prior;scheduler.stop();assert.equal((await scheduler.drain()).status,'failed');assert.equal(h.requests.length,0);
});
test('guarded message-edit candidate rejects group at entry before mutation',async()=>{
 const source=region(script,'export function createMessageEditCompletionCandidate()','// Common code for message editor done');
 let mutated=false;const c={selected_group:'g',editCompletionGate:{create:(work,prepare)=>async(owner,div)=>work(owner,prepare(div))},messageEditDoneImpl:()=>{mutated=true;}};vm.createContext(c);vm.runInContext(source,c);
 await assert.rejects(c.createMessageEditCompletionCandidate()({},{}),/owned-edit-group-unsupported/);assert.equal(mutated,false);
});

test('disabled parser with persisted default extension settings has no writer branch',()=>{const h=setup();h.c.power_user.reasoning.auto_parse=false;h.c.extension_settings.disabledExtensions=[];h.c.document.querySelector=()=>({});h.c.chat[0].mes='普通固定回复';const before=JSON.stringify(h.c.chat);assert.equal(h.run(),undefined);assert.equal(JSON.stringify(h.c.chat),before);assert.equal(h.requests.length,0);assert.equal(h.debounce,0);assert.equal(h.updates,0);});
test('disabled parser still refuses an expired owned scope',()=>{const h=setup();h.c.power_user.reasoning.auto_parse=false;h.scope.active=false;assert.throws(()=>h.run(),/expired/);assert.equal(h.requests.length,0);});
