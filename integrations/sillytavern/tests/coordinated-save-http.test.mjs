// Execute actual patched browser/server save functions over real isolated HTTP.
// Authentication, DOM, compression, lodash timing and atomic-write package are
// declared replacements. The complete patched settings module runs with real files.
// This is not a full browser/Express installation.
import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import fs from 'node:fs';
import { createServer } from 'node:http';
import { join, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { fixture as settingsFixture } from './helpers/settings-backup-fixture.mjs';

if (!process.env.STSYNC_PATCHED_TREE) throw new Error('Missing actual patched tree');
const tree = resolve(process.env.STSYNC_PATCHED_TREE);
const read = name => fs.readFileSync(join(tree, name), 'utf8');
const main = read('public/script.js');
const serverMain = read('src/server-main.js');
const { CandidatePageFence } = await import(pathToFileURL(join(tree, 'src/stsync/page-fence.mjs')));
const extract = (source, start, end) => {
    const a = source.indexOf(start); assert.notEqual(a, -1, start);
    const b = source.indexOf(end, a); assert.notEqual(b, -1, end);
    return source.slice(a, b).replace(/^export /gm, '');
};

async function fixture(t, failWrite = false, failBackup = false) {
    const order = [];
    const backend = await settingsFixture(t, { copyFailure: () => failBackup, writeFailure: () => {
        order.push('write-attempted');
        if (failWrite) throw new Error('fixture-disk-full');
    } });
    const root = backend.root;
    const target = join(root, 'settings.json'); fs.writeFileSync(target, '{"before":true}');
    const backups = backend.api.enableSettingsBackupLifecycle();
    const pageFence = new CandidatePageFence(); const session = {};
    let route, gate, save;
    const login = () => {};
    // Explicit report/control-disabled boundary: scheduled-save HTTP remains independent.
    const serverContext = { process: { env: {} }, cliArgs: {},
        createPinnedScopedCommandControl() { assert.fail('Disabled command boundary must not construct a transport'); },
        stsyncControl: null, stsyncControlEnabled: false, stsyncPageFence: pageFence, cacheBuster: { middleware() {} }, shouldRedirectToLogin: () => false,
        fs: { promises: { readFile: async () => '<html><head><title>fixture</title></head><body></body></html>' } },
        path: { join: (...parts) => parts.join('/') }, serverDirectory: '/fixture', requireLoginMiddleware: login,
        app: { get: (_, __, handler) => { route = handler; }, use: handler => { if (handler !== login) gate = handler; } },
    };
    vm.createContext(serverContext);
    // Evaluate the actual flag/preconditions and disabled command initializer.
    vm.runInContext(extract(serverMain, 'const stsyncCommandEnabled =', 'const stsyncControlEnabled =') + '\n'
        + extract(serverMain, 'const stsyncCommand =', '// Select only after the isolated command profile') + '\n'
        + extract(serverMain, 'const stsyncPrivateHost =', '// Start only after host'), serverContext);
    assert.equal(vm.runInContext('stsyncCommandEnabled', serverContext), false);
    assert.equal(vm.runInContext('stsyncCommand', serverContext), null);
    vm.runInContext(extract(serverMain, 'app.get(stsyncPageFence ?', '\n// Callback endpoint') + '\n'
        + extract(serverMain, 'app.use(requireLoginMiddleware);', "app.post('/api/ping'"), serverContext);
    save = backend.routes.get('/save');
    const server = createServer(async (req, res) => {
        req.user = { profile: { handle: 'alice' }, directories: backend.directories }; req.session = session;
        const reply = { status(code) { res.statusCode = code; return this; }, set(name, value) { res.setHeader(name, value); return this; },
            vary(value) { res.setHeader('Vary', value); return this; }, type() { return this; },
            send(value) { if (backend.events.some(item => item[0] === 'write')) order.push('file-written'); order.push('response-sent'); res.end(typeof value === 'string' ? value : JSON.stringify(value)); return this; },
            json(value) { res.end(JSON.stringify(value)); return this; } };
        if (req.url === '/') return route(req, reply);
        return gate(req, reply, () => {
            let body = '';
            req.on('data', chunk => { body += chunk; });
            req.on('end', () => { req.body = JSON.parse(body); save(req, reply); });
        });
    });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    t.after(async () => { server.closeAllConnections(); await new Promise(resolve => server.close(resolve));  });
    const url = `http://127.0.0.1:${server.address().port}`;
    const html = await (await fetch(url)).text();
    const token = html.match(/name="stsync-page-ticket" content="([A-Za-z0-9_-]{43})"/)[1];
    const timers = new Map(); let timerId = 0;
    const context = {
        document: { querySelectorAll: () => [{ getAttribute: () => token }] }, token: 'fixture-csrf',
        setTimeout: callback => { timers.set(++timerId, callback); return timerId; }, clearTimeout: id => timers.delete(id),
        fetch: async (path, options) => { order.push('request-started'); const response = await fetch(url + path, options); order.push('response-received'); order.push(`http-status:${response.status}`); return response; },
        debounce: callback => callback, DEFAULT_SAVE_EDIT_TIMEOUT: 100,
        console: { warn() {}, error() {} }, settingsReady: true,
        TempResponseLength: { isCustomized: () => false }, // Legacy save-only fixture: account writer is exercised separately.
        accountStorageSettingsOwner: { capture: () => null, confirm() {} },
        accountStorage: { getState: () => ({}) },
        getWorldInfoSettings: () => ({}), compressRequest: async value => value,
        eventSource: { emit: async () => order.push('settings-event') }, event_types: { SETTINGS_UPDATED: 'updated' },
        t: parts => parts.join(''), toastr: { error() {} },
    };
    for (const name of ['firstRun', 'currentVersion', 'name1', 'active_character', 'active_group', 'user_avatar',
        'amount_gen', 'max_context', 'main_api', 'textgen_settings', 'swipes', 'horde_settings', 'power_user',
        'extension_settings', 'tags', 'tag_map', 'nai_settings', 'kai_settings', 'oai_settings',
        'background_settings', 'proxies', 'selected_proxy', 'settings']) context[name] = {};
    vm.createContext(context);
    vm.runInContext([
        read('public/scripts/stsync-save-scheduler.js').replace('export const coreSaveScheduler', 'var coreSaveScheduler'),
        read('public/scripts/stsync-save-result.js').replace(/^export /m, ''),
        read('public/scripts/stsync-page-identity.js').replace(/^export /m, ''),
        extract(main, 'const stsyncPageHeaders =', '\nexport function getSlideToggleOptions'),
        extract(main, 'const ordinarySaveSettingsDebounced', '\nexport const saveCharacterDebounced'),
        extract(main, 'export async function saveSettings(', '\n/**\n * Sets the generation'),
    ].join('\n').replace(/^export /gm, ''), context);
    // Explicit already-initialized settings boundary; not a startup test.
    vm.runInContext('stsyncSettingsSaveInitialized=true;',context);
    context.coreSaveScheduler.enable({ epoch: token, currentEpoch: () => token });
    order.length = 0;
    return { context, pageFence, order, backend, backups, disk: () => JSON.parse(fs.readFileSync(target, 'utf8')) };
}

test('actual scheduled settings save crosses document gate and reaches disk before drain success', async t => {
    const f = await fixture(t); f.context.name1 = 'latest-fixture-user';
    f.context.saveSettingsDebounced(); f.context.coreSaveScheduler.stop();
    const result = await f.context.coreSaveScheduler.drain();
    assert.equal(result.status, 'saved'); assert.equal(result.unresolved, 0); assert.equal(result.candidateOnly, true);
    assert.equal(f.order.includes('http-status:200'), true); assert.equal(f.order.includes('write-attempted'), true);
    assert.equal(f.disk().username, 'latest-fixture-user');
    assert.ok(f.order.indexOf('file-written') < f.order.indexOf('response-received'));
    assert.ok(f.order.indexOf('response-received') < f.order.indexOf('settings-event'));
    f.pageFence.closeAdmission();
    const receipt = await f.backups.stopAndDrain();
    assert.equal(receipt.productionEligible, false);
    assert.equal(f.backend.events.filter(item => item[0] === 'copy').length, 1);
    assert.equal(f.pageFence.diagnostic.drainsRequests, false);
});

test('closing HTTP admission before final queued save fails without touching existing settings', async t => {
    const f = await fixture(t); f.context.saveSettingsDebounced(); f.context.coreSaveScheduler.stop(); f.pageFence.closeAdmission();
    const result = await f.context.coreSaveScheduler.drain();
    assert.equal(result.status, 'failed'); assert.equal(result.unresolved, 1);
    assert.deepEqual(f.disk(), { before: true }); assert.equal(f.order.includes('file-written'), false);
    assert.equal(f.order.includes('http-status:423'), true); assert.equal(f.order.includes('write-attempted'), false);
});

test('real HTTP server write error cannot become successful client scheduler drain', async t => {
    const f = await fixture(t, true); f.context.saveSettingsDebounced(); f.context.coreSaveScheduler.stop();
    const result = await f.context.coreSaveScheduler.drain();
    assert.equal(result.status, 'failed'); assert.equal(result.unresolved, 1);
    assert.deepEqual(f.disk(), { before: true }); assert.equal(f.order.includes('settings-event'), false);
    assert.equal(f.order.includes('http-status:500'), true); assert.equal(f.order.includes('write-attempted'), true);
    await assert.rejects(f.backups.stopAndDrain(), /Settings backup drain failed/);
});


test('server save success does not conceal a failed background settings backup drain', async t => {
    const f = await fixture(t, false, true);
    f.context.saveSettingsDebounced(); f.context.coreSaveScheduler.stop();
    const saved = await f.context.coreSaveScheduler.drain();
    assert.equal(saved.status, 'saved');
    assert.equal(f.order.includes('http-status:200'), true);
    f.pageFence.closeAdmission();
    await assert.rejects(f.backups.stopAndDrain(), /Settings backup drain failed/);
    assert.throws(() => f.backups.resume({}));
});
