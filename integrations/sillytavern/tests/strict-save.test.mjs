import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import vm from 'node:vm';

if (!process.env.STSYNC_PATCHED_TREE) throw new Error('Run run_checks.py with a pinned source tree; no fixture means failure, not skip.');
const tree = resolve(process.env.STSYNC_PATCHED_TREE);
const main = await readFile(resolve(tree, 'public/script.js'), 'utf8');
const group = await readFile(resolve(tree, 'public/scripts/group-chats.js'), 'utf8');
const helper = await readFile(resolve(tree, 'public/scripts/stsync-save-result.js'), 'utf8');
const extract = (text, start, end) => {
    const begin = text.indexOf(start); assert.notEqual(begin, -1, start);
    const finish = text.indexOf(end, begin); assert.notEqual(finish, -1, end);
    return text.slice(begin, finish).replace(/^export /, '');
};
const code = [helper.replace(/^export /m, ''),
    extract(main, 'export async function saveSettings(', '\n/**\n * Sets the generation'),
    extract(main, 'export async function saveChat({', '\n/**\n * Processes the avatar'),
    extract(main, 'export async function saveChatConditional(', '\n/**\n * Saves the chat to the server.\n * @param {FormData}'),
    extract(group, 'async function _save(', '\n// Group chats'),
    extract(group, 'async function saveGroupChat(', '\n/**\n * Renames a group member'),
    extract(group, 'export async function editGroup(', '\n/**\n * Unshallows all'),
].join('\n');

const success = (ok = true) => ({ ok, json: async () => ({ ok: true, result: 'ok' }) });

function fixture(overrides = {}) {
    const calls = [];
    const context = {
        coreSaveScheduler: { active: false, ordinary() {} },
        console: { warn() {}, error() {}, trace() {} },
        t: parts => parts.join(''), toastr: { error: () => calls.push('toast') },
        Popup: { show: { input: async () => { calls.push('popup'); return 'OVERWRITE'; } } },
        window: { location: { reload: () => calls.push('reload') } },
        compressRequest: async value => value,
        getRequestHeaders: () => ({}),
        fetch: async (url, request) => { calls.push({ url, request }); return success(); },
        settingsReady: true, saveSettingsDebounced: () => calls.push('settings-timer'),
        TempResponseLength: { isCustomized: () => false, restore: () => calls.push('restore') },
        accountStorage: { getState: () => ({}) }, getWorldInfoSettings: () => ({}),
        eventSource: { emit: async () => calls.push('settings-event') }, event_types: { SETTINGS_UPDATED: 'updated' },
        selected_group: null, this_chid: 0, characters: [{ name: 'test', chat: 'chat', avatar: 'test.png' }],
        name2: 'test', neutralCharacterName: 'neutral', chat_metadata: {}, chat: [{ mes: 'sample' }],
        isChatSaving: false, waitUntilCondition: async () => {}, DEFAULT_SAVE_EDIT_TIMEOUT: 50,
        cancelDebouncedChatSave: () => calls.push('cancel-chat-timer'),
        saveTokenCache: () => calls.push('token-cache'), saveItemizedPrompts: () => calls.push('prompt-cache'),
        getCurrentChatId: () => 'chat', getCharacters: async () => calls.push('reload-characters'),
        saveGroupDebounced: () => calls.push('group-timer'),
        groups: [{ id: 'group', chat_id: 'group-chat' }],
    };
    for (const name of ['firstRun', 'currentVersion', 'name1', 'active_character', 'active_group', 'user_avatar',
        'amount_gen', 'max_context', 'main_api', 'textgen_settings', 'swipes', 'horde_settings', 'power_user',
        'extension_settings', 'tags', 'tag_map', 'nai_settings', 'kai_settings', 'oai_settings',
        'background_settings', 'proxies', 'selected_proxy', 'settings']) context[name] = {};
    Object.assign(context, overrides);
    vm.createContext(context); vm.runInContext(code, context, { filename: 'actual-patched-functions.js' });
    return { context, calls };
}
const result = (value, status, reason = null) => {
    assert.equal(value?.status, status); assert.equal(value?.reason, reason);
    assert.equal(value?.scope, 'server-save-only'); assert.equal(Object.isFrozen(value), true);
};

