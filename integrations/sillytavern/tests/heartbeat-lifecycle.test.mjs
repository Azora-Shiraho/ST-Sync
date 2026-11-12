import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import vm from 'node:vm';
import { pathToFileURL } from 'node:url';

const tree = process.env.STSYNC_PATCHED_TREE;
if (!tree) throw new Error('Missing actual patched tree');
const source = fs.readFileSync(path.join(tree, 'src/stsync/heartbeat-lifecycle.mjs'), 'utf8');
const serverSource = fs.readFileSync(path.join(tree, 'src/server-main.js'), 'utf8');
const { createScopedServerDrain } = await import(pathToFileURL(path.join(tree, 'src/stsync/server-drain-coordinator.mjs')));

async function fixture(t, intervalSeconds = 2, defect = null) {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'stsync-heartbeat-'));
    t.after(() => fs.rmSync(root, { recursive: true, force: true }));
    let clock = 100, cleared = 0;
    const callbacks = [];
    // Only clock/timer scheduling are doubles; the exact module writes real temp files.
    const context = vm.createContext({ Date: { now: () => clock },
        setInterval(fn, delay) { if (defect === 'schedule') throw undefined; const timer = { fn, delay, unref() { if (defect === 'unref') throw false; } }; callbacks.push(timer); return timer; },
        clearInterval(timer) { if (timer) cleared++; } });
    const module = new vm.SourceTextModule(source, { context });
    await module.link(specifier => new vm.SyntheticModule(['default'], function () {
        this.setExport('default', specifier === 'node:fs' ? fs : path);
    }, { context }));
    await module.evaluate();
    const controller = module.namespace.createHeartbeatLifecycle({ dataRoot: root, intervalSeconds });
    const target = path.join(root, 'heartbeat.json');
    return { root, target, controller, callbacks, namespace: module.namespace,
        read: () => JSON.parse(fs.readFileSync(target, 'utf8')),
        advance: () => { clock++; }, cleared: () => cleared };
}

test('fixed heartbeat writes synchronously, drains, and rejects retained timer callbacks and restart', async t => {
    const f = await fixture(t); f.controller.start();
    assert.equal(f.read().timestamp, 100); assert.equal(f.callbacks.length, 1);
    assert.equal(f.callbacks[0].delay, 2000);
    f.advance(); f.callbacks[0].fn(); assert.equal(f.read().timestamp, 101);
    f.controller.stop(); assert.ok(f.cleared());
    const receipt = await f.controller.drain();
    assert.equal(receipt.scope, 'server-main-heartbeat.json');
    assert.equal(receipt.productionEligible, false); assert.equal(receipt.externalWritersExcluded, false);
    f.advance(); f.callbacks[0].fn(); assert.equal(f.read().timestamp, 101);
    assert.equal(await f.controller.drain(), receipt);
    assert.throws(() => f.controller.start(), /cannot start/);
});

test('disabled configured heartbeat requires actual startup but creates no file or timer', async t => {
    const f = await fixture(t, 0); f.controller.start(); f.controller.stop();
    assert.equal((await f.controller.drain()).productionEligible, false);
    assert.equal(fs.existsSync(f.target), false); assert.equal(f.callbacks.length, 0);
});

test('drain before stop or startup cannot masquerade as a disabled completed writer', async t => {
    const f = await fixture(t, 0);
    await assert.rejects(f.controller.drain(), /not stopped/);
    f.controller.stop(); await assert.rejects(f.controller.drain(), /startup not completed/);
    assert.throws(() => f.controller.start(), /cannot start/);
});

for (const phase of ['initial', 'periodic']) test(`real filesystem ${phase} error is sticky, even after repair`, async t => {
    const f = await fixture(t);
    if (phase === 'periodic') { f.controller.start(); fs.unlinkSync(f.target); }
    fs.mkdirSync(f.target);
    if (phase === 'initial') assert.throws(() => f.controller.start());
    else f.callbacks[0].fn();
    assert.equal(f.controller.state, 'failed');
    fs.rmdirSync(f.target); f.controller.stop();
    await assert.rejects(f.controller.drain());
    for (const cb of f.callbacks) cb.fn();
    assert.equal(fs.existsSync(f.target), false);
});

