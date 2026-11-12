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
const scheduler = await readFile(resolve(tree, 'public/scripts/stsync-save-scheduler.js'), 'utf8');
const extensions = await readFile(resolve(tree, 'public/scripts/extensions.js'), 'utf8');
const code = [scheduler.replace('export const coreSaveScheduler', 'var coreSaveScheduler'), helper.replace(/^export /m, ''),
    extract(main, 'export async function saveSettings(', '\n/**\n * Sets the generation'),
    extract(main, 'export async function saveChat({', '\n/**\n * Processes the avatar'),
    extract(main, 'export function scheduleMetadataForSync(', '\n/**\n * Saves the chat to the server.\n * @param {FormData}'),
    extract(group, 'async function _save(', '\n// Group chats'),
    extract(group, 'async function saveGroupChat(', '\n/**\n * Renames a group member'),
    extract(group, 'export async function editGroup(', '\n/**\n * Unshallows all'),
    extract(main, 'const ordinarySaveSettingsDebounced', '\nexport const saveCharacterDebounced'),
    extract(main, 'export function saveChatDebounced()', '\n/**'),
    extract(main, 'export function cancelDebouncedChatSave()', '\n/**'),
    extract(main, 'export async function saveMetadata(', '\nexport function scheduleMetadataForSync'),
    extract(extensions, 'export function cancelDebouncedMetadataSave()', '\n/**'),
].join('\n').replace(/^export /gm, '');

const success = (ok = true) => ({ ok, json: async () => ({ ok: true, result: 'ok' }) });

