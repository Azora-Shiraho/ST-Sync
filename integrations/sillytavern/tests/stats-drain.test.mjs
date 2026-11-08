// Complete actual stats module is loaded by the shared isolated fixture.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import path from 'node:path';
import { fixture, tick, deferred } from './helpers/stats-fixture.mjs';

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
