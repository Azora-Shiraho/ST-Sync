import { accessLogFixture } from './helpers/access-log-fixture.mjs';
// Actual private startup wiring and nine real candidate controllers, not a browser handshake.
import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { fixture as settingsFixture } from './helpers/settings-backup-fixture.mjs';
import { chatBackupFixture, deferred, tick } from './helpers/chat-backup-fixture.mjs';
import { fixture as statsFixture } from './helpers/stats-fixture.mjs';
import { fixture as characterFixture } from './helpers/character-disk-fixture.mjs';
import { groupWorldFixture } from './helpers/group-world-fixture.mjs';
const tree = process.env.STSYNC_PATCHED_TREE;
if (!tree) throw new Error('Missing actual patched tree');
const { CandidatePageFence } = await import(pathToFileURL(path.join(tree, 'src/stsync/page-fence.mjs')));
const { createScopedServerDrain } = await import(pathToFileURL(path.join(tree, 'src/stsync/server-drain-coordinator.mjs')));
const { ACCESS_LOG_SCOPE } = await import(pathToFileURL(path.join(tree, 'src/stsync/access-log-lifecycle.mjs')));
const { createHeartbeatLifecycle, HEARTBEAT_SCOPE } = await import(pathToFileURL(path.join(tree, 'src/stsync/heartbeat-lifecycle.mjs')));
const {createCharacterUploadLifecycle, UPLOAD_SCOPE} = await import(pathToFileURL(path.join(tree, 'src/stsync/character-upload-lifecycle.mjs')));
// Explicit unused multipart parser boundary. These tests exercise real lifecycle construction/drain, not parsing.
const multer = () => ({single:()=>()=>{throw Error('Multipart parser not provisioned in this fixture');}});
const source = fs.readFileSync(path.join(tree, 'src/server-main.js'), 'utf8');
async function fixture(t) {
    const accessLog = await accessLogFixture({enabled:false});
    const settings = await settingsFixture(t);
    const chats = await chatBackupFixture(t, { enabled: false });
    const stats = await statsFixture(t, false);
    const characters = await characterFixture(t, { realStorage: true });
    const groups = await groupWorldFixture(t, { enabled: false });
    const worlds = await groupWorldFixture(t, { name: 'worldinfo', enabled: false });
    const start = source.indexOf('const stsyncCommandEnabled =');
    const end = source.indexOf('// Select only after the isolated command profile', start);
    assert.ok(start >= 0 && end > start);
    // Evaluate the actual control flag with no transport opt-in in this private-drain fixture.
    const context = vm.createContext({
        createPinnedScopedCommandControl() { assert.fail('Disabled command boundary must not construct a transport'); },
        // Explicit pinned-dependency verification boundary; parser contract is tested separately.
        bindPinnedUploadDependency:value=>value,stsyncCreateRequire:()=>({}),
        enableAccessLogLifecycle:accessLog.api.enableAccessLogLifecycle, ACCESS_LOG_SCOPE, createHeartbeatLifecycle, HEARTBEAT_SCOPE, path, cliArgs:{dataRoot:characters.dir,heartbeatInterval:0}, UPLOADS_DIRECTORY:'uploads', multer, createCharacterUploadLifecycle, UPLOAD_SCOPE,
        process: { env: { STSYNC_OFFLINE_SCOPED_DRAIN: '1' } }, CandidatePageFence, createScopedServerDrain,
        enableStatsDrain: stats.ns.enableStatsDrain,
        enableSettingsBackupLifecycle: settings.api.enableSettingsBackupLifecycle,
        enableChatBackupLifecycle: chats.ns.enableChatBackupLifecycle,
        diskCache: characters.diskCache,
        enableGroupWriteLifecycle: groups.ns.enableGroupWriteLifecycle,
        enableWorldInfoWriteLifecycle: worlds.ns.enableWorldInfoWriteLifecycle,
    });
    vm.runInContext(source.slice(start, end).replaceAll('import.meta.url',JSON.stringify(pathToFileURL(path.join(tree,'src/server-main.js')).href)), context);
    assert.equal(vm.runInContext('stsyncCommandEnabled', context), false);
    assert.equal(vm.runInContext('stsyncCommand', context), null);
    // The complete postSetupTasks host is covered separately; this fixture starts the real disabled heartbeat participant.
    vm.runInContext('stsyncHeartbeatDrain.start()', context);
    // Actual migration function with explicit absent-source filesystem boundary.
    accessLog.api.migrateAccessLog();
    const coordinator = vm.runInContext('stsyncScopedServerDrain', context);
    const pageFence = vm.runInContext('stsyncPageFence', context);
    return { settings, chats, stats, characters, groups, worlds, coordinator, pageFence };
}

test('actual private startup joins nine controllers and waits accepted chat and migration work', async t => {
    const f = await fixture(t);
    await f.settings.api.init(); await f.stats.ns.init(); await f.characters.read();
    await f.chats.save('before');
    f.settings.request('/save', { final: 1 }); f.settings.request('/save', { final: 2 });
    await f.worlds.invoke('/edit', { name: 'world', data: { entries: {} } });
    f.groups.seed();
    const migrationGate = deferred(); f.groups.atomicHook(() => migrationGate.promise);
    const migration = f.groups.ns.migrateGroupChatsMetadataFormat([f.groups.directories]);
    const chatGate = deferred(); f.chats.integrityHook(() => chatGate.promise);
    const chatSave = f.chats.save('final');
    const request = { user: { profile: { handle: 'alice' } }, session: {} };
    f.pageFence.renderDocument(request, '<html><head></head><body></body></html>');
    let done = false;
    const closing = f.coordinator.stopAndDrain().then(value => { done = true; return value; });
    assert.equal(f.pageFence.diagnostic.state, 'closed');
    assert.equal(f.settings.request('/save', { late: true }).response.code, 503);
    await assert.rejects(f.chats.save('late'), /closed/);
    await assert.rejects(f.characters.read(), /closed/);
    await assert.rejects(f.groups.invoke('/edit', { id: 'g' }), /closed/);
    await assert.rejects(f.worlds.invoke('/edit', { name: 'world', data: { entries: {} } }), /closed/);
    assert.throws(() => f.stats.update('late'), /closed/);
    await tick(); assert.equal(done, false);
    migrationGate.resolve(); chatGate.resolve();
    await Promise.all([migration, chatSave]);
    const result = await closing;
    assert.equal(result.scopes.length, 9);
    assert.equal(result.productionEligible, false); assert.equal(result.fullApplicationConsistency, false);
    assert.equal(f.chats.disk(), 'final');
    assert.equal(JSON.parse(fs.readFileSync(path.join(f.settings.root, 'settings.json'), 'utf8')).final, 2);
    assert.equal(JSON.parse(fs.readFileSync(path.join(f.groups.directories.groups, 'g.json'), 'utf8')).chat_metadata, undefined);
    assert.equal(f.coordinator.resume, undefined);
});

test('actual scoped startup cannot turn uninitialized stats into a successful joined result', async t => {
    const f = await fixture(t);
    await assert.rejects(f.coordinator.stopAndDrain(), /Scoped server drain failed/);
    assert.equal(f.coordinator.state, 'failed'); assert.equal(f.pageFence.diagnostic.state, 'closed');
    await assert.rejects(f.characters.read(), /closed/);
    await assert.rejects(f.worlds.invoke('/edit', { name: 'late', data: { entries: {} } }), /closed/);
});
