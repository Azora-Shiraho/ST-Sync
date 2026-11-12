import { accessLogFixture } from './helpers/access-log-fixture.mjs';
// Actual private startup wiring and nine real candidate controllers, not a browser handshake.
import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import {EventEmitter} from 'node:events';
import {PassThrough} from 'node:stream';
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
const { ACCESS_LOG_SCOPE } = await import(pathToFileURL(path.join(tree, 'src/stsync/access-log-lifecycle.mjs')));
const { createHeartbeatLifecycle, HEARTBEAT_SCOPE } = await import(pathToFileURL(path.join(tree, 'src/stsync/heartbeat-lifecycle.mjs')));
const {createCharacterUploadLifecycle, bindCharacterUploadOperation, UPLOAD_SCOPE} = await import(pathToFileURL(path.join(tree, 'src/stsync/character-upload-lifecycle.mjs')));
// Explicit unused multipart parser boundary. These tests exercise real lifecycle construction/drain, not parsing.
const multer = () => ({single:()=>()=>{throw Error('Multipart parser not provisioned in this fixture');}});
const source = fs.readFileSync(path.join(tree, 'src/server-main.js'), 'utf8');
async function fixture(t, options={}) {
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
    const accessLog = await accessLogFixture({enabled:false});
    const settings = await settingsFixture(t);
    const chats = await chatBackupFixture(t, { enabled: false });
    const stats = await statsFixture(t, false);
    const characters = await characterFixture(t, { realStorage: true });
    const groups = await groupWorldFixture(t, { enabled: false });
    const worlds = await groupWorldFixture(t, { name: 'worldinfo', enabled: false });
    // Execute the real disabled control flag, without constructing its unrelated transport.
    const start = source.indexOf('const stsyncCommandEnabled =');
    const end = source.indexOf('// Select only after the isolated command profile', start);
    assert.ok(start >= 0 && end > start);
    const context = vm.createContext({
        createPinnedScopedCommandControl() { assert.fail('Disabled command boundary must not construct a transport'); },
        // Explicit pinned-dependency verification boundary; parser contract is tested separately.
        bindPinnedUploadDependency:value=>value,stsyncCreateRequire:()=>({}),
        enableAccessLogLifecycle:accessLog.api.enableAccessLogLifecycle, ACCESS_LOG_SCOPE, createHeartbeatLifecycle, HEARTBEAT_SCOPE, path, cliArgs:{dataRoot:characters.dir,heartbeatInterval:0}, UPLOADS_DIRECTORY:'uploads', multer:options.multer??multer, createCharacterUploadLifecycle, UPLOAD_SCOPE,
        process: { env: { STSYNC_OFFLINE_SCOPED_DRAIN: '1' } }, CandidatePageFence, createScopedServerDrain:trackedCoordinator,
        enableStatsDrain: stats.ns.enableStatsDrain,
        enableSettingsBackupLifecycle: settings.api.enableSettingsBackupLifecycle,
        enableChatBackupLifecycle: chats.ns.enableChatBackupLifecycle,
        diskCache: characters.diskCache,
        enableGroupWriteLifecycle: groups.ns.enableGroupWriteLifecycle,
        enableWorldInfoWriteLifecycle: worlds.ns.enableWorldInfoWriteLifecycle,
    });
    vm.runInContext(source.slice(start, end).replaceAll('import.meta.url',JSON.stringify(pathToFileURL(path.join(tree,'src/server-main.js')).href)), context);
    assert.equal(vm.runInContext('stsyncControlEnabled', context), false);
    assert.equal(vm.runInContext('stsyncCommandEnabled', context), false);
    assert.equal(vm.runInContext('stsyncCommand', context), null);
    // The complete postSetupTasks host is covered separately; this fixture starts the real disabled heartbeat participant.
    vm.runInContext('stsyncHeartbeatDrain.start()', context);
    // Actual migration function with explicit absent-source filesystem boundary.
    accessLog.api.migrateAccessLog();
    const coordinator = vm.runInContext('stsyncScopedServerDrain', context);
    const pageFence = vm.runInContext('stsyncPageFence', context);
    return { settings, chats, stats, characters, groups, worlds, coordinator, pageFence, uploads:vm.runInContext('stsyncUploadDrain',context) };
}


