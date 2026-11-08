// Execute the complete patched upstream module, not reimplemented stats functions.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';
const base = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
if (!process.env.STSYNC_PATCHED_TREE) throw new Error('Missing actual patched tree');
const candidate = process.env.STSYNC_PATCHED_TREE;
const source = fs.readFileSync(path.join(candidate, 'src/endpoints/stats.js'), 'utf8');
const helper = fs.readFileSync(path.join(candidate, 'src/stsync/stats-drain.js'), 'utf8');
const tick = () => new Promise(resolve => setImmediate(resolve));
function deferred() { let resolve, reject; const promise = new Promise((a,b) => { resolve=a; reject=b; }); return {promise, resolve, reject}; }
async function fixture(t, enabled = true) {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'stats-real-'));
    t.after(() => fs.rmSync(root, { recursive: true, force: true }));
    fs.mkdirSync(path.join(root, 'characters'));
    fs.mkdirSync(path.join(root, 'chats'));
    fs.writeFileSync(path.join(root, 'stats.json'), JSON.stringify({ timestamp: 0, value: 'loaded' }));
    const timers = [], routes = new Map(), writes = [], errors = [];
    let writeHook = async () => {}, handlesHook = async () => {}, readdirHook = async () => {};
    const context = vm.createContext({
        console: {info(){}, error(...args){ errors.push(args); }},
        setInterval(callback, delay) { const timer = {callback, delay, cleared:false}; timers.push(timer); return timer; },
        clearInterval(timer) { timer.cleared = true; },
    });
    const stats = new vm.SourceTextModule(source, { context, identifier:'stats.js' });
    const drain = new vm.SourceTextModule(helper, { context, identifier:'stats-drain.js' });
    const fsShim = {...fs, promises: {...fs.promises, readdir: async (...args) => { await readdirHook(); return fs.promises.readdir(...args); }}};
    const deps = {
        'node:fs': { default:fsShim }, 'node:path':{default:path}, 'node:crypto':{default:crypto},
        express:{ default:{ Router:() => ({post:(route, handler) => routes.set(route, handler)}) } },
        'write-file-atomic':{default:async (file, data) => {
            writes.push(JSON.parse(data)); await writeHook();
            await fs.promises.writeFile(file + '.tmp', data);
            await fs.promises.rename(file + '.tmp', file);
        }},
        '../users.js':{getAllUserHandles:async () => {await handlesHook(); return ['u'];}, getUserDirectories:() => ({root, characters:path.join(root,'characters'), chats:path.join(root,'chats')})},
    };
    await stats.link(async spec => {
        if (spec === '../stsync/stats-drain.js') { await drain.link(() => {}); return drain; }
        const values = deps[spec]; assert.ok(values, spec);
        return new vm.SyntheticModule(Object.keys(values), function(){ for(const [key,value] of Object.entries(values)) this.setExport(key,value); }, {context});
    });
    await stats.evaluate();
    const ns = stats.namespace;
    const control = enabled ? ns.enableStatsDrain() : null;
    const user = {profile:{handle:'u'},directories:{characters:path.join(root,'characters'),chats:path.join(root,'chats')}};
    function update(value) { return routes.get('/update')({user, body:{value}}, {sendStatus: status => status}); }
    return { ns, control, timers, writes, errors, root, update,
        writeHook: fn => writeHook=fn, handlesHook:fn=>handlesHook=fn, readdirHook:fn=>readdirHook=fn,
        disk:() => JSON.parse(fs.readFileSync(path.join(root,'stats.json'),'utf8')) };
}

test('disabled default preserves periodic interval and swallowed write failures', async t => {
    const f = await fixture(t, false); await f.ns.init();
    assert.equal(f.timers[0].delay, 300000);
    f.update('normal'); f.writeHook(async () => {throw new Error('disk full');});
    await f.ns.onExit(); assert.equal(f.errors.length, 1);
    assert.throws(() => f.ns.enableStatsDrain(), /before stats/);
});

test('strict flush persists unchanged loaded state, closes route and onExit admission', async t => {
    const f = await fixture(t); await f.ns.init(); f.control.stop();
    assert.equal(f.timers[0].cleared, true);
    assert.throws(() => f.update('blocked'), /closed/);
    await assert.rejects(f.ns.onExit(), /closed/);
    const receipt = await f.control.drain();
    assert.equal(receipt.productionEligible, false); assert.equal(f.writes.length, 1);
    assert.equal(f.disk().value, 'loaded');
    assert.throws(() => f.control.resume({...receipt}), /Invalid/);
    f.control.resume(receipt); assert.equal(f.update('accepted'), 200);
    assert.throws(() => f.control.resume(receipt), /Invalid/);
});

test('in-flight periodic write drains and final flush includes update during write', async t => {
    const f = await fixture(t); await f.ns.init(); f.update('first');
    const gate = deferred(); let first = true;
    f.writeHook(async () => {if (first) {first=false; await gate.promise;}});
    f.timers[0].callback(); await tick(); assert.equal(f.writes.length,1);
    f.update('second'); f.control.stop(); let done=false;
    const drain=f.control.drain().then(value => {done=true; return value;});
    await tick(); assert.equal(done,false); assert.equal(f.writes.length,1);
    gate.resolve(); await drain;
    assert.equal(f.writes.length,2); assert.equal(f.disk().value,'second');
});

