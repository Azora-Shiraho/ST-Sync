import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { PassThrough } from 'node:stream';
import { createRequire } from 'node:module';
import { pathToFileURL } from 'node:url';
import { chatBackupFixture } from './helpers/chat-backup-fixture.mjs';
import { verifySourceFixture } from './vendor/multer-source/verify-source-fixture.mjs';

const tree = process.env.STSYNC_PATCHED_TREE;
const runtime = await import(pathToFileURL(path.join(tree, 'src/stsync/character-upload-lifecycle.mjs')));
const { createCharacterDiskLifecycle } = await import(pathToFileURL(path.join(tree, 'src/stsync/character-disk-lifecycle.mjs')));
verifySourceFixture();
const require = createRequire(new URL('./vendor/multer-source/source-fixture/entry.cjs', import.meta.url));
const multer = runtime.bindPinnedUploadDependency(require('multer'), require);
const boundary = 'stsync-chat-import-20261111';
const payload = '{"user_name":"User"}\n{"name":"Character","mes":"synthetic"}\n';
const field = (name, value) => `--${boundary}\r\nContent-Disposition: form-data; name="${name}"\r\n\r\n${value}\r\n`;
const file = (value = payload, name = 'avatar') => `--${boundary}\r\nContent-Disposition: form-data; name="${name}"; filename="chat.jsonl"\r\nContent-Type: application/octet-stream\r\n\r\n${value}\r\n`;
const end = `--${boundary}--\r\n`;
const body = (value = payload, format = 'jsonl') => field('file_type', format) + field('avatar_url', 'card.png') + field('character_name', 'Character') + field('user_name', 'User') + file(value) + end;
function response() { return { code: 200, headersSent: false, status(code) { this.code = code; return this; }, send(value) { this.headersSent = true; this.body = value; return this; }, sendStatus(code) { this.code = code; this.headersSent = true; return this; } }; }
async function fixture(t, options = {}) {
    const f = await chatBackupFixture(t, options);
    const uploads = path.join(f.root, 'uploads'), chats = path.join(f.root, 'chats'), groups = path.join(f.root, 'groups');
    fs.mkdirSync(uploads); fs.mkdirSync(chats); fs.mkdirSync(groups); fs.mkdirSync(path.join(chats, 'card'));
    const character = createCharacterDiskLifecycle({ clearInterval() {} });
    const upload = runtime.createCharacterUploadLifecycle({ multer, destination: uploads, characterController: character, chatController: f.control });
    const req = Object.assign(new PassThrough(), { method: 'POST', path: '/api/chats/import', headers: { 'content-type': `multipart/form-data; boundary=${boundary}`, 'transfer-encoding': 'chunked' }, user: { directories: { chats, groupChats: groups } } });
    const res = response();
    const start = () => upload.middleware(req, res, () => f.routes.get(req.path.slice('/api/chats'.length))(req, res));
    return { ...f, uploads, chats, groups, character, upload, req, res, start };
}
for (const route of ['/import', '/group/import']) {
    test(`stopped direct actual ${route} cannot write target or remove unowned temp`, async t => {
        const f = await fixture(t); const temporary = path.join(f.uploads, 'unowned'); fs.writeFileSync(temporary, payload);
        f.control.stop();
        await f.routes.get(route)({ body: { file_type: 'jsonl', avatar_url: 'card.png', character_name: 'Character', user_name: 'User' }, file: { destination: f.uploads, filename: 'unowned' }, user: f.req.user }, response());
        assert.equal(fs.existsSync(temporary), true);
        assert.deepEqual(fs.readdirSync(f.groups), []); assert.deepEqual(fs.readdirSync(path.join(f.chats, 'card')), []);
    });
}
test('real multipart parser reaches actual chat handler and drains cleanup', async t => {
    const f = await fixture(t); const task = f.start(); f.req.end(body()); await task;
    assert.equal(f.res.code, 200); assert.equal(f.res.body.res, true);
    f.control.stop(); await f.control.drain(); await f.upload.drain();
    assert.deepEqual(fs.readdirSync(f.uploads), []);
    assert.equal(fs.readFileSync(path.join(f.chats, 'card', f.res.body.fileNames[0]), 'utf8'), payload);
});
const tick = () => new Promise(resolve => setImmediate(resolve));
function gate() { let resolve; const promise = new Promise(done => { resolve = done; }); return { promise, resolve }; }
async function until(predicate) { for (let i = 0; i < 1000; i++) { if (await predicate()) return; await new Promise(resolve => setTimeout(resolve, 1)); } throw new Error('Timed out waiting for fixture state'); }
async function failed(f, task) {
    await assert.rejects(task, /Chat upload failed/);
    f.control.stop(); await assert.rejects(f.control.drain(), /drain failed/); await assert.rejects(f.control.drain(), /drain failed/);
    await assert.rejects(f.upload.drain(), /drain failed/); assert.throws(() => f.control.resume({}), /Invalid/);
}
for (const route of ['/import', '/group/import']) {
    test(`real ${route} parser reserves chat root before partial staging and stops new admission`, async t => {
        const f = await fixture(t); f.req.path = '/api/chats' + route;
        const task = f.start(); const bytes = body(); f.req.write(bytes.slice(0, -end.length - 2));
        await until(() => fs.readdirSync(f.uploads).length === 1);
        f.control.stop(); f.upload.stop(); let chatDone = false, uploadDone = false;
        const chatDrain = f.control.drain().then(value => { chatDone = true; return value; });
        const uploadDrain = f.upload.drain().then(value => { uploadDone = true; return value; });
        await tick(); assert.equal(chatDone, false); assert.equal(uploadDone, false);
        f.req.end(bytes.slice(-end.length - 2)); await task; await chatDrain; await uploadDrain;
        assert.equal(f.res.code, 200); assert.ok(f.res.body.res); assert.deepEqual(fs.readdirSync(f.uploads), []);
        assert.equal(fs.readdirSync(route === '/import' ? path.join(f.chats, 'card') : f.groups).length, 1);
        assert.equal((await f.upload.drain()).scope, runtime.UPLOAD_SCOPE);
    });
    test(`real ${route} waits owned unlink after response and both drains retain cleanup failure`, async t => {
        const f = await fixture(t); f.req.path = '/api/chats' + route;
        const reached = gate(), release = gate(), original = fs.promises.unlink;
        fs.promises.unlink = async filename => { if (path.dirname(filename) === f.uploads) { reached.resolve(); await release.promise; throw new Error('synthetic cleanup denied'); } return original(filename); };
        t.after(() => { fs.promises.unlink = original; release.resolve(); });
        const task = f.start(); task.catch(() => {}); f.req.end(body()); await reached.promise;
        assert.equal(f.res.headersSent, true); assert.ok(f.res.body.res);
        f.control.stop(); let chatDone = false, uploadDone = false;
        const chatDrain = f.control.drain().finally(() => { chatDone = true; }); chatDrain.catch(() => {});
        const uploadDrain = f.upload.drain().finally(() => { uploadDone = true; }); uploadDrain.catch(() => {});
        await tick(); assert.equal(chatDone, false); assert.equal(uploadDone, false);
        release.resolve(); await failed(f, task); assert.equal(fs.readdirSync(f.uploads).length, 1);
        assert.equal(fs.readdirSync(route === '/import' ? path.join(f.chats, 'card') : f.groups).length, 1);
    });
    test(`actual ${route} caught target-copy failure poisons both lifecycles despite HTTP 200`, async t => {
        const f = await fixture(t, { fsOverrides: { copyFileSync() { throw new Error('target full'); } } }); f.req.path = '/api/chats' + route;
        const task = f.start(); f.req.end(body()); await failed(f, task);
        assert.equal(f.res.code, 200); assert.equal(f.res.body.error, true); assert.deepEqual(fs.readdirSync(f.uploads), []);
    });
}
for (const [name, data, format] of [
    ['malformed JSON', '{broken', 'json'], ['unknown JSON', '{}', 'json'], ['invalid JSONL header', '{}\n', 'jsonl'],
    ['unsupported type', payload, 'txt'], ['upstream CAI conversion failure', JSON.stringify({ histories: { histories: [{ msgs: [] }] } }), 'json'],
]) {
    test(`${name} remains failed after real parsing, legacy response and cleanup`, async t => {
        const f = await fixture(t); const task = f.start(); f.req.end(body(data, format)); await failed(f, task);
        assert.equal(f.res.body.error, true); assert.equal(f.res.code, format === 'txt' ? 400 : 200);
        assert.deepEqual(fs.readdirSync(f.uploads), []); assert.deepEqual(fs.readdirSync(path.join(f.chats, 'card')), []);
    });
}
for (const [name, data] of [
    ['Ooba', { data_visible: [['question', 'reply']] }], ['Agnai', { messages: [{ userId: 'u', msg: 'question' }, { msg: 'reply' }] }],
]) {
    test(`actual ${name} JSON converter writes through atomic boundary and owned cleanup`, async t => {
        let writes = 0;
        const f = await fixture(t, { atomicWrite(filename, bytes) { writes++; fs.writeFileSync(filename, bytes); } });
        const task = f.start(); f.req.end(body(JSON.stringify(data), 'json')); await task;
        assert.equal(writes, 1); assert.equal(f.res.body.res, true); assert.deepEqual(fs.readdirSync(f.uploads), []);
        const bytes = fs.readFileSync(path.join(f.chats, 'card', f.res.body.fileNames[0]), 'utf8');
        assert.match(bytes, /question/); assert.match(bytes, /reply/); f.control.stop(); await f.control.drain(); await f.upload.drain();
    });
}
test('actual JSON atomic target failure remains latched after catch and owned cleanup', async t => {
    const f = await fixture(t, { atomicWrite() { throw new Error('atomic write failed'); } });
    const task = f.start(); f.req.end(body(JSON.stringify({ messages: [] }), 'json')); await failed(f, task);
    assert.equal(f.res.body.error, true); assert.deepEqual(fs.readdirSync(f.uploads), []);
});
for (const [name, multipart] of [
    ['truncated upload', body().slice(0, -end.length)], ['unexpected field', file(payload, 'wrong') + end],
    ['duplicate file', file() + file() + end], ['missing file', field('avatar_url', 'card.png') + end],
]) {
    test(`chat import ${name} fails and cannot leave private staging behind`, async t => {
        const f = await fixture(t); const task = f.start(); f.req.end(multipart); await failed(f, task);
        assert.deepEqual(fs.readdirSync(f.uploads), []); assert.deepEqual(fs.readdirSync(path.join(f.chats, 'card')), []);
    });
}
test('request abort during real partial chat upload waits disk closure and latches failure', async t => {
    const f = await fixture(t); const task = f.start(); task.catch(() => {});
    f.req.write(body('x'.repeat(100000)).slice(0, -end.length - 2)); await until(() => fs.readdirSync(f.uploads).length === 1);
    f.req.emit('aborted'); f.req.destroy(); await failed(f, task); assert.deepEqual(fs.readdirSync(f.uploads), []);
});
test('middleware rejection before actual import handler cannot masquerade as completed business', async t => {
    const f = await fixture(t, { routeMiddleware(route, handlers) { return route === '/import' ? (_req, res) => res.sendStatus(400) : handlers.at(-1); } });
    const task = f.start(); f.req.end(body()); await failed(f, task);
    assert.equal(f.res.code, 400); assert.deepEqual(fs.readdirSync(f.uploads), []); assert.deepEqual(fs.readdirSync(path.join(f.chats, 'card')), []);
});
test('path validation rejection before target write is retained, not inferred from response', async t => {
    const f = await fixture(t, { utilOverrides: { isPathUnderParent: () => false } });
    const task = f.start(); f.req.end(body()); await failed(f, task); assert.equal(f.res.code, 400); assert.deepEqual(fs.readdirSync(f.uploads), []);
});
for (const closed of ['upload', 'chat']) {
    test(`${closed} admission closed before parsing cannot consume multipart or create a file`, async t => {
        const f = await fixture(t); if (closed === 'upload') f.upload.stop(); else f.control.stop();
        const task = f.start(); if (task?.then) await assert.rejects(task, /closed/);
        assert.equal(f.req.readableFlowing, null); assert.equal(f.res.code, 503); assert.deepEqual(fs.readdirSync(f.uploads), []);
        assert.equal(f.req.listenerCount('aborted'), 0);
    });
}
test('unsupported chat route alias rejects before parser without claiming a wider scope', async t => {
    const f = await fixture(t); f.req.path += '/'; f.start(); assert.equal(f.res.code, 503); assert.equal(f.req.readableFlowing, null); assert.deepEqual(fs.readdirSync(f.uploads), []);
});
test('transport failure after real handler response is observed without a second send', async t => {
    const f = await fixture(t); let sends = 0;
    f.res.send = function () { sends++; this.headersSent = true; throw new Error('late transport failure'); };
    const task = f.start(); f.req.end(body()); await failed(f, task); assert.equal(sends, 1); assert.deepEqual(fs.readdirSync(f.uploads), []);
});
test('owned cleanup refuses a replaced inode and does not remove unrelated content', async t => {
    const f = await fixture(t); let replacement;
    f.res.send = function (value) {
        this.headersSent = true; this.body = value; replacement = f.req.file.path;
        fs.renameSync(replacement, replacement + '.saved'); fs.writeFileSync(replacement, 'unrelated replacement'); return this;
    };
    const task = f.start(); f.req.end(body()); await failed(f, task);
    assert.equal(fs.readFileSync(replacement, 'utf8'), 'unrelated replacement'); assert.equal(fs.readFileSync(replacement + '.saved', 'utf8'), payload);
});
for (const route of ['/import', '/group/import']) {
    test(`ordinary actual ${route} keeps its response, sync return and temporary deletion`, async t => {
        const f = await fixture(t, { enabled: false }); fs.writeFileSync(path.join(f.uploads, 'legacy'), payload); const res = response();
        const result = f.routes.get(route)({ body: { file_type: 'jsonl', avatar_url: 'card.png', character_name: 'Character', user_name: 'User' }, file: { destination: f.uploads, filename: 'legacy' }, user: f.req.user }, res);
        assert.equal(result, route === '/import' ? undefined : res); assert.ok(res.body.res); assert.equal(res.code, 200); assert.deepEqual(fs.readdirSync(f.uploads), []);
        assert.throws(() => f.ns.enableChatBackupLifecycle(), /before chat saves/);
    });
}
test('ordinary unknown import type keeps its legacy undefined return and unhandled temp', async t => {
    const f = await fixture(t, { enabled: false }); const temporary = path.join(f.uploads, 'legacy'); fs.writeFileSync(temporary, payload); const res = response();
    const result = f.routes.get('/import')({ body: { file_type: 'unknown', avatar_url: 'card.png' }, file: { destination: f.uploads, filename: 'legacy' }, user: f.req.user }, res);
    assert.equal(result, undefined); assert.equal(res.headersSent, false); assert.equal(fs.existsSync(temporary), true);
});
test('real loopback HTTP multipart reaches actual group import and retains cleanup beyond response', async t => {
    const http = await import('node:http'); const f = await fixture(t); const completed = gate(), release = gate(), reached = gate();
    const original = fs.promises.unlink; let operation;
    fs.promises.unlink = async filename => { if (path.dirname(filename) === f.uploads) { reached.resolve(); await release.promise; } return original(filename); };
    t.after(() => { fs.promises.unlink = original; release.resolve(); });
    const server = http.createServer((req, res) => {
        req.path = '/api/chats/group/import'; req.user = f.req.user;
        // HTTP is real. Express path dispatch and response helpers remain explicit doubles.
        res.status = function (code) { this.statusCode = code; return this; };
        res.send = function (value) { this.end(JSON.stringify(value)); return this; };
        res.sendStatus = function (code) { this.statusCode = code; this.end(); return this; };
        operation = f.upload.middleware(req, res, () => f.routes.get('/group/import')(req, res));
        operation.then(completed.resolve, completed.resolve);
    });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); t.after(() => new Promise(resolve => server.close(resolve)));
    const bytes = body();
    const result = await new Promise((resolve, reject) => {
        const request = http.request({ host: '127.0.0.1', port: server.address().port, path: '/api/chats/group/import', method: 'POST', headers: { 'content-type': `multipart/form-data; boundary=${boundary}`, 'content-length': Buffer.byteLength(bytes) } }, res => {
            let data = ''; res.on('data', chunk => { data += chunk; }); res.on('end', () => resolve({ code: res.statusCode, body: JSON.parse(data) }));
        }); request.on('error', reject); request.end(bytes);
    });
    await reached.promise; assert.equal(result.code, 200); assert.equal(result.body.res, 'date');
    f.control.stop(); let done = false; const drain = f.control.drain().then(() => { done = true; }); await tick(); assert.equal(done, false);
    release.resolve(); await completed.promise; await operation; await drain; await f.upload.drain(); assert.deepEqual(fs.readdirSync(f.uploads), []);
    assert.equal(fs.readFileSync(path.join(f.groups, 'date.jsonl'), 'utf8'), payload);
});
test('duplicate claim cannot execute a second operation and remains failed even if caller catches it', async t => {
    let duplicateRan = false;
    const f = await fixture(t, { routeMiddleware(route, handlers) {
        const handler = handlers.at(-1);
        return route !== '/import' ? handler : (req, res) => {
            const operation = handler(req, res);
            assert.throws(() => runtime.runChatUploadOperation(req, () => { duplicateRan = true; }), /Invalid chat upload business handoff/);
            return operation;
        };
    } });
    const task = f.start(); f.req.end(body()); await failed(f, task); assert.equal(duplicateRan, false); assert.deepEqual(fs.readdirSync(f.uploads), []);
});
test('delayed claim while cleanup is pending is rejected and cannot clear root failure', async t => {
    const f = await fixture(t); const reached = gate(), release = gate(), original = fs.promises.unlink; let delayedRan = false;
    fs.promises.unlink = async filename => { if (path.dirname(filename) === f.uploads) { reached.resolve(); await release.promise; } return original(filename); };
    t.after(() => { fs.promises.unlink = original; release.resolve(); });
    const task = f.start(); task.catch(() => {}); f.req.end(body()); await reached.promise;
    assert.throws(() => runtime.runChatUploadOperation(f.req, () => { delayedRan = true; }), /handoff is closed/);
    release.resolve(); await failed(f, task); assert.equal(delayedRan, false);
    assert.throws(() => runtime.runChatUploadOperation(f.req, () => assert.fail()), /requires an admitted multipart upload/);
});
test('handler exception before its legacy try is not cleared by the response fallback', async t => {
    const f = await fixture(t); const task = f.start(); f.req.end(field('file_type', 'jsonl') + file() + end);
    await failed(f, task); assert.equal(f.res.code, 503); assert.equal(f.res.body.error, true); assert.deepEqual(fs.readdirSync(f.uploads), []);
});
test('character-only binding and combined startup binding advertise exact separate scopes', async t => {
    const f = await fixture(t);
    const characterOnly = runtime.createCharacterUploadLifecycle({ multer, destination: f.uploads, characterController: f.character });
    assert.equal(characterOnly.scope, runtime.CHARACTER_UPLOAD_SCOPE); assert.equal((await characterOnly.drain()).scope, runtime.CHARACTER_UPLOAD_SCOPE);
    assert.equal(f.upload.scope, runtime.UPLOAD_SCOPE); assert.equal((await f.upload.drain()).scope, runtime.UPLOAD_SCOPE);
    const source = fs.readFileSync(path.join(tree, 'src/server-main.js'), 'utf8');
    assert.match(source, /characterController: stsyncCharacterDrain, chatController: stsyncBackupDrain\.chats/);
    assert.match(source, /uploads: \{ controller: stsyncUploadDrain, scope: UPLOAD_SCOPE \}/);
    const scope = source.match(/chats: \{ controller: stsyncBackupDrain\.chats, scope: '([^']+)' \}/)[1];
    f.control.stop(); assert.equal((await f.control.drain()).scope, scope);
});
test('dispatch throw after a valid claim cannot release the root before the business promise settles', async t => {
    const f = await fixture(t); const release = gate(), claimed = gate(); t.after(() => release.resolve());
    const task = f.upload.middleware(f.req, f.res, () => {
        runtime.runChatUploadOperation(f.req, async () => { claimed.resolve(); await release.promise; assert.equal(fs.readFileSync(f.req.file.path, 'utf8'), payload); });
        throw new Error('synthetic dispatch failure after claim');
    });
    task.catch(() => {}); f.req.end(body()); await claimed.promise; f.control.stop(); let done = false;
    const drain = f.control.drain().finally(() => { done = true; }); drain.catch(() => {});
    await new Promise(resolve => setTimeout(resolve, 50));
    assert.equal(done, false); assert.equal(fs.readdirSync(f.uploads).length, 1);
    release.resolve(); await failed(f, task); assert.deepEqual(fs.readdirSync(f.uploads), []);
});