import { createScopedBrowserParticipant, createScopedContinuityController } from '../src/scoped-continuity-controller.mjs';
import { actualEditFixture } from './helpers/actual-edit-fixture.mjs';
// Explicit low-level composition doubles. Actual joint tests below use real modules.
function lowLevelClosureDoubles(calls=[]) {
 const receipt={};let cached,drafted,accounted,cored;
 return {coreStorageParticipant:{stop(){calls.push('core-storage');},abort(){calls.push('core-storage-abort');},drain(){return cored={schema:1,scope:'fixed-core-storage-only',productionEligible:false,fullStateComplete:false,exportReady:false};},assertCompleted:r=>assert.equal(r,cored)},accountStorageParticipant:{stop(){calls.push('account');},abort(){calls.push('account-abort');},async drain(){return accounted={schema:1,scope:'account-storage-settings-only',productionEligible:false,fullStateComplete:false,exportReady:false};},assertCompleted:r=>assert.equal(r,accounted)},draftStorageParticipant:{stop(){calls.push('draft');},abort(){calls.push('draft-abort');},async drain(){return drafted={schema:1,scope:'composer-localStorage-only',productionEligible:false,fullStateComplete:false,exportReady:false};},assertCompleted:r=>assert.equal(r,drafted)},inputFence:{freeze(){calls.push('input');return receipt;},assertFrozen(){return receipt;},accepts:r=>r===receipt,abort(){calls.push('input-abort');}},
 browserCacheParticipant:{stop(){calls.push('cache');},abort(){calls.push('cache-abort');},async drain(){return cached={schema:1,scope:'token-and-itemized-cache-only',productionEligible:false,fullStateComplete:false};},assertCompleted:r=>assert.equal(r,cached)}};
}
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
    const browser = createScopedBrowserParticipant({...lowLevelClosureDoubles(),scheduler, generation, edit:c.candidate, editRoot:c.div, documentIdentity,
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

test('real scheduler, edit gate and generation ownership precede actual nine-domain shutdown', async t => {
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
import { installJointAccount } from './helpers/joint-account-fixture.mjs';
import { installJointEdit } from './helpers/joint-edit-fixture.mjs';
function fSettingsSave(f,body){const {response}=f.settings.request('/save',body);assert.equal(response.code,200);}
async function jointSetup(t,options={}) {
 const f=await fixture(t,options);await f.settings.api.init();await f.stats.ns.init();await f.characters.read();
 const log=[];
 const h=await generationListenersFixture(t,{generationBody:{choices:[{text:'answer'}]},...options,
  request:async(url,request,c)=>{
   assert.equal(f.pageFence.diagnostic.state,'open','real browser persistence precedes server shutdown');
   await options.request?.(url,request,c);
   if(url==='/api/settings/save') fSettingsSave(f,JSON.parse(request.body));
   if(url==='/api/chats/save') {
    const rows=JSON.parse(request.body).chat;
    await f.chats.ns.trySaveChat(rows,f.chats.filePath,false,'user','card',f.chats.backupDirectory);
    log.push(['chat',rows.at(-1).mes]);
   }
  }});
 h.c.power_user.reasoning.auto_parse=false;
 h.c.chat.push({mes:'before edit',name:'Character',is_user:false,extra:{},swipe_id:0,swipes:['before edit']});
 const e=installJointEdit(h),identity={};let current=identity;
 installJointAccount(h);
 const b=createScopedBrowserParticipant({coreStorageParticipant:h.coreStorageParticipant,accountStorageParticipant:h.accountStorageParticipant,inputFence:h.inputFence,browserCacheParticipant:h.browserCacheParticipant,draftStorageParticipant:h.draftStorageParticipant,scheduler:e.scheduler,generation:h.c.authority.controller,
  edit:e.candidate,editRoot:e.root,documentIdentity:identity,currentDocument:()=>current,
  drainEvents:h.drainCoreGenerationEvents,abortEvents:h.profile.abortCoreGenerationEvents,
  assertEventsReady:()=>h.profile.requireCoreProfileReady(h.eventSource,[h.event_types.MESSAGE_EDITED,h.event_types.MESSAGE_UPDATED])});
 const controller=createScopedContinuityController({browser:b,server:f.coordinator});
 return {f,h,e,b,controller,log,stale:()=>{current={};}};
}
test('actual normal Generate, staged message edit and shared real callbacks precede nine server drains',async t=>{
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
 const browser=createScopedBrowserParticipant({...lowLevelClosureDoubles(calls),
  scheduler:{stop(){calls.push('scheduler');throw boom;},drain(){}},
  generation:{stop(){calls.push('generation');throw boom;},drain(){}},
  edit:{freeze(){calls.push('edit');},complete(){},cancel(){calls.push('cancel');},assertCompleted(){}},
  abortEvents(){calls.push('event-abort');},drainEvents(){calls.push('event-close');},assertEventsReady(){calls.push('events');},documentIdentity:boom,currentDocument:()=>boom});
 assert.throws(()=>browser.freeze(),/Browser freeze failed/);
 assert.deepEqual(calls,['input','generation','core-storage','account','scheduler','edit','cache','draft','events','input-abort','cache-abort','draft-abort','account-abort','core-storage-abort','cancel','event-abort','event-close']);assert.equal(browser.state,'failed');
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

test('actual shared edit descendant failure prevents final save and closes nine server domains',async t=>{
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

test('real native input capture closes synchronously before any other admission, including inert reentry',async t=>{
 const j=await jointSetup(t);await j.h.settle(j.h.run());const seen=[];let inert=false;
 assert.deepEqual(j.h.dispatchNativeInput(),{prevented:false,stopped:false});
 Object.defineProperty(j.h.domDouble.body,'inert',{get:()=>inert,set:value=>{
  seen.push(j.h.dispatchNativeInput('beforeinput'));
  j.e.gate.assert(); // Input closure is first, before edit admission is frozen.
  inert=value;
 }});
 const pending=j.controller.run();
 assert.deepEqual(seen,[{prevented:true,stopped:true}]);
 assert.deepEqual(j.h.dispatchNativeInput('keydown'),{prevented:true,stopped:true});
 await j.h.settle(pending);
 const proof=j.h.inputFence.assertFrozen();
 assert.equal(j.h.inputFence.accepts(proof),true);assert.equal(j.h.inputFence.accepts({...proof}),false);
 assert.throws(()=>j.h.browserCacheParticipant.assertCompleted({schema:1}),/receipt/);
});

test('actual ordinary cache write remains tracked until storage drain last, with server still open',async t=>{
 const blocked=deferred(),entered=deferred();let writes=0,armed=false;
 const j=await jointSetup(t,{tokenStore:async()=>{if(armed&&++writes===1){entered.resolve();await blocked.promise;}}});
 await j.h.settle(j.h.run());armed=true;
 const ordinary=j.h.c.saveTokenCache({strict:true});await entered.promise;
 const pending=j.controller.run();let done=false;pending.then(()=>{done=true;});
 for(let n=0;n<30;n++)await j.h.tick();
 assert.equal(j.h.c.chat[0].mes,'edited actual message');
 assert.equal(done,false);assert.equal(j.f.pageFence.diagnostic.state,'open');
 await assert.rejects(j.h.c.saveTokenCache({strict:true}),/admission-closed/);
 await assert.rejects(j.h.c.promptWriter.clear(),/admission-closed|already-drained/);
 blocked.resolve();await ordinary;await j.h.settle(pending);
 assert.equal(j.f.pageFence.diagnostic.state,'closed');
});

for(const defect of ['stale-input','cache-driver-failure'])test(`actual ${defect} fails closed across all browser authorities`,async t=>{
 const blocked=deferred(),entered=deferred();let armed=false;
 const j=await jointSetup(t,{tokenStore:async()=>{if(armed){entered.resolve();await blocked.promise;}}});
 await j.h.settle(j.h.run());armed=true;
 const pending=j.controller.run();pending.catch(()=>{});
 for(let n=0;n<80&&j.h.stores.length<3;n++)await j.h.tick();
 await entered.promise;
 if(defect==='stale-input')j.h.domDouble.doc.body={};
 if(defect==='cache-driver-failure')blocked.reject(Error('actual-driver-failed'));else blocked.resolve();
 await assert.rejects(j.h.settle(pending),/stale|driver-failed/);await tick();
 assert.equal(j.b.state,'failed');assert.equal(j.controller.state,'failed');
 assert.deepEqual(j.h.dispatchNativeInput('paste'),{prevented:true,stopped:true});
 await assert.rejects(j.h.c.saveTokenCache({strict:true}));
 await assert.rejects(j.h.c.promptWriter.clear());
 assert.throws(()=>j.e.gate.assert(),/frozen/);
 assert.equal(j.f.pageFence.diagnostic.state,'closed');
});

test('actual cache participant receipt clone cannot substitute for its private completion',async t=>{
 const j=await jointSetup(t),cache=j.h.browserCacheParticipant;await j.h.settle(j.h.run());
 const b=createScopedBrowserParticipant({coreStorageParticipant:j.h.coreStorageParticipant,accountStorageParticipant:j.h.accountStorageParticipant,inputFence:j.h.inputFence,draftStorageParticipant:j.h.draftStorageParticipant,
  browserCacheParticipant:{stop:cache.stop,abort:cache.abort,assertCompleted:cache.assertCompleted,async drain(options){return {...await cache.drain(options)};}},
  scheduler:j.e.scheduler,generation:j.h.c.authority.controller,edit:j.e.candidate,editRoot:j.e.root,
  documentIdentity:j.h.domDouble.doc,currentDocument:()=>j.h.domDouble.doc,
  assertEventsReady:()=>{},drainEvents:j.h.drainCoreGenerationEvents,abortEvents:j.h.profile.abortCoreGenerationEvents});
 const controller=createScopedContinuityController({browser:b,server:j.f.coordinator});
 await assert.rejects(j.h.settle(controller.run()),/cache-receipt/);await tick();
 assert.equal(controller.state,'failed');assert.equal(j.f.pageFence.diagnostic.state,'closed');
});

test('server failure revokes already-drained real browser receipts and never reopens input',async t=>{
 const j=await jointSetup(t);await j.h.settle(j.h.run());
 const controller=createScopedContinuityController({browser:j.b,server:{async stopAndDrain(options){
  await j.f.coordinator.stopAndDrain(options);throw Error('server-final-failure');
 }}});
 await assert.rejects(j.h.settle(controller.run()),/server-final-failure/);
 assert.equal(j.b.state,'failed');assert.throws(()=>j.h.inputFence.assertFrozen(),/server-final-failure/);
 await assert.rejects(j.h.browserCacheParticipant.drain({timeoutMs:100}),/server-final-failure/);
 assert.deepEqual(j.h.dispatchNativeInput('click'),{prevented:true,stopped:true});
});

test('remaining absolute deadline includes real storage drain and rejects expired receipt before server success',async t=>{
 const j=await jointSetup(t);await j.h.settle(j.h.run());
 const original=Date.now;let offset=0;Date.now=()=>original()+offset;t.after(()=>{Date.now=original;});
 const cache=j.h.browserCacheParticipant;let receivedBudget;
 const b=createScopedBrowserParticipant({coreStorageParticipant:j.h.coreStorageParticipant,accountStorageParticipant:j.h.accountStorageParticipant,inputFence:j.h.inputFence,draftStorageParticipant:j.h.draftStorageParticipant,
  browserCacheParticipant:{stop:cache.stop,abort:cache.abort,assertCompleted:cache.assertCompleted,async drain(options){
   receivedBudget=options.timeoutMs;const receipt=await cache.drain(options);offset+=5000;return receipt;
  }},scheduler:j.e.scheduler,generation:j.h.c.authority.controller,edit:j.e.candidate,editRoot:j.e.root,
  documentIdentity:j.h.domDouble.doc,currentDocument:()=>j.h.domDouble.doc,
  assertEventsReady:()=>{offset+=100;},drainEvents:j.h.drainCoreGenerationEvents,abortEvents:j.h.profile.abortCoreGenerationEvents});
 const controller=createScopedContinuityController({browser:b,server:j.f.coordinator});
 await assert.rejects(j.h.settle(controller.run({timeoutMs:4000})),/deadline/);await tick();
 assert.ok(receivedBudget>0&&receivedBudget<=3900);assert.equal(b.state,'failed');
 assert.equal(j.f.pageFence.diagnostic.state,'closed');
});

// The browser receipt remains a live proof while the server is draining and
// after return. Identity alone is never a durable authorization token.
for (const defect of ['browser-abort','document-replacement','root-replacement','input-revocation','cache-revocation','draft-revocation','draft-storage-tamper']) {
 function revoke(j) {
  const error=Error('proof-revoked:'+defect);
  if(defect==='browser-abort')j.b.abort(error);
  else if(defect==='document-replacement')j.stale();
  else if(defect==='root-replacement')j.h.domDouble.doc.documentElement={};
  else if(defect==='input-revocation')j.h.inputFence.abort(error);
  else if(defect==='cache-revocation')j.h.browserCacheParticipant.abort(error);
  else if(defect==='draft-revocation')j.h.draftStorageParticipant.abort(error);
  else j.h.drafts.set('alice_userInput','foreign');
 }
 test(`delayed server rejects ${defect} after browser drain`,async t=>{
  const j=await jointSetup(t);await j.h.settle(j.h.run());
  const entered=deferred(),release=deferred();let proof;
  const browser={...j.b,async drain(options){proof=await j.b.drain(options);return proof;}};
  const controller=createScopedContinuityController({browser,server:{async stopAndDrain(options){
   const receipt=await j.f.coordinator.stopAndDrain(options);entered.resolve();await release.promise;return receipt;
  }}});
  const pending=controller.run();pending.catch(()=>{});
  await j.h.settle(entered.promise);
  assert.equal(j.b.state,'drained');assert.equal(j.b.accepts(proof),true);
  revoke(j);release.resolve();
  await assert.rejects(j.h.settle(pending),/Revoked browser receipt/);
  assert.equal(controller.state,'failed');assert.equal(j.b.state,'failed');
  assert.equal(j.b.accepts(proof),false);assert.equal(controller.accepts({}),false);
  assert.deepEqual(j.h.dispatchNativeInput('click'),{prevented:true,stopped:true});
 });
 test(`returned local result loses acceptance after ${defect}`,async t=>{
  const j=await jointSetup(t);await j.h.settle(j.h.run());let proof;
  const browser={...j.b,async drain(options){proof=await j.b.drain(options);return proof;}};
  const controller=createScopedContinuityController({browser,server:j.f.coordinator});
  const result=await j.h.settle(controller.run());
  assert.equal(controller.accepts(result),true);assert.equal(j.b.accepts(proof),true);
  revoke(j);
  assert.equal(controller.accepts(result),false);assert.equal(controller.state,'failed');
  assert.equal(j.b.accepts(proof),false);assert.equal(j.b.state,'failed');
  assert.equal(controller.accepts(result),false);
 });
}


test('actual Generate clear, Ross listener and draft flush precede upload business completion and nine drains',async t=>{
 const stream=new PassThrough(),parsed=deferred(),business=deferred();
 // Multer parser contract boundary only. Real lifecycle creates wx files and owns pipeline cleanup.
 const parser=options=>({single:field=>{
  assert.equal(field,'avatar');return (request,response,callback)=>options.storage._handleFile(request,{stream},(error,info)=>{
   request.file=info;callback(error);parsed.resolve();
  });
 }});
 const j=await jointSetup(t,{multer:parser,draftWrite:()=>assert.equal(j.f.pageFence.diagnostic.state,'open')});
 j.h.composer.dispatchEvent(new j.h.c.Event('input'));
 const req=Object.assign(new EventEmitter(),{method:'POST',path:'/api/characters/create',
  headers:{'content-type':'multipart/form-data; boundary=test'},readableEnded:true});
 const res={headersSent:false,status(){return this;},send(){this.headersSent=true;return this;}};
 // Execute the actual registered-route adapter. Only business image processing is replaced;
 // its awaited leaf is the actual writeCharacterData function and real isolated filesystem.
 const charactersSource=fs.readFileSync(path.join(tree,'src/endpoints/characters.js'),'utf8');
 const begin=charactersSource.indexOf('function registerCharacterRoute(');
 const end=charactersSource.indexOf("\nregisterCharacterRoute(",begin);
 assert.ok(begin>=0&&end>begin);
 let route;
 const context=vm.createContext({diskCache:j.f.characters.diskCache,bindCharacterUploadOperation,
  router:{post(_route,...chain){route=chain.at(-1);}}});
 vm.runInContext(charactersSource.slice(begin,end),context);
 context.work=async()=>{res.send();await business.promise;await j.f.characters.write();};
 vm.runInContext("registerCharacterRoute('/create',work)",context);
 const upload=j.f.uploads.middleware(req,res,()=>{route(req,res);});
 stream.write('partial');
 await j.h.settle(j.h.run());
 assert.deepEqual(j.h.draftWrites,[['alice_userInput','hello']]);
 const pending=j.controller.run();let done=false;pending.then(()=>{done=true;});
 for(let n=0;n<80&&j.f.pageFence.diagnostic.state!=='closed';n++)await j.h.tick();
 assert.equal(j.f.pageFence.diagnostic.state,'closed');
 assert.deepEqual(j.h.draftWrites,[['alice_userInput','hello'],['alice_userInput','']]);
 assert.equal(done,false);assert.equal(j.b.state,'drained');
 stream.end('complete');await parsed.promise;await tick();assert.equal(res.headersSent,true);assert.equal(done,false);
 business.resolve();await upload;const receipt=await j.h.settle(pending);
 assert.equal(j.controller.accepts(receipt),true);assert.equal(receipt.exportReady,false);
 assert.equal(fs.readFileSync(path.join(j.f.characters.characters,'a.png'),'utf8'),'card');
 assert.deepEqual(fs.readdirSync(path.join(j.f.characters.dir,'uploads')),[]);
});

for(const defect of ['storage-write','synthetic-input','forged-clear','cloned-receipt'])test(`joint draft ${defect} fails closed without server success`,async t=>{
 const j=await jointSetup(t);await j.h.settle(j.h.run());
 if(defect==='storage-write')j.h.c.localStorage.setItem=()=>{throw false;};
 if(defect==='synthetic-input'||defect==='forged-clear') {
  j.h.draftStorageParticipant.stop();
  assert.throws(()=>defect==='synthetic-input'?j.h.draftStorageParticipant.input({target:j.h.composer}):j.h.c.clearComposerForAcceptedGeneration({}));
 }
 let browser=j.b;
 if(defect==='cloned-receipt') {
  const d=j.h.draftStorageParticipant;
  browser=createScopedBrowserParticipant({coreStorageParticipant:j.h.coreStorageParticipant,accountStorageParticipant:j.h.accountStorageParticipant,inputFence:j.h.inputFence,browserCacheParticipant:j.h.browserCacheParticipant,
   draftStorageParticipant:{stop:d.stop,abort:d.abort,assertCompleted:d.assertCompleted,async drain(o){return {...await d.drain(o)};}},
   scheduler:j.e.scheduler,generation:j.h.c.authority.controller,edit:j.e.candidate,editRoot:j.e.root,
   documentIdentity:j.h.domDouble.doc,currentDocument:()=>j.h.domDouble.doc,
   assertEventsReady:()=>{},drainEvents:j.h.drainCoreGenerationEvents,abortEvents:j.h.profile.abortCoreGenerationEvents});
 }
 const controller=createScopedContinuityController({browser,server:j.f.coordinator});
 await assert.rejects(j.h.settle(controller.run()));await tick();
 assert.equal(controller.state,'failed');assert.equal(browser.state,'failed');assert.equal(j.f.pageFence.diagnostic.state,'closed');
 assert.throws(()=>j.h.draftStorageParticipant.assertCompleted({}));
});

test('absolute deadline includes synchronous draft storage work before server closure',async t=>{
 const j=await jointSetup(t);await j.h.settle(j.h.run());
 const now=Date.now;let offset=0;Date.now=()=>now()+offset;t.after(()=>{Date.now=now;});
 const write=j.h.c.localStorage.setItem;
 j.h.c.localStorage.setItem=(...args)=>{write(...args);offset+=5000;};
 await assert.rejects(j.h.settle(j.controller.run({timeoutMs:4000})),/deadline/);await tick();
 assert.equal(j.controller.state,'failed');assert.equal(j.b.state,'failed');
 assert.equal(j.f.pageFence.diagnostic.state,'closed');
});

test('draft context change while actual generation is awaiting cannot be adopted as final state',async t=>{
 const gate=deferred(),entered=deferred();
 const j=await jointSetup(t,{request:async url=>{if(url==='/api/backends/text-completions/generate'){entered.resolve();await gate.promise;}}});
 const generating=j.h.run();await entered.promise;
 const closing=j.controller.run();closing.catch(()=>{});
 j.h.composer.value='unowned late text';gate.resolve();
 await j.h.settle(generating);
 await assert.rejects(j.h.settle(closing),/draft-context-changed/);await tick();
 assert.equal(j.controller.state,'failed');assert.equal(j.f.pageFence.diagnostic.state,'closed');
 assert.equal(j.h.draftWrites.length,0);
});

// Official-source Multer/Busboy are loaded cold only after byte/closure verification.
// HTTP transport and image processing are separate boundaries; this test executes
// actual fixed /create route body, registration adapter and writeCharacterData.
import { createRequire as createUploadSourceRequire } from 'node:module';
import { verifySourceFixture } from './vendor/multer-source/verify-source-fixture.mjs';
verifySourceFixture();
const uploadSourceRequire=createUploadSourceRequire(new URL('./vendor/multer-source/source-fixture/entry.cjs',import.meta.url));
const {bindPinnedUploadDependency:bindRealUploadDependency}=await import(pathToFileURL(path.join(tree,'src/stsync/character-upload-lifecycle.mjs')));
const realSourceMulter=bindRealUploadDependency(uploadSourceRequire('multer'),uploadSourceRequire);
for(const defect of ['none','truncated'])test(`real source multipart and actual create route join account storage and nine drains: ${defect}`,async t=>{
 const j=await jointSetup(t,{multer:realSourceMulter}),business=deferred(),entered=deferred();
 const boundary='stage11-real-joint';
 const req=Object.assign(new PassThrough(),{method:'POST',path:'/api/characters/create',query:{},headers:{'content-type':`multipart/form-data; boundary=${boundary}`,'transfer-encoding':'chunked'},user:{profile:{handle:'alice'},directories:{characters:j.f.characters.characters,chats:path.join(j.f.characters.dir,'chats')}}});
 fs.mkdirSync(req.user.directories.chats);
 const res={headersSent:false,statusCode:200,body:undefined,status(code){this.statusCode=code;return this},send(body){this.body=body;this.headersSent=true;return this},sendStatus(code){this.statusCode=code;this.headersSent=true;return this}};
 const code=fs.readFileSync(path.join(tree,'src/endpoints/characters.js'),'utf8');
 const begin=code.indexOf('function registerCharacterRoute('),end=code.indexOf("\nregisterCharacterRoute('/rename'",begin);assert.ok(begin>=0&&end>begin);
 let route;
 const context=vm.createContext({fs,path,console,diskCache:j.f.characters.diskCache,bindCharacterUploadOperation,
  router:{post(name,...chain){assert.equal(name,'/create');route=chain.at(-1)}},
  getFileNameValidationFunction:()=>()=>{},sanitize:value=>value,charaFormatData:body=>({name:body.ch_name}),getPngName:()=>{throw Error('Explicit file_name required')},tryParse:()=>undefined,
  async writeCharacterData(...args){entered.resolve();await business.promise;return j.f.characters.writeCharacterData(...args);}});
 vm.runInContext(code.slice(begin,end),context);
 const upload=j.f.uploads.middleware(req,res,()=>route(req,res));upload.catch(()=>{});
 const body=`--${boundary}\r\nContent-Disposition: form-data; name="ch_name"\r\n\r\nJoint\r\n--${boundary}\r\nContent-Disposition: form-data; name="file_name"\r\n\r\nactual-joint\r\n--${boundary}\r\nContent-Disposition: form-data; name="avatar"; filename="avatar.png"\r\nContent-Type: image/png\r\n\r\nfixture-image`;
 req.write(body);
 await j.h.settle(j.h.run());
 const pending=j.controller.run();pending.catch(()=>{});let done=false;pending.then(()=>done=true,()=>done=true);
 for(let n=0;n<80&&j.f.pageFence.diagnostic.state!=='closed';n++)await j.h.tick();
 assert.equal(j.f.pageFence.diagnostic.state,'closed');assert.equal(done,false);assert.equal(j.b.state,'drained');
 req.end(defect==='none'?`\r\n--${boundary}--\r\n`:'');
 if(defect==='truncated'){
  await assert.rejects(upload);await assert.rejects(j.h.settle(pending));assert.equal(j.controller.state,'failed');assert.equal(res.statusCode,503);
  assert.equal(fs.existsSync(path.join(j.f.characters.characters,'actual-joint.png')),false);
 } else {
  await entered.promise;await tick();assert.equal(done,false);assert.equal(res.headersSent,false);business.resolve();await upload;
  const receipt=await j.h.settle(pending);assert.equal(j.controller.accepts(receipt),true);assert.equal(receipt.exportReady,false);assert.equal(receipt.productionEligible,false);
  assert.equal(res.body,'actual-joint.png');assert.equal(fs.readFileSync(path.join(j.f.characters.characters,'actual-joint.png'),'utf8'),'card');
 }
 assert.deepEqual(fs.readdirSync(path.join(j.f.characters.dir,'uploads')),[]);
});
