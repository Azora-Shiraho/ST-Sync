// Actual private startup wiring and six real candidate controllers, not a browser handshake.
import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { fixture as settingsFixture } from './helpers/settings-backup-fixture.mjs';
import { chatBackupFixture, deferred, tick } from './helpers/chat-backup-fixture.mjs';
import { fixture as statsFixture } from './helpers/stats-fixture.mjs';
import { fixture as characterFixture } from './helpers/character-disk-fixture.mjs';
import { groupWorldFixture } from './helpers/group-world-fixture.mjs';
const tree = process.env.STSYNC_PATCHED_TREE;
if (!tree) throw new Error('Missing actual patched tree');
const { CandidatePageFence } = await import(pathToFileURL(path.join(tree, 'src/stsync/page-fence.mjs')));
const { createScopedServerDrain } = await import(pathToFileURL(path.join(tree, 'src/stsync/server-drain-coordinator.mjs')));
const source = fs.readFileSync(path.join(tree, 'src/server-main.js'), 'utf8');
async function fixture(t) {
    // Failure intentionally rejects before every server write settles. Capture the
    // actual participant promises, not just the coordinator's deadline race, and
    // finish them before removing isolated directories.
    const cleanup=[], serverWork=[];
    const owner=t;t={after:fn=>cleanup.push(fn)};
    owner.after(async()=>{
        await Promise.allSettled(serverWork);
        for(const dispose of cleanup)await dispose();
    });
    const trackedCoordinator=({pageFence,bindings})=>createScopedServerDrain({pageFence,
        bindings:Object.fromEntries(Object.entries(bindings).map(([name,binding])=>{
            const controller={};
            for(const method of ['stop','drain','stopAndDrain'])if(typeof binding.controller[method]==='function') {
                controller[method]=(...args)=>{
                    const result=binding.controller[method](...args);
                    if(method!=='stop')serverWork.push(Promise.resolve(result));
                    return result;
                };
            }
            return [name,{...binding,controller}];
        }))});
    const settings = await settingsFixture(t);
    const chats = await chatBackupFixture(t, { enabled: false });
    const stats = await statsFixture(t, false);
    const characters = await characterFixture(t, { realStorage: true });
    const groups = await groupWorldFixture(t, { enabled: false });
    const worlds = await groupWorldFixture(t, { name: 'worldinfo', enabled: false });
    const start = source.indexOf('const stsyncScopedDrainEnabled =');
    const end = source.indexOf('const app = express();', start);
    assert.ok(start >= 0 && end > start);
    const context = vm.createContext({
        process: { env: { STSYNC_OFFLINE_SCOPED_DRAIN: '1' } }, CandidatePageFence, createScopedServerDrain:trackedCoordinator,
        enableStatsDrain: stats.ns.enableStatsDrain,
        enableSettingsBackupLifecycle: settings.api.enableSettingsBackupLifecycle,
        enableChatBackupLifecycle: chats.ns.enableChatBackupLifecycle,
        diskCache: characters.diskCache,
        enableGroupWriteLifecycle: groups.ns.enableGroupWriteLifecycle,
        enableWorldInfoWriteLifecycle: worlds.ns.enableWorldInfoWriteLifecycle,
    });
    vm.runInContext(source.slice(start, end), context);
    const coordinator = vm.runInContext('stsyncScopedServerDrain', context);
    const pageFence = vm.runInContext('stsyncPageFence', context);
    return { settings, chats, stats, characters, groups, worlds, coordinator, pageFence };
}


import { createScopedBrowserParticipant, createScopedContinuityController } from '../src/scoped-continuity-controller.mjs';
import { actualEditFixture } from './helpers/actual-edit-fixture.mjs';
async function browserFixture(f, options = {}) {
    const h = actualEditFixture();
    const {c, log} = h;
    const scheduler=c.scheduler, editGate=c.gate;
    const { createGenerationOwnership } = await import(pathToFileURL(path.join(tree, 'public/scripts/stsync-generation-ownership.js')));
    const { controller: generation } = createGenerationOwnership();
    const documentIdentity = Object.freeze({}); let current = documentIdentity;
    const save=c.saveChat;
    c.saveChat=async args=>{
        log.push('final-start');
        assert.equal(f.pageFence.diagnostic.state, 'open');
        await options.final?.();
        const result=await save(args);
        log.push('final-end');
        return result;
    };
    const browser = createScopedBrowserParticipant({scheduler, generation, edit:c.candidate, editRoot:c.div, documentIdentity,
        currentDocument:()=>current, assertEventsReady(){options.ready?.();},
        abortEvents(){},drainEvents:async()=>({schema:1,scope:'shared-core-events-only',productionEligible:false,fullStateComplete:false})});
    return {browser,scheduler,generation,editGate,log,stale:()=>{current={};},c};
}
async function setup(t, options) {
    const f = await fixture(t);
    await f.settings.api.init(); await f.stats.ns.init(); await f.characters.read();
    const b = await browserFixture(f, options);
    const controller = createScopedContinuityController({browser:b.browser,server:f.coordinator});
    return {f,b,controller};
}

