import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { pathToFileURL } from 'node:url';
const root = process.env.STSYNC_PATCHED_TREE;
if (!root) throw new Error('Missing actual patched candidate');
async function load({ enabled = true, exists = () => false, append, rename, info = () => {} } = {}) {
    const calls = [], callbacks = [], errors = [];
    const io = { existsSync: exists, renameSync: (...args) => { calls.push(['rename', ...args]); rename?.(...args); },
        appendFile: (...args) => { calls.push(['append', ...args.slice(0, 2)]); callbacks.push(args[2]); append?.(...args); } };
    const context = vm.createContext({ console: { info, log() {}, error(...args) { errors.push(args); } }, DATA_ROOT: '/fixture-data' });
    const synthetic = values => new vm.SyntheticModule(Object.keys(values), function () {
        for (const [key, value] of Object.entries(values)) this.setExport(key, value);
    }, { context });
    const mods = {
        'node:fs': synthetic({ default: io }), 'node:path': synthetic({ default: path }),
        '../express-common.js': synthetic({ getIpAddress: req => req.ip }),
        '../util.js': synthetic({ color: { yellow: x => x }, getConfigValue: () => enabled }),
    };
    const lifecycle = new vm.SourceTextModule(fs.readFileSync(path.join(root, 'src/stsync/access-log-lifecycle.mjs'), 'utf8'), { context });
    mods['../stsync/access-log-lifecycle.mjs'] = lifecycle;
    await lifecycle.link(s => mods[s]); await lifecycle.evaluate();
    const actual = new vm.SourceTextModule(fs.readFileSync(path.join(root, 'src/middleware/accessLogWriter.js'), 'utf8'), { context });
    await actual.link(s => mods[s]); await actual.evaluate();
    let nexts = 0;
    const middleware = actual.namespace.default();
    return { api: actual.namespace, calls, callbacks, errors,
        request(ip = '1', headers = {}) { middleware({ ip, headers }, { on() { throw new Error('response completion must not be used'); } }, () => { nexts++; }); },
        get nexts() { return nexts; } };
}
const turn = () => new Promise(resolve => setImmediate(resolve));
test('actual pre-auth middleware waits for callback, not next or response; closes knownIPs admission', async () => {
    const h = await load(); const c = h.api.enableAccessLogLifecycle(); h.api.migrateAccessLog();
    h.request(); h.request(); assert.equal(h.nexts, 2); assert.equal(h.calls.length, 1);
    c.stop(); const flight = c.drain(); assert.equal(c.drain(), flight);
    let done = false; flight.then(() => { done = true; });
    await turn(); assert.equal(done, false);
    h.request('2', { get 'user-agent'() { throw new Error('closed logger must not read request'); } });
    assert.equal(h.nexts, 3); assert.equal(h.calls.length, 1);
    h.callbacks[0](null); const r = await flight;
    assert.equal(r.scope, 'access-log-appends-and-startup-migration'); assert.equal(r.productionEligible, false);
    assert.equal(r.fullApplicationConsistency, false); assert.equal(r.externalWritersExcluded, false);
    c.stop(); assert.equal(c.state, 'drained'); h.callbacks[0](null); assert.equal(await c.drain(), r);
});
test('late append error rejects terminal drain and cannot recover', async () => {
    const h = await load(); const c = h.api.enableAccessLogLifecycle(); h.api.migrateAccessLog(); h.request(); c.stop();
    const p = c.drain(); h.callbacks[0](new Error('disk full'));
    await assert.rejects(p, /Access log drain failed/); assert.equal(c.state, 'failed');
    h.request('2'); assert.equal(h.calls.length, 1); assert.equal(c.drain(), p);
});
test('synchronous append exception is retained even when middleware caller catches it', async () => {
    const h = await load({ append() { throw new Error('sync append failure'); } });
    const c = h.api.enableAccessLogLifecycle(); h.api.migrateAccessLog();
    assert.throws(() => h.request(), /sync append/); c.stop(); await assert.rejects(c.drain());
});
test('reentrant stop during pre-append console logging still drains the admitted write', async () => {
    let c, p;
    const h = await load({ info() { c.stop(); p = c.drain(); } });
    c = h.api.enableAccessLogLifecycle(); h.api.migrateAccessLog(); h.request();
    assert.equal(h.callbacks.length, 1); let done = false; p.then(() => { done = true; });
    await turn(); assert.equal(done, false); h.callbacks[0](null); await p;
});
test('synchronous callback and reentrant stop cannot settle before whole admitted operation returns', async () => {
    let c, p;
    const h = await load({ append(target, text, callback) { c.stop(); p = c.drain(); callback(null); } });
    c = h.api.enableAccessLogLifecycle(); h.api.migrateAccessLog(); h.request(); await p;
    assert.equal(c.state, 'drained');
});
test('migration is tracked even when append logging is disabled', async () => {
    let c, p;
    const h = await load({ enabled: false, exists: x => x === 'access.log', rename() { c.stop(); p = c.drain(); } });
    c = h.api.enableAccessLogLifecycle(); h.api.migrateAccessLog(); h.request();
    await p; assert.equal(h.calls.length, 1); assert.equal(h.calls[0][0], 'rename'); assert.equal(h.nexts, 1);
});
test('migration exception remains fatal to drain despite original startup log-and-continue behavior', async () => {
    const h = await load({ exists: x => x === 'access.log', rename() { throw new Error('rename denied'); } });
    const c = h.api.enableAccessLogLifecycle(); h.api.migrateAccessLog(); assert.equal(h.errors.length, 1);
    c.stop(); await assert.rejects(c.drain());
});
test('missing startup cannot issue receipt, disabled and no-op startup can', async () => {
    const h = await load(); const c = h.api.enableAccessLogLifecycle(); c.stop(); await assert.rejects(c.drain());
    for (const exists of [() => false, () => true]) {
        const other = await load({ enabled: false, exists }); const d = other.api.enableAccessLogLifecycle();
        other.api.migrateAccessLog(); other.request(); d.stop(); await d.drain(); assert.equal(other.calls.length, 0);
    }
});
test('ordinary mode remains append-once, catches migration failure and does not gate next', async () => {
    const h = await load({ exists: x => x === 'access.log', rename() { throw new Error('ordinary failure'); } });
    h.api.migrateAccessLog(); h.request(); h.request(); assert.equal(h.nexts, 2);
    assert.equal(h.calls.filter(x => x[0] === 'append').length, 1); h.callbacks[0](new Error('ordinary append failure'));
    assert.equal(h.errors.length, 2); assert.throws(() => h.api.enableAccessLogLifecycle(), /startup activation/);
});
test('activation is once only and post-stop startup cannot be certified', async () => {
    const h = await load(); const c = h.api.enableAccessLogLifecycle();
    assert.throws(() => h.api.enableAccessLogLifecycle()); c.stop(); h.api.migrateAccessLog(); await assert.rejects(c.drain());
});
test('real Node filesystem append callback completes before receipt', async () => {
    const { createAccessLogLifecycle } = await import(pathToFileURL(path.join(root, 'src/stsync/access-log-lifecycle.mjs')));
    const os = await import('node:os');
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'stsync-access-log-'));
    const target = path.join(dir, 'access.log'); const c = createAccessLogLifecycle();
    c.migrate(() => {}); let callback = false;
    c.run(append => append(target, 'fixture-only\n', error => { assert.ifError(error); callback = true; }));
    c.stop(); await c.drain(); assert.equal(callback, true); assert.equal(fs.readFileSync(target, 'utf8'), 'fixture-only\n');
    // Dedicated test data is deliberately retained in the temporary directory.
});
test('nine-participant coordinator waits for actual access-log callback and times out safely', async () => {
    const { createScopedServerDrain } = await import(pathToFileURL(path.join(root, 'src/stsync/server-drain-coordinator.mjs')));
    function coordinator(c) {
        const bindings = {};
        for (const name of ['settings', 'chats', 'stats', 'characters', 'groups', 'worldInfo', 'uploads', 'heartbeat']) {
            const receipt = { scope: name, productionEligible: false };
            bindings[name] = { scope: name, controller: name === 'settings'
                ? { stopAndDrain: async () => receipt } : { stop() {}, drain: async () => receipt } };
        }
        bindings.accessLog = { scope: 'access-log-appends-and-startup-migration', controller: c };
        return createScopedServerDrain({ pageFence: { closeAdmission() {} }, bindings });
    }
    const h = await load(); const c = h.api.enableAccessLogLifecycle(); h.api.migrateAccessLog(); h.request();
    const server = coordinator(c); const p = server.stopAndDrain({ timeoutMs: 1000 });
    assert.equal(c.state, 'stopped'); h.callbacks[0](null); const receipt = await p; assert.equal(receipt.scopes.length, 9);
    const late = await load(); const d = late.api.enableAccessLogLifecycle(); late.api.migrateAccessLog(); late.request();
    const timed = coordinator(d); const failed = timed.stopAndDrain({ timeoutMs: 10 });
    await assert.rejects(failed, /Scoped server drain failed/); late.callbacks[0](null); await turn();
    assert.equal(timed.state, 'failed'); assert.equal(timed.stopAndDrain(), failed);
});
test('multiple admitted callbacks complete independently and error does not hide pending writes', async () => {
    const h = await load(); const c = h.api.enableAccessLogLifecycle(); h.api.migrateAccessLog(); h.request('1'); h.request('2');
    c.stop(); let settled = false; const p = c.drain(); p.then(() => { settled = true; }, () => { settled = true; });
    h.callbacks[0](new Error('first write failed')); await turn(); assert.equal(settled, false);
    h.callbacks[1](null); await assert.rejects(p); assert.equal(c.state, 'failed');
});
test('escaped append capability cannot start untracked late work', async () => {
    const { createAccessLogLifecycle } = await import(pathToFileURL(path.join(root, 'src/stsync/access-log-lifecycle.mjs')));
    const c = createAccessLogLifecycle(); c.migrate(() => {}); let captured;
    c.run(append => { captured = append; }); c.stop(); await c.drain();
    assert.throws(() => captured('/not-written', 'x', () => {}), /escaped/);
});

