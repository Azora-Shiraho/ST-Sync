import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, readFile, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createServer, request } from 'node:http';
import { WriteBarrier } from '../src/write-barrier.mjs';

const descriptor = Object.freeze({ id: 'core', kind: 'core', revision: 'pinned-commit', scope: 'user-files' });
const ok = () => ({ status: 'saved' });
const adapter = overrides => ({ suspend: () => ({ status: 'stopped' }), prepare: ok, flush: ok, ...overrides });
const create = () => new WriteBarrier({ instanceId: 'isolated-test', supportedParticipants: [descriptor] });
const deferred = () => { let resolve, reject; const promise = new Promise((yes, no) => { resolve = yes; reject = no; }); return { promise, resolve, reject }; };
const tick = () => new Promise(resolve => setImmediate(resolve));

for (const stage of ['prepare', 'flush']) for (const result of [undefined, true, {}, { status: 'deferred' }, { status: 'failed' }]) {
    test(`${stage} rejects ${JSON.stringify(result)} and keeps admission shut`, async () => {
        const barrier = create();
        const handle = barrier.registerParticipant(descriptor, adapter({ [stage]: () => result }));
        await assert.rejects(barrier.quiesce(), new RegExp(`${stage}-not-saved`));
        assert.equal(barrier.status.state, 'failed');
        assert.throws(() => barrier.run(handle, ok), /admission-closed/);
    });
}

test('missing, changed and unknown components block full mode', async () => {
    await assert.rejects(create().quiesce(), /incomplete-inventory/);
    for (const delta of [{ id: 'unknown' }, { revision: 'auto-updated' }, { scope: 'external-database' }, { kind: 'server-plugin' }]) {
        const barrier = create();
        assert.throws(() => barrier.registerParticipant({ ...descriptor, ...delta }, adapter()), /unsupported-inventory/);
        assert.equal(barrier.status.state, 'failed');
    }
});

test('pending document, duplicate page scope and forged permits cannot pass', async () => {
    const pending = create();
    pending.registerParticipant(descriptor, adapter());
    pending.issueDocumentPermit({ scope: 'user-a' });
    await assert.rejects(pending.quiesce(), /unregistered-document/);
    const overlap = create();
    overlap.registerParticipant(descriptor, adapter());
    assert.throws(() => overlap.registerPage({}, adapter()), /stale-document/);
    for (let i = 0; i < 2; i++) overlap.registerPage(overlap.issueDocumentPermit({ scope: 'user-a' }), adapter());
    await assert.rejects(overlap.quiesce(), /overlapping-page-scope/);
});

test('new navigation and ordinary writes close synchronously; suspension precedes drain', async () => {
    const barrier = create(); const pending = deferred(); const order = [];
    const handle = barrier.registerParticipant(descriptor, adapter({ suspend: () => { order.push('suspend'); return { status: 'stopped' }; }, prepare: () => { order.push('prepare'); return ok(); } }));
    const write = barrier.run(handle, async () => { await pending.promise; order.push('prior-write'); });
    const quiescence = barrier.quiesce();
    assert.throws(() => barrier.run(handle, ok), /admission-closed/);
    assert.throws(() => barrier.issueDocumentPermit({ scope: 'user-a' }), /registration-closed/);
    assert.deepEqual(order, ['suspend']);
    pending.resolve(); await write;
    const seal = await quiescence;
    assert.deepEqual(order, ['suspend', 'prior-write', 'prepare']);
    assert.equal(seal.productionEligible, false);
});

test('tracked children drain even if response/parent finishes early', async () => {
    const barrier = create(); const pending = deferred();
    const handle = barrier.registerParticipant(descriptor, adapter());
    let parentReturned = false;
    const write = barrier.run(handle, ({ child }) => { child(() => pending.promise); parentReturned = true; });
    await tick(); assert.equal(parentReturned, true);
    const quiescence = barrier.quiesce();
    await tick(); assert.equal(barrier.status.state, 'closing'); assert.equal(barrier.status.active, 1);
    pending.resolve(); await write; await quiescence;
    assert.equal(barrier.status.state, 'frozen');
});

test('child failure latches even without await and cannot be resumed', async () => {
    const barrier = create(); const handle = barrier.registerParticipant(descriptor, adapter());
    await assert.rejects(barrier.run(handle, ({ child }) => { child(() => { throw new Error('disk-full'); }); }), /disk-full/);
    assert.equal(barrier.status.state, 'failed');
    assert.throws(() => barrier.resume({}), /invalid-resume/);
});

test('escaped child registration is denied after its owning callback returns', async () => {
    const barrier = create(); const handle = barrier.registerParticipant(descriptor, adapter());
    let escaped;
    await barrier.run(handle, context => { escaped = context; });
    assert.throws(() => escaped.child(ok), /operation-already-returned/);
});

test('async/failed suspend cannot become successful quiescence', async () => {
    for (const suspend of [() => undefined, async () => ({ status: 'stopped' }), () => { throw new Error('busy'); }]) {
        const barrier = create(); barrier.registerParticipant(descriptor, adapter({ suspend }));
        await assert.rejects(barrier.quiesce()); assert.equal(barrier.status.state, 'failed');
    }
});