test('real scheduler, edit gate and generation ownership precede actual six-domain shutdown', async t => {
    const {f,b,controller} = await setup(t);
    const block = deferred();
    const generating = b.generation.run(async () => {await block.promise; b.log.push('generation-end');});
    b.scheduler.schedule('settings', 'a', () => 'a', async () => {
        assert.equal(f.pageFence.diagnostic.state, 'open'); b.log.push('scheduled');
        f.settings.request('/save', {final:'scheduled'});
        return {schema:1,status:'saved',scope:'server-save-only'};
    }, 100000);
    const pending = controller.run(); await tick();
    assert.throws(() => b.editGate.assert(), /frozen/);
    await assert.rejects(b.generation.run(() => {}), /closed/);
    assert.equal(f.pageFence.diagnostic.state, 'open'); assert.equal(b.log.includes('final-start'),false);
    block.resolve(); await generating;
    const receipt = await pending;
    assert.deepEqual(b.log.filter(x=>['generation-end','scheduled','final-start','final-end'].includes(x)), ['generation-end','scheduled','final-start','final-end']);
    assert.equal(f.pageFence.diagnostic.state, 'closed'); assert.equal(f.coordinator.state, 'drained');
    assert.equal(b.c.chat[0].mes,'new message');
    assert.equal(receipt.exportReady,false); assert.equal(receipt.productionEligible,false);
    assert.equal(controller.accepts(receipt),true); assert.equal(controller.accepts({...receipt}),false);
    assert.equal(b.browser.accepts({scope:'local-browser-prerequisites',productionEligible:false}),false);
    assert.equal(controller.run(),pending); assert.equal(controller.resume,undefined);
});

test('stale identity rejects final export and shuts server despite browser failure', async t => {
    const {f,b,controller}=await setup(t); b.stale();
    await assert.rejects(controller.run(), /Browser freeze failed/); await tick();
    assert.equal(f.pageFence.diagnostic.state,'closed'); assert.equal(controller.state,'failed');
    assert.equal(b.log.includes('final-start'),false); assert.throws(()=>b.editGate.assert(),/frozen/);
});

test('timeout and cancellation stay terminal after accepted late generation finishes', async t => {
    for (const cancel of [false,true]) {
        const {f,b,controller}=await setup(t); const block=deferred();
        const generation=b.generation.run(async()=>block.promise); const ac=new AbortController();
        const pending=controller.run({timeoutMs:cancel?500:15,signal:ac.signal});
        await tick(); if(cancel)ac.abort();
        await assert.rejects(pending,/cancelled|deadline|timeout/); await tick();
        assert.equal(f.pageFence.diagnostic.state,'closed'); assert.equal(controller.state,'failed');
        block.resolve(); await generation.catch(()=>{}); await tick();
        assert.equal(controller.state,'failed'); assert.equal(b.log.includes('final-start'),false);
    }
});

test('falsy final-save failure cannot produce a scoped success or reopen writers', async t => {
    const {f,b,controller}=await setup(t,{final:async()=>{throw undefined;}});
    await assert.rejects(controller.run()); await tick();
    assert.equal(f.pageFence.diagnostic.state,'closed'); assert.equal(controller.state,'failed');
    assert.equal(b.browser.state,'failed'); assert.equal(controller.accepts({}),false);
});

test('invalid budgets are rejected before touching actual admissions',async t=>{
    const {f,b,controller}=await setup(t);
    assert.throws(()=>controller.run({timeoutMs:0}),/Invalid/);
    assert.equal(controller.state,'open'); assert.equal(f.pageFence.diagnostic.state,'open');
    b.editGate.assert(); await controller.run();
});

