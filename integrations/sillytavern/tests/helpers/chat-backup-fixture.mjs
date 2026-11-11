import vm from 'node:vm';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import readline from 'node:readline';
import assert from 'node:assert/strict';
import { pathToFileURL } from 'node:url';

export function deferred() { let resolve, reject; const promise = new Promise((a,b) => {resolve=a; reject=b;}); return {promise, resolve, reject}; }
export const tick = () => new Promise(resolve => setImmediate(resolve));

/** Actual complete chats module; declared external doubles, real isolated filesystem. */
export async function chatBackupFixture(t, { enabled = true, backups = true, tree = process.env.STSYNC_PATCHED_TREE, fsOverrides = {}, deleteFile = null, utilOverrides = {}, atomicWrite = null, routeMiddleware = null } = {}) {
    const fixtureArg = process.argv.indexOf('--fixture');
    tree ??= fixtureArg >= 0 ? process.argv[fixtureArg + 1] : undefined;
    if (!tree) throw new Error('Provide STSYNC_PATCHED_TREE or --fixture with actual patched source');
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'chat-drain-'));
    t.after(() => fs.rmSync(root, {recursive:true, force:true}));
    const backupDirectory = path.join(root,'backups'); fs.mkdirSync(backupDirectory);
    const filePath = path.join(root,'chat.jsonl');
    const timers = [], writes = [], routes = new Map(), exits = [], logs = [], legacy = [];
    let integrityHook = async () => {}, writeHook = () => {}, retentionHook = () => {}, stamp = 0;
    const context = vm.createContext({ console:{error(...args){logs.push(args);},warn(){},info(){},debug(){}},
        setTimeout(callback, delay){const value={callback,delay,cleared:false};timers.push(value);return value;},
        clearTimeout(value){value.cleared=true;},
    });
    const util = {
        getConfigValue: (key, fallback) => key === 'backups.chat.enabled' ? backups : fallback,
        humanizedDateTime:()=> 'date', generateTimestamp:()=> String(++stamp), tryParse:value=>{try{return JSON.parse(value);}catch{return null;}},
        removeOldBackups:(...args)=>retentionHook(...args), formatBytes:String,
        tryWriteFileSync:(file,data)=>{writeHook(file,data);fs.mkdirSync(path.dirname(file),{recursive:true}); fs.writeFileSync(file,data); writes.push({file,data});},
        tryReadFileSync:file=>fs.existsSync(file)?fs.readFileSync(file,'utf8'):null,
        tryDeleteFile:file=>{if(deleteFile) return deleteFile(file);fs.unlinkSync(file);return true;},
        readFirstLine:async file=>{await integrityHook(file);return fs.readFileSync(file,'utf8').split('\n')[0];},
        isPathUnderParent:()=>true, ...utilOverrides,
    };
    // Legacy throttle double deliberately models leading/trailing and flush only.
    const throttle = fn => {
        let pending, called=false;
        const wrapped=(...args)=>{if(!called){called=true;return fn(...args);}pending=args;};
        wrapped.flush=()=>{if(pending){const args=pending;pending=null;fn(...args);}};
        legacy.push(wrapped);return wrapped;
    };
    const deps = {
        'node:fs':{default:{...fs,...fsOverrides}}, 'node:path':{default:path}, 'node:crypto':{default:crypto}, 'node:readline':{default:readline},
        'node:process':{default:{on:(event,fn)=>{assert.equal(event,'exit');exits.push(fn);}}},
        express:{default:{Router:()=>({post:(route,...handlers)=>routes.set(route,routeMiddleware ? routeMiddleware(route, handlers) : handlers.at(-1))})}},
        'sanitize-filename':{default:value=>String(value).replace(/[\\/]/g,'')},
        'write-file-atomic':{sync:(file,data)=>atomicWrite ? atomicWrite(file,data) : fs.writeFileSync(file,data)}, lodash:{default:{throttle}},
        '../middleware/validateFileName.js':{default:()=>{}}, '../util.js':util,
    };
    const module = new vm.SourceTextModule(fs.readFileSync(path.join(tree,'src/endpoints/chats.js'),'utf8'),{context});
    await module.link(async spec=>{
        if(spec === '../stsync/chat-backup-drain.js') {
            const helper = new vm.SourceTextModule(fs.readFileSync(path.join(tree,'src/stsync/chat-backup-drain.js'),'utf8'),{context});
            await helper.link(()=>{throw new Error('Unexpected helper dependency');});return helper;
        }
        const values=spec === '../stsync/character-upload-lifecycle.mjs'
            ? await import(pathToFileURL(path.join(tree,'src/stsync/character-upload-lifecycle.mjs'))) : deps[spec];assert.ok(values,spec);
        return new vm.SyntheticModule(Object.keys(values),function(){for(const [key,value] of Object.entries(values))this.setExport(key,value);},{context});
    });
    await module.evaluate();
    const ns=module.namespace, control=enabled?ns.enableChatBackupLifecycle():null;
    const data=value=>[{chat_metadata:{integrity:'slug'}},{mes:value}];
    const save=(value, name='card', file=filePath)=>ns.trySaveChat(data(value),file,false,'user',name,backupDirectory);
    const disk=()=>JSON.parse(fs.readFileSync(filePath,'utf8').split('\n')[1]).mes;
    return {ns,control,root,filePath,backupDirectory,timers,writes,routes,exits,logs,legacy,data,save,disk,
        integrityHook:fn=>integrityHook=fn,writeHook:fn=>writeHook=fn,retentionHook:fn=>retentionHook=fn,
        backupWrites:()=>writes.filter(item=>item.file.startsWith(backupDirectory+path.sep)),
    };
}