function fixture(overrides = {}) {
    const calls = [];
    const timers = new Map(); let timerId = 0;
    const context = {
        console: { warn() {}, error() {}, trace() {}, debug() {} },
        setTimeout: fn => { timers.set(++timerId, fn); return timerId; },
        clearTimeout: id => timers.delete(id),
        debounce: fn => (...args) => { calls.push('ordinary-debounce'); return fn(...args); },
        debounce_timeout: { relaxed: 50 }, chatSaveTimeout: null, saveMetadataTimeout: null,
        getContext: () => ({ groupId: null, characterId: 0, saveMetadata: async () => calls.push('ordinary-metadata') }),
        t: parts => parts.join(''), toastr: { error: () => calls.push('toast') },
        Popup: { show: { input: async () => { calls.push('popup'); return 'OVERWRITE'; } } },
        window: { location: { reload: () => calls.push('reload') } },
        compressRequest: async value => value,
        getRequestHeaders: () => ({}),
        fetch: async (url, request) => { calls.push({ url, request }); return success(); },
        settingsReady: true, saveSettingsDebounced: () => calls.push('settings-timer'),
        TempResponseLength: { isCustomized: () => false, restore: () => calls.push('restore') },
        // Legacy save-only fixture: account writer is exercised separately.
        accountStorageSettingsOwner: { capture: () => null, confirm() {} },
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
    // This unit fixture represents completed settings loading; startup is covered separately.
    vm.runInContext('stsyncSettingsSaveInitialized=true;',context);
    let epoch = 1;
    return { context, calls, timers, enable: () => context.coreSaveScheduler.enable({ epoch, currentEpoch: () => epoch }),
        advance: () => ++epoch, tick: () => { const tasks = [...timers.values()]; timers.clear(); tasks.forEach(fn => fn()); } };
}
const result = (value, status, reason = null) => {
    assert.equal(value?.status, status); assert.equal(value?.reason, reason);
    assert.equal(value?.scope, 'server-save-only'); assert.equal(Object.isFrozen(value), true);
};

// These tests execute the patched pinned functions above. Browser UI, fetch transport,
// event bus, storage, timers and third-party imports are declared VM stubs, not a real browser.
const turn = () => new Promise(resolve => setImmediate(resolve));
async function drain(f) { f.context.coreSaveScheduler.stop(); return f.context.coreSaveScheduler.drain(); }
test('real settings/chat/metadata scheduling drains strict requests after synchronous stop', async () => {
    const f = fixture(); f.enable();
    f.context.saveSettingsDebounced(); f.context.saveChatDebounced(); f.context.saveMetadataDebounced();
    assert.equal(f.timers.size, 3); assert.equal(f.calls.length, 0);
    const outcome = await drain(f);
    assert.equal(outcome.status, 'saved'); assert.equal(outcome.unresolved, 0); assert.equal(f.timers.size, 0);
    assert.deepEqual(f.calls.filter(x => x.url).map(x => x.url), ['/api/settings/save', '/api/chats/save', '/api/chats/save']);
    assert.equal(f.calls.includes('token-cache'), false);
});
test('drain waits for actual in-flight save and queued metadata, not timer cancellation', async () => {
    let release; const gate = new Promise(r => release = r); let requests = 0;
    const f = fixture({ fetch: async () => { ++requests; await gate; return success(); } }); f.enable();
    f.context.saveChatDebounced(); f.tick(); await turn(); assert.equal(requests, 1);
    f.context.saveMetadataDebounced(); let done = false;
    const pending = drain(f).then(r => { done = true; return r; }); await turn(); assert.equal(done, false);
    release(); assert.equal((await pending).status, 'saved'); assert.equal(requests, 2);
});
test('direct core entry is included in in-flight drain', async () => {
    let release; const gate = new Promise(r => release = r);
    const f = fixture({ fetch: async () => { await gate; return success(); } }); f.enable();
    const direct = f.context.saveSettings(); await turn(); let done = false;
    const pending = drain(f).then(r => { done = true; return r; }); await turn(); assert.equal(done, false);
    release(); assert.equal((await direct).status, 'saved'); assert.equal((await pending).status, 'saved');
});
test('same character different chat refuses instead of saving wrong chat or dropping dirty queue', async () => {
    let chatId = 'first'; const f = fixture({ getCurrentChatId: () => chatId }); f.enable();
    f.context.saveChatDebounced(); chatId = 'second';
    assert.equal(f.context.saveChatDebounced().status, 'failed');
    const r = await drain(f); assert.equal(r.reason, 'unsaved-context-changed'); assert.equal(r.unresolved, 1); assert.equal(f.calls.length, 0);
});
test('metadata checks actual chat id, not only character/group', async () => {
    let chatId = 'first'; const f = fixture({ getCurrentChatId: () => chatId }); f.enable();
    f.context.saveMetadataDebounced(); chatId = 'second';
    const r = await drain(f); assert.equal(r.reason, 'unsaved-context-changed'); assert.equal(r.unresolved, 1);
});
test('cancellation keeps dirty obligation and closes unsuccessfully', async () => {
    for (const [save, cancel] of [['saveChatDebounced','cancelDebouncedChatSave'], ['saveMetadataDebounced','cancelDebouncedMetadataSave']]) {
        const f = fixture(); f.enable(); f.context[save](); assert.equal(f.context[cancel]().reason, 'unsaved-save-cancelled');
        const r = await drain(f); assert.equal(r.status, 'failed'); assert.equal(r.unresolved, 1);
    }
});
test('closed scheduling is sticky failure, including after successful drain', async () => {
    const f = fixture(); f.enable(); assert.equal((await drain(f)).status, 'saved');
    assert.equal(f.context.saveSettingsDebounced().reason, 'scheduler-closed');
    assert.equal((await f.context.saveChatConditional()).status, 'failed');
    assert.equal((await drain(f)).status, 'failed'); assert.equal(f.calls.length, 0);
});
test('epoch changed before dispatch or during request never reports saved', async () => {
    const f = fixture(); f.enable(); f.context.saveSettingsDebounced(); f.advance();
    assert.equal((await drain(f)).reason, 'stale-epoch'); assert.equal(f.calls.length, 0);
    let release; const gate = new Promise(r => release = r);
    const g = fixture({ fetch: async () => { await gate; return success(); } }); g.enable();
    g.context.saveChatDebounced(); g.tick(); await turn(); g.advance(); release();
    const r = await drain(g); assert.equal(r.reason, 'stale-epoch'); assert.equal(r.unresolved, 1);
});
test('strict HTTP errors, false 200, readiness and thrown operations remain failed', async () => {
    for (const override of [ { fetch: async () => ({ ok: false }) }, { fetch: async () => ({ ok: true, json: async () => ({}) }) },
        { settingsReady: false }, { fetch: async () => { throw Error('offline'); } } ]) {
        const f = fixture(override); f.enable(); f.context.saveSettingsDebounced(); f.tick(); await turn();
        const r = await drain(f); assert.equal(r.status, 'failed'); assert.equal(r.unresolved, 1);
    }
});
test('coalescing runs one real save and exposes no unhandled rejection', async () => {
    const rejected = []; const listener = x => rejected.push(x); process.on('unhandledRejection', listener);
    try {
        const f = fixture({ fetch: async () => { throw Error('offline'); } }); f.enable();
        f.context.saveChatDebounced(); f.context.saveChatDebounced(); assert.equal(f.timers.size, 1);
        f.tick(); await turn(); await turn(); assert.equal((await drain(f)).status, 'failed'); assert.deepEqual(rejected, []);
    } finally { process.off('unhandledRejection', listener); }
});
test('ordinary mode retains undefined results, caches and legacy metadata callback', async () => {
    const f = fixture(); assert.equal(await f.context.saveSettings(), undefined);
    assert.equal(await f.context.saveChatConditional(), undefined); assert.equal(f.calls.includes('token-cache'), true);
    f.context.saveMetadataDebounced(); f.tick(); await turn(); assert.equal(f.calls.includes('ordinary-metadata'), true);
    assert.throws(() => f.enable(), /fresh document/);
});
test('awaited save event reentry fails closed without serial-queue deadlock', async () => {
    const f = fixture(); f.context.eventSource.emit = async () => { await f.context.saveSettings(); };
    f.enable(); f.context.saveSettingsDebounced(); f.tick(); await turn();
    assert.equal((await drain(f)).reason, 'direct-save-during-save');
});
test('group metadata scheduler waits for the second real group definition response', async () => {
    let release; const gate = new Promise(r => release = r); const urls = [];
    const f = fixture({ selected_group: 'group', fetch: async url => { urls.push(url); if (url === '/api/groups/edit') await gate; return success(); } });
    f.enable(); f.context.saveMetadataDebounced(); let done = false;
    const pending = drain(f).then(r => { done = true; return r; }); await turn();
    assert.deepEqual(urls, ['/api/chats/group/save', '/api/groups/edit']); assert.equal(done, false);
    release(); assert.equal((await pending).status, 'saved');
});
for (const save of ['saveSettingsDebounced', 'saveChatDebounced', 'saveMetadataDebounced']) {
    test(`${save}: cleared coalesced callback cannot launch or remove replacement timer`, async () => {
        const f = fixture(); f.enable(); f.context[save]();
        const oldCallback = [...f.timers.values()][0];
        f.context[save](); const replacement = [...f.timers.values()][0];
        oldCallback(); oldCallback(); await turn();
        assert.equal(f.calls.filter(x => x.url).length, 0);
        assert.equal(f.timers.size, 1); assert.equal([...f.timers.values()][0], replacement);
        replacement(); replacement(); await turn();
        assert.equal(f.calls.filter(x => x.url).length, 1);
        assert.equal((await drain(f)).status, 'saved');
        oldCallback(); replacement(); await turn();
        assert.equal(f.calls.filter(x => x.url).length, 1);
    });
    test(`${save}: stopped timer does nothing; only explicit drain saves once`, async () => {
        const f = fixture(); f.enable(); f.context[save]();
        const callback = [...f.timers.values()][0]; f.context.coreSaveScheduler.stop();
        callback(); callback(); await turn(); assert.equal(f.calls.filter(x => x.url).length, 0);
        const [first, second] = await Promise.all([f.context.coreSaveScheduler.drain(), f.context.coreSaveScheduler.drain()]);
        assert.equal(first.status, 'saved'); assert.equal(second.status, 'saved');
        assert.equal(first.unresolved, 0); assert.equal(second.unresolved, 0);
        callback(); callback(); await turn();
        assert.equal(f.calls.filter(x => x.url).length, 1);
        assert.equal((await f.context.coreSaveScheduler.drain()).status, 'saved');
    });
}
test('completed old ticket callback cannot disturb a later obligation under the same key', async () => {
    const f = fixture(); f.enable(); f.context.saveChatDebounced();
    const oldCallback = [...f.timers.values()][0]; oldCallback(); await turn();
    f.context.saveChatDebounced(); const currentCallback = [...f.timers.values()][0];
    oldCallback(); await turn(); assert.equal(f.calls.filter(x => x.url).length, 1);
    assert.equal([...f.timers.values()][0], currentCallback);
    const r = await drain(f); assert.equal(r.status, 'saved'); assert.equal(r.unresolved, 0);
    currentCallback(); oldCallback(); await turn(); assert.equal(f.calls.filter(x => x.url).length, 2);
});
test('retained callbacks cannot erase failed dirty obligation after stop and drain', async () => {
    const f = fixture(); f.enable(); f.context.saveChatDebounced();
    const oldCallback = [...f.timers.values()][0]; f.context.saveChatDebounced();
    const currentCallback = [...f.timers.values()][0]; f.context.cancelDebouncedChatSave();
    const first = await drain(f); assert.equal(first.reason, 'unsaved-save-cancelled'); assert.equal(first.unresolved, 1);
    oldCallback(); currentCallback(); await turn();
    const second = await drain(f); assert.equal(second.reason, 'unsaved-save-cancelled'); assert.equal(second.unresolved, 1);
    assert.equal(f.calls.filter(x => x.url).length, 0);
});

for(const [mode,reason] of [['throw','save-readiness-threw'],['nonboolean','invalid-save-readiness'],['epoch','stale-epoch'],['context','unsaved-context-changed']])test(`held readiness cannot conceal ${mode}`,async()=>{
 const f=fixture();f.enable();let writes=0,context='a';
 const ready=()=>{if(mode==='throw')throw Error('readiness fixture');return mode==='nonboolean'?undefined:false;};
 f.context.coreSaveScheduler.schedule('held','a',()=>context,async()=>{writes++;return {schema:1,status:'saved',scope:'server-save-only'};},1000,ready);
 if(mode==='epoch')f.advance();if(mode==='context')context='b';f.tick();await turn();
 const outcome=await drain(f);assert.equal(outcome.status,'failed');assert.equal(outcome.reason,reason);assert.equal(outcome.unresolved,1);assert.equal(writes,0);
});
test('coalescing requires the same readiness identity and preserves the held obligation on mismatch',async()=>{
 const f=fixture();f.enable();const ready=()=>false;let writes=0;const save=async()=>{writes++;return {schema:1,status:'saved',scope:'server-save-only'};};
 assert.equal(f.context.coreSaveScheduler.schedule('held',null,()=>null,save,1000,ready),undefined);
 assert.equal(f.context.coreSaveScheduler.schedule('held',null,()=>null,save,1000,ready),undefined);
 assert.equal(f.context.coreSaveScheduler.schedule('held',null,()=>null,save,1000,()=>false).reason,'save-readiness-changed');
 const outcome=await drain(f);assert.equal(outcome.reason,'save-readiness-changed');assert.equal(outcome.unresolved,1);assert.equal(writes,0);
});
test('release does not reopen stopped held work even after readiness becomes true',async()=>{
 const f=fixture();f.enable();let ready=false,writes=0;
 f.context.coreSaveScheduler.schedule('held',null,()=>null,async()=>{writes++;return {schema:1,status:'saved',scope:'server-save-only'};},1000,()=>ready);
 f.tick();await turn();f.context.coreSaveScheduler.stop();ready=true;
 assert.equal(f.context.coreSaveScheduler.release('held').status,'failed');const outcome=await f.context.coreSaveScheduler.drain();assert.equal(outcome.status,'failed');assert.equal(writes,0);assert.equal(outcome.unresolved,1);
});
test('released readiness is revalidated after an awaited predecessor before save starts',async()=>{
 const f=fixture();f.enable();let unblock;const gate=new Promise(resolve=>{unblock=resolve;});let ready=true,writes=0;
 const first=f.context.coreSaveScheduler.direct(null,()=>null,async()=>{await gate;return {schema:1,status:'saved',scope:'server-save-only'};});
 f.context.coreSaveScheduler.schedule('held',null,()=>null,async()=>{writes++;return {schema:1,status:'saved',scope:'server-save-only'};},1000,()=>ready);
 assert.equal(f.context.coreSaveScheduler.release('held'),undefined);await turn();ready=false;unblock();await first;
 const outcome=await drain(f);assert.equal(outcome.status,'failed');assert.equal(outcome.reason,'save-not-ready');assert.equal(outcome.unresolved,1);assert.equal(writes,0);
});