test('server page fence refuses both old-document requests after close and tickets from another process',async t=>{
    const {f,controller}=await setup(t);
    const request={user:{profile:{handle:'alice'}},session:{}};
    const html=f.pageFence.renderDocument(request,'<html><head></head></html>');
    const token=html.match(/content="([^"]+)"/)[1];
    request.headers={'x-stsync-page':token};
    const status=[];let admitted=0;
    const response={status(code){status.push(code);return this;},json(){}};
    f.pageFence.middleware(request,response,()=>{admitted++;}); assert.equal(admitted,1);
    await controller.run();
    f.pageFence.middleware(request,response,()=>{admitted++;});
    new CandidatePageFence().middleware(request,response,()=>{admitted++;});
    assert.equal(admitted,1); assert.deepEqual(status,[423,409]);
});

test('cancellation while final work is running cannot accept its late receipt',async t=>{
    const block=deferred();const started=deferred();
    const {f,b,controller}=await setup(t,{final:async()=>{started.resolve();await block.promise;}});
    const ac=new AbortController();const pending=controller.run({signal:ac.signal});
    await started.promise;ac.abort();await assert.rejects(pending,/cancelled/);await tick();
    assert.equal(f.pageFence.diagnostic.state,'closed');
    block.resolve();await tick();await tick();
    assert.equal(controller.state,'failed');assert.equal(b.browser.state,'failed');
    assert.equal(controller.accepts({}),false);
});

test('participant methods are captured and all browser admissions close synchronously',async t=>{
    const {f,b}=await setup(t);
    const server={stopAndDrain:f.coordinator.stopAndDrain};
    const controller=createScopedContinuityController({browser:b.browser,server});
    server.stopAndDrain=()=>assert.fail('replacement');
    const pending=controller.run();
    assert.throws(()=>b.editGate.assert(),/frozen/);
    assert.equal(b.browser.state,'frozen'); assert.equal(f.pageFence.diagnostic.state,'open');
    await pending;
});


test('elapsed deadlines are checked even before the timer gets an event-loop turn',async t=>{
    const realNow=Date.now;
    let offset=0;
    Date.now=()=>realNow()+offset;
    t.after(()=>{Date.now=realNow;});
    for(const phase of ['freeze','final','server']) {
        offset=0;
        const hooks=phase==='freeze'?{ready:()=>{offset+=10000;}}
            :phase==='final'?{final:async()=>{offset+=10000;}}:{};
        const {f,b}=await setup(t,hooks);
        const server=phase==='server'?{async stopAndDrain(options){
            const result=await f.coordinator.stopAndDrain(options);offset+=10000;return result;
        }}:f.coordinator;
        const controller=createScopedContinuityController({browser:b.browser,server});
        await assert.rejects(controller.run({timeoutMs:5000}),/deadline/);
        await tick();
        assert.equal(controller.state,'failed',phase);
        assert.equal(controller.accepts({}),false);
        assert.equal(f.pageFence.diagnostic.state,'closed');
        if(phase==='freeze')assert.equal(b.log.includes('final-start'),false);
    }
});

test('first falsy browser failure survives a later abort and late completion',async t=>{
    for(const reason of [undefined,null,false,0,'']) {
        const block=deferred();const started=deferred();
        const {b,controller}=await setup(t,{final:async()=>{started.resolve();await block.promise;}});
        const pending=controller.run();
        await started.promise;
        b.browser.abort(reason);
        b.browser.abort(new Error('later-error-must-not-replace-first'));
        block.resolve();
        let rejected=false;
        await pending.then(()=>assert.fail('unexpected success'),error=>{rejected=true;assert.equal(error,reason);});
        assert.equal(rejected,true);assert.equal(controller.state,'failed');
        await b.browser.drain({timeoutMs:100}).then(()=>assert.fail('unexpected drain'),error=>assert.equal(error,reason));
    }
});