for (const entry of ['run', 'migrate']) for (const outcome of ['resolve', 'reject']) test(`asynchronous ${entry} is never certified after late ${outcome}`, async () => {
    const { createAccessLogLifecycle } = await import(pathToFileURL(path.join(root, 'src/stsync/access-log-lifecycle.mjs')));
    const c = createAccessLogLifecycle(); if (entry === 'run') c.migrate(() => {});
    let resolve, reject; const pending = new Promise((a,b) => { resolve=a; reject=b; });
    assert.throws(() => c[entry](() => pending), /Asynchronous access log operation/);
    c.stop(); const result = c.drain(); await assert.rejects(result, /Access log drain failed/);
    if (outcome === 'reject') reject(false); else resolve();
    await turn(); assert.equal(c.state, 'failed'); assert.equal(c.drain(), result);
});

test('throwing then inspection with a falsy error remains a sticky failure', async () => {
    const { createAccessLogLifecycle } = await import(pathToFileURL(path.join(root, 'src/stsync/access-log-lifecycle.mjs')));
    const c = createAccessLogLifecycle(); c.migrate(() => {});
    let threw=false;
    try { c.run(() => ({get then(){ throw false; }})); } catch(error) {threw=true;assert.equal(error,false);}
    assert.equal(threw,true);c.stop();await assert.rejects(c.drain(),error=>error.errors.includes(false));
});
