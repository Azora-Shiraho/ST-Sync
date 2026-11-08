import vm from 'node:vm';
import { AsyncResource } from 'node:async_hooks';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import { createRequire } from 'node:module';
const require = createRequire(import.meta.url);
import { pathToFileURL } from 'node:url';
const root = process.env.STSYNC_PATCHED_TREE || new URL('../../', import.meta.url).pathname;
const { createCharacterDiskLifecycle } = await import(pathToFileURL(path.join(root, 'src/stsync/character-disk-lifecycle.mjs')));
const { bindCharacterCacheDependency } = await import(pathToFileURL(path.join(root, 'src/stsync/character-cache-dependency.mjs')));
export function deferred() { let resolve, reject; const promise = new Promise((a,b) => { resolve=a; reject=b; }); return { promise, resolve, reject }; }
export async function fixture(t, hooks = {}) {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'character-cache-'));
    t.after(() => fs.rmSync(dir, { recursive:true, force:true }));
    const characters = path.join(dir, 'characters'); fs.mkdirSync(characters);
    const events=[],timers=[]; let options;
    const storage = { create(o) { options=o; return {
        options:o, queueWriteFile() {},
        startWriteQueueInterval() { events.push('internal-timer'); },
        async init() { events.push('init'); await hooks.init?.(); fs.mkdirSync(o.dir,{recursive:true}); this.startWriteQueueInterval(); },
        getDatumPath(key) { return path.join(o.dir, crypto.createHash('sha256').update(key).digest('hex')); },
        async getItem(key) { events.push('get'); await hooks.get?.(); try { return JSON.parse(await fs.promises.readFile(this.getDatumPath(key),'utf8')).value; } catch(e) { if(e.code==='ENOENT') return undefined; throw e; } },
        async setItem(key,value) { events.push('set-start'); await hooks.set?.(); await fs.promises.writeFile(this.getDatumPath(key),JSON.stringify({key,value})); events.push('set-end'); },
        async removeItem(key) { events.push('remove-start'); await hooks.remove?.(); await fs.promises.unlink(this.getDatumPath(key)); events.push('remove-end'); },
    }; } };
    // Actual class/functions extracted by fixed boundaries. Imports, routes, image parsing,
    // node-persist and atomic-write implementation are explicit doubles, not full server execution.
    const source=fs.readFileSync(path.join(root,'src/endpoints/characters.js'),'utf8');
    const begin=source.indexOf('class DiskCache {'), end=source.indexOf('/**\n * @typedef {Object} Crop');
    if(begin<0||end<0) throw new Error('Pinned extraction anchors changed');
    const context=vm.createContext({ fs,path,Buffer,console:{warn(){},error(){}},createCharacterDiskLifecycle,
        bindCharacterCacheDependency: hooks.realStorage ? storage => {
            const resolver = entry => require(entry);
            resolver.resolve = () => require.resolve('../vendor/node-persist/src/node-persist.js');
            return bindCharacterCacheDependency(storage, resolver);
        } : storage => options => {
            const instance = storage.create(options);
            hooks.mutateInstance?.(instance);
            return instance;
        },
        stsyncCharacterCacheRequire: undefined,
        globalThis:{DATA_ROOT:dir},useDiskCache:true,isAndroid:false,memoryCache:new Map(),storage: hooks.realStorage ? require('../vendor/node-persist/src/node-persist.js') : storage,
        getUserDirectories:() => ({characters}),parse:async()=> {events.push('parse'); await hooks.parse?.(); return 'card';},
        setInterval(fn) { const timer={fn:AsyncResource.bind(fn),cleared:false};timers.push(timer);return timer; },clearInterval(timer){timer.cleared=true;},
        tryReadImage:async()=>Buffer.from('png'),parseImageBuffer:async()=>Buffer.from('png'),write:()=>Buffer.from('card'),
        writeFileAtomicSync(file,data){ if(hooks.write) hooks.write(); fs.writeFileSync(file,data); },
    });
    vm.runInContext(source.slice(begin,end).replace('export const diskCache','const diskCache')+'\nglobalThis.api={diskCache,readCharacterData,writeCharacterData};',context);
    const api=context.globalThis.api;
    return {...api,events,timers,characters,dir,options:()=>options,read:()=>api.readCharacterData(path.join(characters,'a.png')),write:()=>api.writeCharacterData('source','data','a',{user:{profile:{handle:'alice'},directories:{characters}}})};
}
