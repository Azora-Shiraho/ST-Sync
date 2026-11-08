// Scoped module coordination only, not a complete application controller.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { pathToFileURL } from 'node:url';
import { chatBackupFixture, deferred, tick } from './helpers/chat-backup-fixture.mjs';
import { fixture as settingsFixture } from './helpers/settings-backup-fixture.mjs';

if (!process.env.STSYNC_PATCHED_TREE) throw new Error('Missing actual patched tree');
const tree = path.resolve(process.env.STSYNC_PATCHED_TREE);
const serverMain = fs.readFileSync(path.join(tree, 'src/server-main.js'), 'utf8');
const { CandidatePageFence } = await import(pathToFileURL(path.join(tree, 'src/stsync/page-fence.mjs')));

test('actual startup keeps backup controllers private and requires exact explicit offline opt-in', () => {
    const start = serverMain.indexOf('const stsyncBackupDrain =');
    const end = serverMain.indexOf('void stsyncBackupDrain;', start);
    assert.ok(start >= 0 && end > start);
    assert.ok(start < serverMain.indexOf('await settingsInit();'));
    assert.ok(start < serverMain.indexOf('setupPrivateEndpoints(app);'));
    const source = serverMain.slice(start, end) + '\nresult = stsyncBackupDrain;';
    for (const option of [undefined, '0', 'true', '1']) {
        const calls = [];
        const context = { stsyncScopedDrainEnabled: false, process: { env: { STSYNC_OFFLINE_BACKUP_DRAIN: option } },
            enableSettingsBackupLifecycle: () => { calls.push('settings'); return {}; },
            enableChatBackupLifecycle: () => { calls.push('chats'); return {}; },
        };
        vm.runInNewContext(source, context);
        assert.equal(calls.length, option === '1' ? 2 : 0);
        if (option === '1') assert.equal(Object.isFrozen(context.result), true);
        else assert.equal(context.result, null);
    }
});

test('actual settings and chat modules drain admitted work after page gate closure', async t => {
    const settings = await settingsFixture(t);
    const settingsControl = settings.api.enableSettingsBackupLifecycle();
    const chats = await chatBackupFixture(t);
    const fence = new CandidatePageFence();
    const req = { user: { profile: { handle: 'alice' } }, session: {}, headers: {} };
    const html = fence.renderDocument(req, '<html><head></head><body></body></html>');
    req.headers['x-stsync-page'] = html.match(/content="([A-Za-z0-9_-]{43})"/)[1];
    await chats.save('old');
    settings.request('/save', { latest: 1 });
    settings.request('/save', { latest: 2 });
    const pending = deferred();
    chats.integrityHook(() => pending.promise);
    const admittedChat = chats.save('final');
    fence.closeAdmission();
    chats.control.stop();
    let settled = false;
    const drained = Promise.all([settingsControl.stopAndDrain(), chats.control.drain()]).then(receipts => {
        settled = true;
        return receipts;
    });
    const response = { status(code) { this.code = code; return this; }, json() { return this; } };
    fence.middleware(req, response, () => assert.fail('late page request admitted'));
    assert.equal(response.code, 423);
    assert.equal(settings.request('/save', { late: true }).response.code, 503);
    await assert.rejects(chats.save('late'), /closed/);
    await tick();
    assert.equal(settled, false);
    pending.resolve();
    await admittedChat;
    const receipts = await drained;
    for (const receipt of receipts) assert.equal(receipt.productionEligible, false);
    assert.equal(chats.disk(), 'final');
    assert.match(chats.backupWrites().at(-1).data, /final/);
    const backups = fs.readdirSync(settings.directories.backups).map(name => fs.readFileSync(path.join(settings.directories.backups, name), 'utf8'));
    assert.ok(backups.some(value => JSON.parse(value).latest === 2));
    assert.equal(fence.diagnostic.drainsRequests, false);
});
