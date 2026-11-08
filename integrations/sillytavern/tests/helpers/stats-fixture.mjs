// Execute the complete patched upstream module, not reimplemented stats functions.
import assert from 'node:assert/strict';
import vm from 'node:vm';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
if (!process.env.STSYNC_PATCHED_TREE) throw new Error('Missing actual patched tree');
const candidate = process.env.STSYNC_PATCHED_TREE;
const source = fs.readFileSync(path.join(candidate, 'src/endpoints/stats.js'), 'utf8');
const helper = fs.readFileSync(path.join(candidate, 'src/stsync/stats-drain.js'), 'utf8');
export const tick = () => new Promise(resolve => setImmediate(resolve));
export function deferred() { let resolve, reject; const promise = new Promise((a,b) => { resolve=a; reject=b; }); return {promise, resolve, reject}; }
export async function fixture(t, enabled = true) {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'stats-real-'));
    t.after(() => fs.rmSync(root, { recursive: true, force: true }));
    fs.mkdirSync(path.join(root, 'characters'));
    fs.mkdirSync(path.join(root, 'chats'));
    fs.writeFileSync(path.join(root, 'stats.json'), JSON.stringify({ timestamp: 0, value: 'loaded' }));
    const timers = [], routes = new Map(), writes = [], errors = [];
    let writeHook = async () => {}, handlesHook = async () => {}, readdirHook = async () => {};
    const context = vm.createContext({
        console: {info(){}, error(...args){ errors.push(args); }},
        setInterval(callback, delay) { const timer = {callback, delay, cleared:false}; timers.push(timer); return timer; },
        clearInterval(timer) { timer.cleared = true; },
    });
    const stats = new vm.SourceTextModule(source, { context, identifier:'stats.js' });
    const drain = new vm.SourceTextModule(helper, { context, identifier:'stats-drain.js' });
    const fsShim = {...fs, promises: {...fs.promises, readdir: async (...args) => { await readdirHook(); return fs.promises.readdir(...args); }}};
    const deps = {
        'node:fs': { default:fsShim }, 'node:path':{default:path}, 'node:crypto':{default:crypto},
        express:{ default:{ Router:() => ({post:(route, handler) => routes.set(route, handler)}) } },
        'write-file-atomic':{default:async (file, data) => {
            writes.push(JSON.parse(data)); await writeHook();
            await fs.promises.writeFile(file + '.tmp', data);
            await fs.promises.rename(file + '.tmp', file);
        }},
        '../users.js':{getAllUserHandles:async () => {await handlesHook(); return ['u'];}, getUserDirectories:() => ({root, characters:path.join(root,'characters'), chats:path.join(root,'chats')})},
    };
    await stats.link(async spec => {
        if (spec === '../stsync/stats-drain.js') { await drain.link(() => {}); return drain; }
        const values = deps[spec]; assert.ok(values, spec);
        return new vm.SyntheticModule(Object.keys(values), function(){ for(const [key,value] of Object.entries(values)) this.setExport(key,value); }, {context});
    });
    await stats.evaluate();
    const ns = stats.namespace;
    const control = enabled ? ns.enableStatsDrain() : null;
    const user = {profile:{handle:'u'},directories:{characters:path.join(root,'characters'),chats:path.join(root,'chats')}};
    function update(value) { return routes.get('/update')({user, body:{value}}, {sendStatus: status => status}); }
    return { ns, control, timers, writes, errors, root, update,
        writeHook: fn => writeHook=fn, handlesHook:fn=>handlesHook=fn, readdirHook:fn=>readdirHook=fn,
        disk:() => JSON.parse(fs.readFileSync(path.join(root,'stats.json'),'utf8')) };
}

