import assert from 'node:assert/strict';
import { test } from 'node:test';
import fs from 'node:fs';
import path from 'node:path';

import { fixture, lifecycleFixture } from './helpers/settings-backup-fixture.mjs';

test('actual startup task drains, closes all write routes synchronously, resumes only with receipt', async t => {
    let release;
    const pending = new Promise(resolve => { release = resolve; });
    const f = await fixture(t, { startup: () => pending });
    const controller = f.api.enableSettingsBackupLifecycle();
    const initialization = f.api.init();
    let settled = false;
    const draining = controller.stopAndDrain().then(receipt => { settled = true; return receipt; });
    for (const route of ['/save', '/make-snapshot', '/restore-snapshot']) assert.equal(f.request(route).response.code, 503);
    await Promise.resolve();
    assert.equal(settled, false);
    assert.equal(f.events.length, 0);
    release(['alice']);
    await initialization;
    const receipt = await draining;
    assert.equal(f.events.filter(e => e[0] === 'copy').length, 1);
    assert.throws(() => controller.resume({ ...receipt }));
    controller.resume(receipt);
    assert.throws(() => controller.resume(receipt));
    assert.equal(f.request('/make-snapshot').response.code, 204);
});

test('cancelled trailing work flushes latest settings and stale callback cannot write after resume', async t => {
    const f = await fixture(t);
    const controller = f.api.enableSettingsBackupLifecycle();
    f.request('/save', { version: 1 });
    f.request('/save', { version: 2 });
    const old = f.timers[0];
    const receipt = await controller.stopAndDrain();
    const snapshots = fs.readdirSync(f.directories.backups).map(name => fs.readFileSync(path.join(f.directories.backups, name), 'utf8'));
    assert.ok(snapshots.some(s => JSON.parse(s).version === 2));
    let count = f.events.length;
    old.fire(); old.stale();
    assert.equal(f.events.length, count);
    controller.resume(receipt);
    f.request('/save', { version: 3 });
    f.request('/save', { version: 4 });
    count = f.events.length;
    old.stale();
    assert.equal(f.events.length, count);
    await controller.stopAndDrain();
});

test('background failures reject drain, retain pending retry, and forbid resume', async t => {
    let fail = true;
    const f = await fixture(t, { copyFailure: () => fail });
    const controller = f.api.enableSettingsBackupLifecycle();
    f.request('/save', { version: 1 });
    await assert.rejects(controller.stopAndDrain(), /Settings backup drain failed/);
    assert.throws(() => controller.resume());
    assert.equal(f.request('/make-snapshot').response.code, 503);
    fail = false;
    await assert.rejects(controller.stopAndDrain(), /Settings backup drain failed/);
    assert.throws(() => controller.resume());
    assert.equal(f.events.filter(e => e[0] === 'copy').length, 1);
});

test('startup errors are observable from init and drain', async t => {
    const f = await fixture(t, { startup: async () => { throw new Error('enumeration-failed'); } });
    const controller = f.api.enableSettingsBackupLifecycle();
    await assert.rejects(f.api.init(), /enumeration-failed/);
    await assert.rejects(controller.stopAndDrain(), /Settings backup drain failed/);
    assert.throws(() => controller.resume());
});

test('disabled startup retains upstream catch behavior and ordinary saves', async t => {
    const f = await fixture(t, { startup: async () => { throw new Error('upstream'); } });
    await f.api.init();
    assert.equal(f.request('/save', { enabled: false }).response.code, 200);
    assert.throws(() => f.api.enableSettingsBackupLifecycle(), /before initialization/);
});

test('direct snapshot and restore execute while open and never mutate while closed', async t => {
    const f = await fixture(t);
    const controller = f.api.enableSettingsBackupLifecycle();
    assert.equal(f.request('/make-snapshot').response.code, 204);
    const name = fs.readdirSync(f.directories.backups)[0];
    fs.writeFileSync(path.join(f.root, 'settings.json'), '{"changed":true}');
    assert.equal(f.request('/restore-snapshot', { name }).response.code, 204);
    assert.equal(JSON.parse(fs.readFileSync(path.join(f.root, 'settings.json'))).original, true);
    const receipt = await controller.stopAndDrain();
    const count = f.events.length;
    for (const route of ['/save', '/make-snapshot', '/restore-snapshot']) assert.equal(f.request(route, { name }).response.code, 503);
    assert.equal(f.events.length, count);
    controller.resume(receipt);
    assert.equal(f.request('/restore-snapshot', { name }).response.code, 204);
});

test('admitted synchronous route failures remain visible to drain', async t => {
    for (const route of ['/save', '/make-snapshot']) {
        const f = await fixture(t, { writeFailure: () => { throw undefined; }, copyFailure: () => true });
        const controller = f.api.enableSettingsBackupLifecycle();
        assert.equal(f.request(route).response.code, 500);
        await assert.rejects(controller.stopAndDrain(), /Settings backup drain failed/);
        assert.throws(() => controller.resume());
    }
});

test('late activation after direct snapshot or restore admission is rejected', async t => {
    for (const route of ['/make-snapshot', '/restore-snapshot']) {
        const f = await fixture(t);
        f.request(route);
        assert.throws(() => f.api.enableSettingsBackupLifecycle(), /before initialization or writes/);
    }
});

test('helper retains falsy synchronous and cancellation failures', async () => {
    for (const value of [undefined, null, false, 0, '']) {
        const lifecycle = await lifecycleFixture({ backup() {}, cancelTimers() {} });
        try { lifecycle.run(() => { throw value; }); } catch (error) { assert.equal(error, value); }
        await assert.rejects(lifecycle.stopAndDrain(), error => error.errors.includes(value));
        assert.throws(() => lifecycle.resume());
        const cancellation = await lifecycleFixture({ backup() {}, cancelTimers() { throw value; } });
        await assert.rejects(cancellation.stopAndDrain(), error => error.errors.includes(value));
        assert.throws(() => cancellation.resume());
    }
});