import { generationListenersFixture } from './helpers/generation-listeners-fixture.mjs';
import { installJointEdit } from './helpers/joint-edit-fixture.mjs';
function fSettingsSave(f,body){const {response}=f.settings.request('/save',body);assert.equal(response.code,200);}
async function jointSetup(t,options={}) {
 const f=await fixture(t);await f.settings.api.init();await f.stats.ns.init();await f.characters.read();
 const log=[];
 const h=await generationListenersFixture(t,{generationBody:{choices:[{text:'answer'}]},...options,
  request:async(url,request,c)=>{
   assert.equal(f.pageFence.diagnostic.state,'open','real browser persistence precedes server shutdown');
   await options.request?.(url,request,c);
   if(url==='/api/chats/save') {
    const rows=JSON.parse(request.body).chat;
    await f.chats.ns.trySaveChat(rows,f.chats.filePath,false,'user','card',f.chats.backupDirectory);
    log.push(['chat',rows.at(-1).mes]);
   }
  }});
 h.c.power_user.reasoning.auto_parse=false;
 h.c.chat.push({mes:'before edit',name:'Character',is_user:false,extra:{},swipe_id:0,swipes:['before edit']});
 const e=installJointEdit(h),identity={};let current=identity;
 const b=createScopedBrowserParticipant({scheduler:e.scheduler,generation:h.c.authority.controller,
  edit:e.candidate,editRoot:e.root,documentIdentity:identity,currentDocument:()=>current,
  drainEvents:h.drainCoreGenerationEvents,abortEvents:h.profile.abortCoreGenerationEvents,
  assertEventsReady:()=>h.profile.requireCoreProfileReady(h.eventSource,[h.event_types.MESSAGE_EDITED,h.event_types.MESSAGE_UPDATED])});
 const controller=createScopedContinuityController({browser:b,server:f.coordinator});
 return {f,h,e,b,controller,log,stale:()=>{current={};}};
}
test('actual normal Generate, staged message edit and shared real callbacks precede six server drains',async t=>{
 const blocked=deferred(),entered=deferred();
 const j=await jointSetup(t,{request:async url=>{if(url==='/api/backends/text-completions/generate'){entered.resolve();await blocked.promise;}}});
 const generating=j.h.run();await entered.promise;
 j.e.scheduler.schedule('settings-final','chat',()=> 'chat',async()=>{
  assert.equal(j.h.c.chat[0].mes,'before edit');
  assert.equal(j.h.c.chat.at(-1).mes,'answer');
  fSettingsSave(j.f,{phase:'after-generation-before-edit'});
  return {schema:1,status:'saved',scope:'server-save-only'};
 },100000);
 const pending=j.controller.run();
 assert.throws(()=>j.e.gate.assert(),/frozen/);
 assert.equal(j.h.c.chat[0].mes,'before edit');
 assert.equal(j.f.pageFence.diagnostic.state,'open');
 blocked.resolve();await j.h.settle(generating);const result=await j.h.settle(pending);
 assert.equal(j.h.c.chat[0].mes,'edited actual message');
 const rows=fs.readFileSync(j.f.chats.filePath,'utf8').trim().split('\n').map(line=>JSON.parse(line));
 assert.equal(rows[1].mes,'edited actual message');assert.equal(rows.at(-1).mes,'answer');
 assert.equal(j.f.pageFence.diagnostic.state,'closed');assert.equal(j.f.coordinator.state,'drained');
 assert.equal(result.exportReady,false);assert.equal(result.fullApplicationConsistency,false);assert.equal(result.productionEligible,false);
 assert.equal(j.controller.accepts(result),true);assert.equal(j.controller.accepts({...result}),false);
 assert.throws(()=>j.e.candidate.assertCompleted({...result}),/receipt/);
 await assert.rejects(j.h.eventSource.emit(j.h.event_types.MESSAGE_EDITED,0),/closed|open/);
});

test('failure closing one root still synchronously attempts every browser admission',async()=>{
 const calls=[];const boom=Error('stop failed');
 const browser=createScopedBrowserParticipant({
  scheduler:{stop(){calls.push('scheduler');throw boom;},drain(){}},
  generation:{stop(){calls.push('generation');throw boom;},drain(){}},
  edit:{freeze(){calls.push('edit');},complete(){},cancel(){calls.push('cancel');},assertCompleted(){}},
  abortEvents(){calls.push('event-abort');},drainEvents(){calls.push('event-close');},assertEventsReady(){calls.push('events');},documentIdentity:boom,currentDocument:()=>boom});
 assert.throws(()=>browser.freeze(),/Browser freeze failed/);
 assert.deepEqual(calls,['generation','scheduler','edit','events','cancel','event-abort','event-close']);assert.equal(browser.state,'failed');
});

