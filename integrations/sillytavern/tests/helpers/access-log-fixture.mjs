import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { pathToFileURL } from 'node:url';
const root = process.env.STSYNC_PATCHED_TREE;
if (!root) throw new Error('Missing actual patched candidate');
export async function accessLogFixture({ enabled = true, exists = () => false, append, rename, info = () => {} } = {}) {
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