test('strict settings return saved only after fetch and update event complete', async () => {
    const { context, calls } = fixture(); result(await context.saveSettings(0, { strict: true }), 'saved');
    assert.equal(calls[0].url, '/api/settings/save'); assert.equal(calls[1], 'settings-event');
});

test('settings readiness and temporary override defer without scheduling, restoring, or writing', async () => {
    for (const [overrides, reason] of [
        [{ settingsReady: false }, 'settings-not-ready'],
        [{ TempResponseLength: { isCustomized: () => true } }, 'temporary-override'],
    ]) {
        const { context, calls } = fixture(overrides);
        result(await context.saveSettings(100, { strict: true }), 'deferred', reason); assert.deepEqual(calls, []);
    }
});

for (const [name, fetch] of [
    ['HTTP failure', async () => ({ ok: false, statusText: 'disk-full' })],
    ['network rejection', async () => { throw new Error('offline'); }],
]) test(`strict saves report ${name} without prompting or forced retry`, async () => {
    const { context, calls } = fixture({ fetch });
    result(await context.saveSettings(0, { strict: true }), 'failed', 'settings-save-failed');
    result(await context.saveChat({ strict: true }), 'failed', name === 'HTTP failure' ? 'chat-http-failed' : 'chat-save-failed');
    result(await context.saveGroupChat('group', true, false, { strict: true }), 'failed', name === 'HTTP failure' ? 'group-chat-http-failed' : 'group-chat-save-failed');
    assert.deepEqual(calls, []);
});

test('serialization failure before fetch is a failure, not a fulfilled success', async () => {
    const { context, calls } = fixture({ accountStorage: { getState: () => { throw new Error('cannot-serialize'); } } });
    result(await context.saveSettings(0, { strict: true }), 'failed', 'settings-save-failed'); assert.deepEqual(calls, []);
});

test('strict chat rejects missing/temporary/group target', async () => {
    const { context, calls } = fixture({ characters: [{}] });
    result(await context.saveChat({ strict: true }), 'failed', 'chat-target-missing');
    context.name2 = 'neutral'; result(await context.saveChat({ strict: true }), 'failed', 'temporary-chat');
    context.selected_group = 'group'; result(await context.saveChat({ strict: true }), 'failed', 'group-chat-selected');
    assert.deepEqual(calls, []);
});

test('strict integrity error neither opens overwrite dialog nor reloads', async () => {
    const { context, calls } = fixture({ fetch: async () => ({ ok: false, json: async () => ({ error: 'integrity' }) }) });
    result(await context.saveChat({ strict: true }), 'failed', 'chat-http-failed');
    result(await context.saveGroupChat('group', true, false, { strict: true }), 'failed', 'group-chat-http-failed');
    assert.deepEqual(calls, []);
});

test('strict group waits for definition save instead of debounced enqueue', async () => {
    let complete;
    const pending = new Promise(resolve => { complete = resolve; });
    const calls = [];
    const { context } = fixture({ fetch: async url => { calls.push(url); if (url === '/api/groups/edit') await pending; return success(); } });
    let settled = false;
    const save = context.saveGroupChat('group', true, false, { strict: true }).then(value => { settled = true; return value; });
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(settled, false); assert.deepEqual(calls, ['/api/chats/group/save', '/api/groups/edit']);
    complete(); result(await save, 'saved');
});

test('strict group definition HTTP failure is not hidden by successful chat save', async () => {
    const { context, calls } = fixture({ fetch: async url => success(url !== '/api/groups/edit') });
    result(await context.saveGroupChat('group', true, false, { strict: true }), 'failed', 'group-http-failed');
    assert.deepEqual(calls, []);
});

test('strict group definition network failure is normalized', async () => {
    const { context } = fixture({ fetch: async url => { if (url === '/api/groups/edit') throw new Error('offline'); return success(); } });
    result(await context.saveGroupChat('group', true, false, { strict: true }), 'failed', 'group-save-failed');
});

test('strict group missing definition is failed rather than no-op', async () => {
    const { context } = fixture({ groups: [] });
    result(await context.saveGroupChat('group', true, false, { strict: true }), 'failed', 'group-target-missing');
    result(await context.editGroup('group', false, false, { strict: true }), 'failed', 'group-target-missing');
});

