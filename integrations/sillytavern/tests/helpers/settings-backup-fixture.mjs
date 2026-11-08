import assert from 'node:assert/strict';
import vm from 'node:vm';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const fixtureArg = process.argv.indexOf('--fixture');
const fixtureRoot = fixtureArg >= 0 ? path.resolve(process.argv[fixtureArg + 1]) : (process.env.STSYNC_PATCHED_TREE ? path.resolve(process.env.STSYNC_PATCHED_TREE) : new URL('../../', import.meta.url));
const source = fs.readFileSync(typeof fixtureRoot === 'string' ? path.join(fixtureRoot, 'src/endpoints/settings.js') : new URL('src/endpoints/settings.js', fixtureRoot), 'utf8');
const helper = fs.readFileSync(typeof fixtureRoot === 'string' ? path.join(fixtureRoot, 'src/stsync/settings-backup-lifecycle.mjs') : new URL('src/stsync/settings-backup-lifecycle.mjs', fixtureRoot), 'utf8');

export async function fixture(t, { startup, copyFailure, writeFailure } = {}) {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'settings-drain-'));
    t.after(() => fs.rmSync(root, { recursive: true, force: true }));
    const directories = { root, backups: path.join(root, 'backups') };
    fs.mkdirSync(directories.backups);
    fs.writeFileSync(path.join(root, 'settings.json'), '{"original":true}');
    const routes = new Map();
    const timers = [];
    const events = [];
    let tick = 0;
    const fakeFs = { ...fs, copyFileSync(a, b) {
        if (copyFailure?.()) throw new Error('copy-failed');
        events.push(['copy', a, b]);
        fs.copyFileSync(a, b);
    } };
    const throttle = callback => {
        let trailing = false;
        let first = true;
        const fn = () => {
            if (first) { first = false; callback(); } else trailing = true;
        };
        fn.cancel = () => { trailing = false; };
        fn.fire = () => { if (trailing) { trailing = false; callback(); } };
        fn.stale = callback;
        timers.push(fn);
        return fn;
    };
    const mocks = {
        'node:fs': { default: fakeFs }, 'node:path': { default: path },
        express: { default: { Router: () => ({ post: (url, ...handlers) => routes.set(url, handlers.at(-1)) }) } },
        lodash: { default: { throttle } },
        'write-file-atomic': { sync: (p, data) => { if (typeof writeFailure === 'function') writeFailure();
            else if (writeFailure) throw new Error('atomic-write-failed');
            const temporary = `${p}.atomic-test`;
            fs.writeFileSync(temporary, data);
            fs.renameSync(temporary, p);
            events.push(['write', p]); } },
        bytes: { default: { parse: () => 0 } },
        '../constants.js': { SETTINGS_FILE: 'settings.json' },
        '../util.js': { getConfigValue: (_key, fallback) => fallback, generateTimestamp: () => String(++tick), removeOldBackups: () => events.push(['prune']) },
        '../users.js': { getAllUserHandles: () => startup ? startup() : Promise.resolve(['alice']), getUserDirectories: () => directories },
        '../middleware/validateFileName.js': { getFileNameValidationFunction: () => () => {} },
    };
    const context = vm.createContext({ console: { error() {}, warn() {} } });
    const module = new vm.SourceTextModule(source, { context });
    await module.link(specifier => {
        if (specifier === '../stsync/settings-backup-lifecycle.mjs') return new vm.SourceTextModule(helper, { context });
        const mock = mocks[specifier];
        assert.ok(mock, specifier);
        return new vm.SyntheticModule(Object.keys(mock), function () { for (const [k, v] of Object.entries(mock)) this.setExport(k, v); }, { context });
    });
    await module.evaluate();
    function request(url, body = {}) {
        const response = { code: 200, status(code) { this.code = code; return this; }, send(value) { this.value = value; return this; }, sendStatus(code) { this.code = code; return this; } };
        const result = routes.get(url)({ body, user: { directories, profile: { handle: 'alice' } } }, response);
        return { response, result };
    }
    return { api: module.namespace, routes, request, timers, events, root, directories };
}

export async function lifecycleFixture(options) {
    const module = new vm.SourceTextModule(helper, { context: vm.createContext({}) });
    await module.link(() => { throw new Error('Unexpected helper dependency'); });
    await module.evaluate();
    return module.namespace.createSettingsBackupLifecycle(options);
}