test('unsupported path and interval configurations reject before scheduling or writing', async t => {
    const f = await fixture(t);
    for (const intervalSeconds of [-1, Infinity, NaN, undefined, '1', 2147484]) {
        assert.throws(() => f.namespace.createHeartbeatLifecycle({ dataRoot: f.root, intervalSeconds }));
    }
    assert.throws(() => f.namespace.createHeartbeatLifecycle({ dataRoot: 'relative', intervalSeconds: 0 }));
    assert.equal(fs.existsSync(f.target), false); assert.equal(f.callbacks.length, 0);
});

test('actual postSetupTasks starts the managed writer and does not execute the legacy timer branch', async t => {
    const f = await fixture(t);
    const start = serverSource.indexOf('async function postSetupTasks(');
    const end = serverSource.indexOf('\n/**', start);
    assert.ok(start > 0 && end > start);
    let started = 0;
    const identity = x => x;
    const context = vm.createContext({ stsyncHeartbeatDrain: f.controller, stsyncPrivateHostEnabled: false,
        cliArgs: { heartbeatInterval: 2, browserLaunchEnabled: false, listen: false,
            getBrowserLaunchHostname: async () => 'fixture', getBrowserLaunchUrl: () => 'fixture' },
        getConfigValue: (_key, fallback) => fallback, setWindowTitle() {}, setupLogLevel() {},
        color: { blue: identity, green: identity }, removeColorFormatting: identity, getSeparator: () => '',
        serverEvents: { emit() { started++; } }, EVENT_NAMES: { SERVER_STARTED: 'started' },
        console: { log() {}, error() {} },
        setInterval() { assert.fail('Legacy heartbeat must not run in managed mode'); },
        fs: { writeFileSync() { assert.fail('Legacy heartbeat write must not run'); } },
    });
    vm.runInContext(serverSource.slice(start, end) + '\nthis.start = postSetupTasks;', context);
    await context.start({ useIPv4: false, useIPv6: false });
    assert.equal(started, 1); assert.equal(f.read().timestamp, 100);
    f.controller.stop(); await f.controller.drain();
    assert.equal(f.callbacks.length, 1);
});

test('actual heartbeat closes with eight explicit controller doubles and never claims directory exclusion', async t => {
    const f = await fixture(t); f.controller.start();
    const names = ['settings', 'chats', 'stats', 'characters', 'groups', 'worldInfo', 'uploads'];
    const bindings = Object.fromEntries(names.map(name => [name, { scope: name, controller: name === 'settings'
        ? { stopAndDrain: async () => ({ scope: name, productionEligible: false }) }
        : { stop() {}, drain: async () => ({ scope: name, productionEligible: false }) } }]));
    bindings.heartbeat = { scope: f.namespace.HEARTBEAT_SCOPE, controller: f.controller };
    bindings.accessLog = {scope:'fixture-access-log',controller:{stop(){},drain:async()=>({scope:'fixture-access-log',productionEligible:false})}};
    const coordinator = createScopedServerDrain({ pageFence: { closeAdmission() {} }, bindings });
    const result = await coordinator.stopAndDrain();
    assert.equal(result.scopes.length, 9); assert.equal(result.fullApplicationConsistency, false);
    f.advance(); f.callbacks[0].fn(); assert.equal(f.read().timestamp, 100);
});

for (const defect of ['schedule', 'unref']) test(`startup ${defect} failure remains sticky after stop, including falsy errors`, async t => {
    const f = await fixture(t, 2, defect);
    let thrown = false;
    try { f.controller.start(); } catch { thrown = true; }
    assert.equal(thrown, true); assert.equal(f.controller.state, 'failed');
    f.controller.stop();
    await assert.rejects(f.controller.drain(), error => error === (defect === 'schedule' ? undefined : false));
    f.advance(); for (const cb of f.callbacks) cb.fn();
    assert.equal(f.read().timestamp, 100);
});
