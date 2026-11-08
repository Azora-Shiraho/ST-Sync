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
        process: { env: { STSYNC_OFFLINE_SCOPED_DRAIN: '1' } }, CandidatePageFence, createScopedServerDrain,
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
let serial = 0;
async function fresh(relative) {
    const code = fs.readFileSync(path.join(tree, relative), 'utf8');
    return import('data:text/javascript;base64,' + Buffer.from(code + '\n// fresh ' + serial++).toString('base64'));
}
async function browserFixture(f, options = {}) {
    const { coreSaveScheduler: scheduler } = await fresh('public/scripts/stsync-save-scheduler.js');
    const { editCompletionGate: editGate } = await fresh('public/scripts/sync-edit-completion.js');
    const { createGenerationOwnership } = await import(pathToFileURL(path.join(tree, 'public/scripts/stsync-generation-ownership.js')));
    const { controller: generation } = createGenerationOwnership();
    const documentIdentity = Object.freeze({}); let current = documentIdentity;
    scheduler.enable({epoch: documentIdentity, currentEpoch: () => current});
    const { EventEmitter } = await import(pathToFileURL(path.join(tree, 'public/lib/eventemitter.js')));
    const { requireOwnedReady, emitOwned } = await import(pathToFileURL(path.join(tree, 'public/lib/st-sync-event-ownership.js')));
    const events = new EventEmitter([], {audited:true});
    events.onOwned('final', scope => { scope.spawn(async () => { await tick(); }); }, {id:'test-owned-final'});
    events.freezeOwnedRegistry();
    const log = [];
    const browser = createScopedBrowserParticipant({scheduler, generation, editGate, documentIdentity,
        currentDocument: () => current, assertEventsReady() { requireOwnedReady(events, ['final']); options.ready?.(); },
        async completeEdit(owner) {
            editGate.assert(owner); log.push('final-start');
            assert.equal(f.pageFence.diagnostic.state, 'open');
            await options.final?.();
            // Actual patched complete settings module writes a real isolated file.
            const response = f.settings.request('/save', { final: 'browser-final' }).response;
            assert.equal(response.code, 200);
            await emitOwned(events, 'final', []);
            log.push('final-end');
            return {schema:1,status:'saved',scope:'message-edit-prerequisite',productionEligible:false,fullApplicationConsistency:false};
        }});
    return {browser,scheduler,generation,editGate,log,stale:()=>{current={};}};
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
    assert.equal(f.pageFence.diagnostic.state, 'open'); assert.deepEqual(b.log, []);
    block.resolve(); await generating;
    const receipt = await pending;
    assert.deepEqual(b.log, ['generation-end','scheduled','final-start','final-end']);
    assert.equal(f.pageFence.diagnostic.state, 'closed'); assert.equal(f.coordinator.state, 'drained');
    assert.equal(JSON.parse(fs.readFileSync(path.join(f.settings.root,'settings.json'),'utf8')).final,'browser-final');
    assert.equal(receipt.exportReady,false); assert.equal(receipt.productionEligible,false);
    assert.equal(controller.accepts(receipt),true); assert.equal(controller.accepts({...receipt}),false);
    assert.equal(b.browser.accepts({scope:'local-browser-prerequisites',productionEligible:false}),false);
    assert.equal(controller.run(),pending); assert.equal(controller.resume,undefined);
});

test('stale identity rejects final export and shuts server despite browser failure', async t => {
    const {f,b,controller}=await setup(t); b.stale();
    await assert.rejects(controller.run(), /Browser freeze failed/); await tick();
    assert.equal(f.pageFence.diagnostic.state,'closed'); assert.equal(controller.state,'failed');
    assert.deepEqual(b.log,[]); assert.throws(()=>b.editGate.assert(),/frozen/);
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
        assert.equal(controller.state,'failed'); assert.deepEqual(b.log,[]);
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
        if(phase==='freeze')assert.deepEqual(b.log,[]);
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