for(const phase of ['generation','final-cache'])test(`actual joint cancellation during ${phase} cannot accept late completion`,async t=>{
 const blocked=deferred(),entered=deferred();let tokenWrites=0;
 const j=await jointSetup(t,{
  request:async url=>{if(phase==='generation'&&url==='/api/backends/text-completions/generate'){entered.resolve();await blocked.promise;}},
  tokenStore:async()=>{tokenWrites++;if(phase==='final-cache'&&tokenWrites===2){entered.resolve();await blocked.promise;}},
 });
 const generating=j.h.run();generating.catch(()=>{});
 if(phase==='generation')await entered.promise;
 else await j.h.settle(generating);
 const ac=new AbortController(),pending=j.controller.run({signal:ac.signal});pending.catch(()=>{});
 if(phase==='final-cache') {
  for(let n=0;n<80&&tokenWrites<2;n++)await j.h.tick();
  assert.equal(tokenWrites,2);
 }
 ac.abort();await assert.rejects(pending,/cancelled/);await tick();
 const promptWrites=j.h.stores.filter(([kind])=>kind==='prompts').length;
 blocked.resolve();await j.h.settle(generating).catch(()=>{});for(let n=0;n<10;n++)await j.h.tick();
 assert.equal(j.controller.state,'failed');assert.equal(j.b.state,'failed');assert.equal(j.controller.accepts({}),false);
 assert.equal(j.f.pageFence.diagnostic.state,'closed');
 assert.equal(j.h.stores.filter(([kind])=>kind==='prompts').length,promptWrites,'late cache completion cannot start the next cache write');
 assert.throws(()=>j.e.gate.assert(),/frozen/);
});

test('actual shared edit descendant failure prevents final save and closes six server domains',async t=>{
 const j=await jointSetup(t);await j.h.settle(j.h.run());
 // Actual owned logprobs timer rejects at its DOM query boundary after model edit.
 j.h.logprobs.c.$=()=>{throw Error('edit-render-failed');};
 const count=j.log.length;
 await assert.rejects(j.h.settle(j.controller.run()),/edit-render-failed/);await tick();
 assert.equal(j.controller.state,'failed');assert.equal(j.f.pageFence.diagnostic.state,'closed');
 assert.equal(j.log.length,count,'no final HTTP save after failed edit descendant');
});

test('accepted actual Generate reasoning save survives closed ordinary scheduler without a forged bypass',async t=>{
 const blocked=deferred(),entered=deferred();
 const j=await jointSetup(t,{generationBody:{choices:[{text:'<think>idea</think>answer'}]},
  request:async url=>{if(url==='/api/backends/text-completions/generate'){entered.resolve();await blocked.promise;}}});
 j.h.c.power_user.reasoning.auto_parse=true;
 const generating=j.h.run();await entered.promise;
 j.e.scheduler.stop();j.h.c.authority.controller.stop();
 blocked.resolve();await j.h.settle(generating);
 assert.equal(j.h.c.chat.at(-1).extra.reasoning,'idea');
 assert.equal(j.h.c.chat.at(-1).mes,'answer');
 await assert.rejects(j.h.c.saveCoreEventChat({assertContext(){}},{strict:true}),/scope|owner/);
 assert.equal((await j.h.c.saveChatConditional({strict:true})).status,'failed');
 await j.h.c.authority.controller.drain();await j.h.drainCoreGenerationEvents();
 await j.f.coordinator.stopAndDrain();
});

test('controller cancellation synchronously revokes pending actual edit DOM timer scope',async t=>{
 const j=await jointSetup(t);await j.h.settle(j.h.run());
 const managerBefore=j.h.manager.counters.scheduled, logprobsBefore=j.h.logprobs.counters.scheduled;
 const ac=new AbortController(),pending=j.controller.run({signal:ac.signal});pending.catch(()=>{});
 for(let n=0;n<80&&j.h.manager.counters.scheduled===managerBefore;n++)await tick();
 assert.equal(j.h.manager.counters.scheduled,managerBefore+1);
 await j.h.manager.tick();
 for(let n=0;n<80&&j.h.logprobs.counters.scheduled===logprobsBefore;n++)await tick();
 assert.equal(j.h.logprobs.counters.scheduled,logprobsBefore+1);
 const queries=j.h.logprobs.counters.uiVisibilityChecks;
 ac.abort();await assert.rejects(pending,/cancelled/);
 // Flush without waiting for any event-profile timeout to expire.
 await j.h.logprobs.tick();await tick();
 assert.equal(j.h.logprobs.counters.uiVisibilityChecks,queries);
 assert.equal(j.controller.state,'failed');assert.equal(j.b.state,'failed');
});