test('late completion after timeout never produces a seal or opens admission', async () => {
    const barrier = create(); const pending = deferred();
    const handle = barrier.registerParticipant(descriptor, adapter({ prepare: () => pending.promise }));
    await assert.rejects(barrier.quiesce({ timeoutMs: 10 }), /quiesce-timeout/);
    pending.resolve(ok()); await tick(); await tick();
    assert.equal(barrier.status.state, 'failed'); assert.equal(barrier.status.active, 0);
    assert.throws(() => barrier.run(handle, ok), /admission-closed/);
});

test('page and participant identities are fenced across resume, including old final-save callbacks', async () => {
    const barrier = create(); let oldControl;
    const participant = barrier.registerParticipant(descriptor, adapter());
    const permit = barrier.issueDocumentPermit({ scope: 'user-a' });
    const page = barrier.registerPage(permit, adapter({ prepare: control => { oldControl = control; return ok(); } }));
    const seal = await barrier.quiesce();
    assert.throws(() => barrier.resume({ ...seal }), /invalid-resume/);
    barrier.resume(seal);
    assert.equal(barrier.status.epoch, '1');
    for (const handle of [page, participant]) assert.throws(() => barrier.run(handle, ok), /stale-writer/);
    assert.throws(() => oldControl.run(ok), /stale-writer/);
    assert.throws(() => barrier.registerPage(permit, adapter()), /stale-document/);
    barrier.registerParticipant(descriptor, adapter());
    barrier.registerPage(barrier.issueDocumentPermit({ scope: 'user-a' }), adapter());
    await barrier.quiesce();
});

test('final saves run while closing and immutable adapter hooks cannot be swapped', async () => {
    const barrier = create(); const events = [];
    const hooks = adapter({ prepare: async control => { await control.run(() => events.push('saved')); return ok(); } });
    barrier.registerParticipant(descriptor, hooks);
    hooks.prepare = () => { throw new Error('replaced'); };
    await barrier.quiesce(); assert.deepEqual(events, ['saved']);
});

test('synchronous operation reentry is already counted before it asks to quiesce', async () => {
    const barrier = create(); let snapshot; const handle = barrier.registerParticipant(descriptor, adapter());
    await barrier.run(handle, () => { snapshot = barrier.status.active; });
    assert.equal(snapshot, 1);
});

test('real file writes and HTTP early finish are drained; rejected upload body is not persisted', async () => {
    const root = await mkdtemp(join(tmpdir(), 'stsync-barrier-'));
    const barrier = create(); const continueWrite = deferred(); const entered = deferred();
    const handle = barrier.registerParticipant(descriptor, adapter());
    const failures = [];
    const server = createServer((req, res) => {
        try {
            // This fixture admits before body parsing, mirroring the required upstream placement.
            const operation = barrier.run(handle, async () => {
                entered.resolve();
                res.end('response-finished');
                await continueWrite.promise;
                await writeFile(join(root, 'settings.json'), '{"saved":true}');
            });
            operation.catch(error => failures.push(error));
        } catch {
            res.statusCode = 423; res.end('closed'); req.resume();
        }
    });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    const url = `http://127.0.0.1:${server.address().port}`;
    try {
        const first = await fetch(url, { method: 'POST', body: 'initial' });
        assert.equal(first.status, 200); await first.text(); await entered.promise;
        const quiescence = barrier.quiesce();
        assert.equal(barrier.status.state, 'closing');
        const late = await fetch(url, { method: 'POST', body: 'must-not-write' });
        assert.equal(late.status, 423); await late.text();
        continueWrite.resolve(); await quiescence;
        assert.equal(await readFile(join(root, 'settings.json'), 'utf8'), '{"saved":true}');
        assert.deepEqual(failures, []);
    } finally { continueWrite.resolve(); server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); await rm(root, { recursive: true }); }
});

for (const reason of [undefined, null, 0, false, '']) for (const childFailure of [false, true]) {
    test(`${childFailure ? 'child' : 'root'} rejection ${String(reason)} cannot be treated as success`, async () => {
        const barrier = create(); const handle = barrier.registerParticipant(descriptor, adapter());
        let caught = false;
        try {
            await barrier.run(handle, context => {
                if (childFailure) context.child(() => { throw reason; });
                else throw reason;
            });
        } catch (error) { caught = true; assert.equal(error, reason); }
        assert.equal(caught, true); assert.equal(barrier.status.state, 'failed');
        await assert.rejects(barrier.quiesce(), /quiesce-already-started/);
    });
}

test('rejecting asynchronous suspension is observed without an unhandled rejection', async () => {
    const barrier = create();
    barrier.registerParticipant(descriptor, adapter({ suspend: async () => { throw new Error('async-stop-failure'); } }));
    await assert.rejects(barrier.quiesce(), /suspend-not-stopped/);
    await tick(); assert.equal(barrier.status.state, 'failed');
});
