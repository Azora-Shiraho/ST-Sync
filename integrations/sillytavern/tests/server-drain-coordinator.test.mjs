import test from 'node:test';
import assert from 'node:assert/strict';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
const tree = process.env.STSYNC_PATCHED_TREE;
if (!tree) throw new Error('Missing actual patched tree');
const { createScopedServerDrain } = await import(pathToFileURL(path.join(tree, 'src/stsync/server-drain-coordinator.mjs')));
const names = ['settings', 'chats', 'stats', 'characters', 'groups', 'worldInfo', 'uploads', 'heartbeat', 'accessLog'];
const deferred = () => { let resolve, reject; const promise = new Promise((a, b) => { resolve = a; reject = b; }); return { promise, resolve, reject }; };
function fixture(options = {}) {
    const calls = [];
    const bindings = Object.fromEntries(names.map(name => {
        const receipt = Object.freeze({ scope: name, productionEligible: false });
        const close = () => { calls.push(`stop:${name}`); return options.stop?.(name); };
        const drain = () => { calls.push(`drain:${name}`); return options.drain ? options.drain(name, receipt) : Promise.resolve(receipt); };
        const controller = name === 'settings' ? { stopAndDrain() { close(); return Promise.resolve().then(drain); } } : { stop: close, drain };
        return [name, { scope: name, controller }];
    }));
    const pageFence = { closeAdmission() { calls.push('pages'); return options.pages?.(); } };
    return { calls, bindings, pageFence, coordinator: createScopedServerDrain({ pageFence, bindings }) };
}

test('all nine admissions close synchronously before drains run; result is explicitly partial', async () => {
    const f = fixture(); const pending = f.coordinator.stopAndDrain();
    assert.deepEqual(f.calls, ['pages', ...names.map(name => `stop:${name}`)]);
    const result = await pending;
    assert.equal(result.scopes.length, 9); assert.equal(result.productionEligible, false);
    assert.equal(result.fullApplicationConsistency, false); assert.equal(f.coordinator.state, 'drained');
    assert.equal(f.coordinator.stopAndDrain(), pending); assert.equal(f.coordinator.resume, undefined);
});

test('missing or unknown bindings and invalid controller shapes are rejected before any closure', () => {
    for (const change of [b => delete b.chats, b => { b.unknown = b.chats; }, b => { b.chats.controller = {}; }]) {
        const f = fixture(); change(f.bindings);
        assert.throws(() => createScopedServerDrain(f)); assert.equal(f.calls.length, 0);
    }
});

test('async page close is observed but never accepted as closed admission', async () => {
    const gate = deferred(); const f = fixture({ pages: () => gate.promise });
    await assert.rejects(f.coordinator.stopAndDrain(), error => error.errors.some(e => /Asynchronous page/.test(e.message)));
    assert.equal(f.calls.filter(item => item.startsWith('stop:')).length, 9);
    gate.reject(new Error('late close rejection'));
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(f.coordinator.state, 'failed');
});

test('one synchronous stop failure cannot prevent other components from closing', async () => {
    const f = fixture({ stop: name => { if (name === 'stats') throw undefined; } });
    await assert.rejects(f.coordinator.stopAndDrain(), error => error.errors.includes(undefined));
    assert.equal(f.calls.filter(item => item.startsWith('stop:')).length, 9);
    assert.equal(f.coordinator.state, 'failed');
});

test('async participant stop is not a substitute for synchronous closure', async () => {
    const gate = deferred(); const f = fixture({ stop: name => name === 'stats' ? gate.promise : undefined });
    await assert.rejects(f.coordinator.stopAndDrain(), error => error.errors.some(e => /Asynchronous stop/.test(e.message)));
    gate.reject(false); await new Promise(resolve => setImmediate(resolve));
    assert.equal(f.calls.includes('drain:stats'), false);
});

test('falsy drain failures remain failed even if every other component succeeds', async () => {
    for (const value of [undefined, null, false, 0, '']) {
        const f = fixture({ drain: (name, receipt) => name === 'stats' ? Promise.reject(value) : receipt });
        await assert.rejects(f.coordinator.stopAndDrain(), error => error.errors.includes(value));
        assert.equal(f.coordinator.state, 'failed');
    }
});

test('unscoped, wrong-scope and production-claim receipts are rejected', async () => {
    for (const invalid of [undefined, {}, { scope: 'unknown', productionEligible: false }, { scope: 'chats', productionEligible: true }]) {
        const f = fixture({ drain: (name, receipt) => name === 'chats' ? invalid : receipt });
        await assert.rejects(f.coordinator.stopAndDrain(), /Scoped server drain failed/);
    }
});

test('timeout remains terminal after late drain success and does not reopen admissions', async () => {
    const gate = deferred(); const f = fixture({ drain: (name, receipt) => name === 'chats' ? gate.promise.then(() => receipt) : receipt });
    const promise = f.coordinator.stopAndDrain({ timeoutMs: 10 });
    await assert.rejects(promise, /Scoped server drain failed/);
    assert.equal(f.coordinator.state, 'failed'); gate.resolve();
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(f.coordinator.state, 'failed'); assert.equal(f.coordinator.stopAndDrain(), promise);
});

test('captured controller methods cannot be swapped after construction', async () => {
    const f = fixture(); f.bindings.chats.controller.stop = () => assert.fail('replacement stop');
    f.bindings.chats.controller.drain = () => assert.fail('replacement drain');
    const result = await f.coordinator.stopAndDrain(); assert.equal(result.scopes.length, 9);
});

test('invalid timeout leaves admissions open and synchronous reentry fails closed', async () => {
    const f = fixture(); assert.throws(() => f.coordinator.stopAndDrain({ timeoutMs: 0 })); assert.equal(f.coordinator.state, 'open');
    let coordinator;
    const g = fixture({ stop: name => { if (name === 'stats') coordinator.stopAndDrain(); } }); coordinator = g.coordinator;
    await assert.rejects(coordinator.stopAndDrain(), error => error.errors.some(e => /already closing/.test(e.message)));
    assert.equal(g.calls.filter(item => item.startsWith('stop:')).length, 9);
});
