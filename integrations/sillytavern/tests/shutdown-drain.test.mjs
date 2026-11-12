import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import fs from 'node:fs';
import path from 'node:path';
import { chatBackupFixture, deferred, tick } from './helpers/chat-backup-fixture.mjs';
const tree = process.env.STSYNC_PATCHED_TREE;
const source = fs.readFileSync(path.join(tree, 'src/server-main.js'), 'utf8');
function fixture({ server = null, stats = async () => {}, cleanup = async () => {} } = {}) {
    const calls = [], listeners = new Map();
    const start = source.indexOf('    let isExiting = false;');
    const end = source.indexOf('    // Add private request filter.', start);
    assert.ok(start >= 0 && end > start);
    const context = vm.createContext({
        stsyncScopedServerDrain: server,
        statsOnExit: async () => { calls.push('stats'); await stats(); },
        cleanupPlugins: async () => { calls.push('plugins'); await cleanup(); },
        diskCache: { dispose() { calls.push('dispose'); } },
        setWindowTitle() { calls.push('title'); }, consoleTitle: 'test',
        console: { error() { calls.push('error'); } },
        process: { on(name, fn) { listeners.set(name, fn); }, exit(code = 0) { calls.push(['exit', code]); } },
    });
    vm.runInContext(source.slice(start, end), context);
    return { calls, listeners };
}
test('stock shutdown preserves stats then plugin cleanup', async () => {
    const f = fixture(); await f.listeners.get('SIGTERM')();
    assert.deepEqual(f.calls, ['stats', 'plugins', 'dispose', 'title', ['exit', 0]]);
});
test('candidate shutdown holds actual admitted chat save through integrity await and disk commit', async t => {
    const chats = await chatBackupFixture(t);
    await chats.save('initial-chat');
    const gate = deferred(); chats.integrityHook(() => gate.promise);
    const save = chats.save('shutdown-durable-chat');
    const f = fixture({ server: { stopAndDrain() { chats.control.stop(); return chats.control.drain(); } } });
    const exiting = f.listeners.get('SIGTERM')(); await tick();
    assert.deepEqual(f.calls, []);
    await assert.rejects(chats.save('late-chat'));
    gate.resolve(); await save; await exiting;
    assert.equal(chats.disk(), 'shutdown-durable-chat');
    assert.deepEqual(f.calls, ['plugins', 'dispose', 'title', ['exit', 0]]);
});
test('candidate never starts stats writer again after scoped flush', async () => {
    let drained = 0;
    const f = fixture({server: {async stopAndDrain() { drained++; }}, stats() { assert.fail('closed stats writer'); }});
    await f.listeners.get('SIGINT')(); assert.equal(drained, 1);
    assert.deepEqual(f.calls.at(-1), ['exit', 0]);
});
test('drain failure exits nonzero and does not claim successful cleanup', async () => {
    const f = fixture({server: {async stopAndDrain() { throw new Error('timeout'); }}});
    await f.listeners.get('SIGTERM')();
    assert.deepEqual(f.calls, ['error', 'title', ['exit', 1]]);
});
test('duplicate signals cannot run cleanup or terminate admitted work early', async () => {
    const gate = deferred(); let calls = 0;
    const f = fixture({server: {stopAndDrain() { calls++; return gate.promise; }}});
    const pending = f.listeners.get('SIGTERM')(); await f.listeners.get('SIGINT')();
    assert.equal(calls, 1); assert.deepEqual(f.calls, []);
    gate.resolve(); await pending; assert.equal(f.calls.filter(v => Array.isArray(v)).length, 1);
});
test('uncaught exception during an ongoing normal shutdown makes final exit nonzero', async () => {
    const gate = deferred(); const f = fixture({server: {stopAndDrain() { return gate.promise; }}});
    const pending = f.listeners.get('SIGTERM')(); f.listeners.get('uncaughtException')(new Error('fatal'));
    gate.resolve(); await pending; assert.deepEqual(f.calls.at(-1), ['exit', 1]);
});
test('plugin cleanup rejection is observed and exits nonzero', async () => {
    const f = fixture({server: {async stopAndDrain() {}}, cleanup: async () => { throw new Error('plugin'); }});
    await f.listeners.get('SIGTERM')(); assert.deepEqual(f.calls.at(-1), ['exit', 1]);
    assert.equal(f.calls.includes('dispose'), false);
});

test('real SIGTERM waits for actual chat disk commit before owned child exits', { timeout: 10000 }, async t => {
    const { fork } = await import('node:child_process');
    const { fileURLToPath } = await import('node:url');
    const child = fork(fileURLToPath(new URL('./helpers/shutdown-child.mjs', import.meta.url)), [],
        { execArgv: ['--experimental-vm-modules'], stdio: ['ignore', 'ignore', 'ignore', 'ipc'] });
    const waitMessage = key => new Promise((resolve, reject) => {
        const onMessage = value => { if (value[key]) { child.off('message', onMessage); child.off('exit', onExit); resolve(value); } };
        const onExit = () => { child.off('message', onMessage); reject(new Error('Child exited before ' + key)); };
        child.on('message', onMessage); child.once('exit', onExit);
    });
    let root;
    const closed = new Promise(resolve => child.once('exit', (code, signal) => resolve({ code, signal })));
    t.after(async () => { if (child.exitCode === null && child.signalCode === null) child.kill('SIGKILL'); await closed; if (root) fs.rmSync(root, {recursive:true,force:true}); });
    const ready = await waitMessage('ready'); root = ready.root;
    const stopped = waitMessage('stopped'); assert.equal(child.kill('SIGTERM'), true); await stopped;
    await new Promise(resolve => setTimeout(resolve, 30)); assert.equal(child.exitCode, null);
    assert.match(fs.readFileSync(ready.file, 'utf8'), /initial/);
    child.send('release'); assert.deepEqual(await closed, {code: 0, signal: null});
    assert.match(fs.readFileSync(ready.file, 'utf8'), /signal-save-complete/);
});