test('queued timer callbacks cannot write while stopped or after resume', async t => {
    const f=await fixture(t); await f.ns.init(); const old=f.timers[0].callback;
    f.control.stop(); old(); await tick(); assert.equal(f.writes.length,0);
    const receipt=await f.control.drain(); f.control.resume(receipt);
    await new Promise(resolve => setTimeout(resolve, 10));
    f.update('new'); old(); await tick(); assert.equal(f.writes.length,1);
    f.timers[1].callback(); await tick(); await tick();
    // Await tracked work before checking actual persistence.
    f.control.stop(); await f.control.drain(); assert.equal(f.disk().value,'new');
    assert.equal(f.writes.length,3);
});

test('recreate admitted before stop finishes file collection and write before final flush', async t => {
    const f=await fixture(t); await f.ns.init(); const gate=deferred();
    f.readdirHook(() => gate.promise);
    const recreate=f.ns.recreateStats('u',path.join(f.root,'chats'),path.join(f.root,'characters'));
    await tick(); f.control.stop(); let done=false;
    const drain=f.control.drain().then(() => done=true);
    await tick(); assert.equal(done,false); assert.equal(f.writes.length,0);
    gate.resolve(); await recreate; await drain;
    assert.equal(f.writes.length,2); assert.equal(typeof f.disk().timestamp,'number');
    await assert.rejects(f.ns.recreateStats('u','',''), /closed/);
});

test('init admitted before stop cannot arm timer until successful resume', async t => {
    const f=await fixture(t); const gate=deferred(); f.handlesHook(() => gate.promise);
    const init=f.ns.init(); await tick(); f.control.stop(); const drain=f.control.drain();
    gate.resolve(); await init; const receipt=await drain;
    assert.equal(f.timers.length,0); f.control.resume(receipt); assert.equal(f.timers.length,1);
});

test('strict write failure rejects and cannot be resumed or retried as success', async t => {
    const f=await fixture(t); await f.ns.init(); f.control.stop();
    f.writeHook(async () => {throw new Error('strict disk full');});
    await assert.rejects(f.control.drain(), /strict disk full/);
    assert.throws(() => f.control.resume({}), /Invalid/);
    assert.throws(() => f.update('bad'), /closed/);
    await assert.rejects(f.control.drain(), /Stop stats/);
});

test('already-started swallowed periodic write failure is latched; late success cannot reopen', async t => {
    const f=await fixture(t); await f.ns.init(); f.update('fail');
    const gate=deferred(); f.writeHook(() => gate.promise);
    f.timers[0].callback(); await tick(); f.control.stop(); const drain=f.control.drain();
    gate.reject(new Error('background disk full'));
    await assert.rejects(drain, /background disk full/);
    f.writeHook(async()=>{}); assert.throws(() => f.control.resume({}), /Invalid/);
});

test('enumeration rejection is observed and prevents drain success', async t => {
    const f=await fixture(t); await f.ns.init(); f.handlesHook(async()=>{throw new Error('enumeration failed');});
    f.timers[0].callback(); await tick(); f.control.stop();
    await assert.rejects(f.control.drain(), /enumeration failed/); assert.ok(f.errors.length);
});

test('init failure remains failed for continuity even though ordinary init catches it', async t => {
    const f=await fixture(t); f.handlesHook(async()=>{throw new Error('init failed');});
    await f.ns.init(); f.control.stop(); await assert.rejects(f.control.drain(), /init failed/);
    assert.throws(()=>f.ns.enableStatsDrain(), /before stats/);
});

test('final atomic write must settle before receipt; no concurrent drain or early resume', async t => {
    const f=await fixture(t); await f.ns.init(); const gate=deferred();
    f.writeHook(()=>gate.promise); f.control.stop(); let done=false;
    const drain=f.control.drain().then(receipt=>{done=true; return receipt;});
    await tick(); assert.equal(f.writes.length,1); assert.equal(done,false);
    await assert.rejects(f.control.drain(), /Stop stats/);
    assert.throws(()=>f.control.resume({}), /Invalid/);
    assert.throws(()=>f.update('during final'), /closed/);
    gate.resolve(); const receipt=await drain; f.control.resume(receipt);
});

test('strict serialization failure rejects rather than returning a false success', async t => {
    const f=await fixture(t); await f.ns.init(); const circular={}; circular.self=circular;
    f.update(circular); f.control.stop(); await assert.rejects(f.control.drain(), /circular/i);
    assert.equal(f.writes.length,0);
});

test('even a falsy background rejection prevents success', async t => {
    const f=await fixture(t); await f.ns.init(); f.update('fail');
    f.writeHook(async()=>{throw undefined;}); f.timers[0].callback(); await tick();
    f.control.stop(); await assert.rejects(f.control.drain());
    assert.throws(()=>f.control.resume({}), /Invalid/);
});

test('strict drain refuses an enabled but never initialized stats module', async t => {
    const f=await fixture(t); f.control.stop();
    await assert.rejects(f.control.drain(), /initialization has not completed successfully/);
    assert.equal(f.writes.length,0);
    assert.throws(()=>f.control.resume({}), /Invalid/);
});

test('manual recreation cannot substitute for successful actual initialization', async t => {
    const f=await fixture(t);
    await f.ns.recreateStats('u',path.join(f.root,'chats'),path.join(f.root,'characters'));
    const writesBeforeStop=f.writes.length;
    f.control.stop();
    await assert.rejects(f.control.drain(), /initialization has not completed successfully/);
    assert.equal(f.writes.length,writesBeforeStop);
});