test('strict conditional timeout reports failure and never claims idle or saved', async () => {
    const { context, calls } = fixture({ isChatSaving: true, waitUntilCondition: async () => { throw new Error('timeout'); } });
    result(await context.saveChatConditional({ strict: true }), 'failed', 'chat-save-busy');
    assert.equal(context.isChatSaving, true); assert.deepEqual(calls, []);
});

test('strict conditional propagates outcome and clears busy without claiming IndexedDB coverage', async () => {
    const { context, calls } = fixture(); result(await context.saveChatConditional({ strict: true }), 'saved');
    assert.equal(context.isChatSaving, false);
    assert.equal(calls.includes('token-cache'), false); assert.equal(calls.includes('prompt-cache'), false);
    context.fetch = async () => ({ ok: false });
    result(await context.saveChatConditional({ strict: true }), 'failed', 'chat-http-failed');
    assert.equal(context.isChatSaving, false);
});

test('strict conditional group propagates both group save outcomes', async () => {
    const { context } = fixture({ selected_group: 'group', fetch: async url => success(url !== '/api/groups/edit') });
    result(await context.saveChatConditional({ strict: true }), 'failed', 'group-http-failed');
});

test('legacy successful saves keep undefined returns, cache calls, and group debounce', async () => {
    const { context, calls } = fixture();
    assert.equal(await context.saveSettings(), undefined); assert.equal(await context.saveChat(), undefined);
    assert.equal(await context.saveChatConditional(), undefined);
    assert.equal(await context.saveGroupChat('group', true), undefined);
    assert.equal(calls.includes('token-cache'), true); assert.equal(calls.includes('prompt-cache'), true);
    assert.equal(calls.includes('group-timer'), true);
});

test('legacy settings defer and retry behavior remains enabled', async () => {
    const { context, calls } = fixture({ settingsReady: false });
    assert.equal(await context.saveSettings(), undefined); assert.deepEqual(calls, ['settings-timer']);
});

test('legacy confirmed overwrite retains supplied snapshot on retry', async () => {
    const bodies = []; let count = 0;
    const { context } = fixture({ fetch: async (_, request) => { bodies.push(JSON.parse(request.body)); return ++count === 1 ? { ok: false, json: async () => ({ error: 'integrity' }) } : { ok: true }; } });
    await context.saveChat({ chatData: [{ mes: 'snapshot-not-current' }] });
    assert.equal(bodies.length, 2); assert.deepEqual(bodies[0].chat, bodies[1].chat); assert.equal(bodies[1].force, true);
});

for (const [name, json] of [
    ['HTTP 200 error body', async () => ({ error: 'disk-full' })],
    ['empty object', async () => ({})],
    ['null body', async () => null],
    ['malformed JSON', async () => { throw new SyntaxError('invalid-json'); }],
]) test(`strict saves reject ${name}`, async () => {
    const { context } = fixture({ fetch: async () => ({ ok: true, json }) });
    for (const call of [
        () => context.saveSettings(0, { strict: true }),
        () => context.saveChat({ strict: true }),
        () => context.saveGroupChat('group', true, false, { strict: true }),
        () => context.editGroup('group', true, false, { strict: true }),
    ]) assert.equal((await call()).status, 'failed');
});

const serverSettings = await readFile(resolve(tree, 'src/endpoints/settings.js'), 'utf8');
const serverSave = extract(serverSettings, "router.post('/save', function", '// Wintermute');
for (const throws of [false, true]) test(`actual patched settings route ${throws ? 'fails with 500' : 'returns explicit success'}`, () => {
    let handler; const writes = []; const response = { statusCode: 200, body: undefined,
        status(code) { this.statusCode = code; return this; }, send(body) { this.body = body; return this; } };
    vm.runInNewContext(serverSave, {
        router: { post: (_, fn) => { handler = fn; } }, path: { join: (...parts) => parts.join('/') },
        SETTINGS_FILE: 'settings.json', console: { error() {} },
        writeFileAtomicSync: (...args) => { if (throws) throw new Error('disk-full'); writes.push(args); },
        triggerAutoSave: () => {},
    });
    handler({ user: { directories: { root: '/test' }, profile: { handle: 'test' } }, body: { sample: true } }, response);
    assert.equal(response.statusCode, throws ? 500 : 200);
    assert.equal(response.body[throws ? 'error' : 'result'], throws ? 'settings-save-failed' : 'ok');
    assert.equal(writes.length, throws ? 0 : 1);
});
