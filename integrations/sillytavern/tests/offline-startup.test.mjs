import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import { readFile, mkdtemp, cp, mkdir, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
const full=process.env.STSYNC_PATCHED_TREE;
if (!full) throw new Error('Missing patched fixture');
const base=process.env.STSYNC_PATCHED_TREE;
function strip(s){return s.replace(/^import\s+[\s\S]*?from\s+['"][^'"]+['"];\s*/gm,'').replace(/^export\s*\{[^}]+\};?/gm,'').replace(/\bexport (?=(?:async|function|class|const|let)\b)/g,'');}
async function fixture(t,selected=true){
 const dir=await mkdtemp(join(tmpdir(),'stsync-startup-'));t.after(()=>rm(dir,{recursive:true,force:true}));
 await mkdir(join(dir,'public/scripts'),{recursive:true});await writeFile(join(dir,'package.json'),'{"type":"module"}');
 for(const p of ['stsync-core-event-bootstrap.js','stsync-offline-startup.js','stsync-core-event-profile.js']) await cp(join(full,'public/scripts',p),join(dir,'public/scripts',p));
 const load=p=>import(pathToFileURL(join(dir,p)).href);
 const gate=await load('public/scripts/stsync-core-event-bootstrap.js');if(selected)gate.selectOfflineGenerationStartup();
 let timers=0,fetches=0;
 const c=vm.createContext({...gate,console,URL,setTimeout(){timers++},setInterval(){timers++},fetch(){fetches++;throw Error('unexpected network')},coreSaveScheduler:{active:false}});
 vm.runInContext(strip(await readFile(join(full,'public/scripts/extensions.js'),'utf8')),c);
 return {dir,load,gate,c,get timers(){return timers},get fetches(){return fetches},run:s=>vm.runInContext(s,c)};
}
test('actual entire extensions module installs no optional timer/discovery/hooks at offline boot',async t=>{
 const f=await fixture(t);assert.equal(f.timers,0);
 await f.run('initExtensions()');await f.run('loadExtensionSettings({extension_settings:{autoConnect:true,apiUrl:"https://invalid"}},true,true)');
 f.run('doDailyExtensionUpdatesCheck()');assert.equal(f.fetches,0);assert.equal(f.timers,0);assert.equal(f.run('assertStsyncOptionalExtensionsExcluded()'),true);
});
for(const expression of ['activateExtensions()','connectToApi("https://invalid")','addExtensionScript("x",{js:"index.js"})','addExtensionStyle("x",{})','addExtensionLocale("x",{})','callExtensionHook("x","activate")']){
 test('real loader rejects before execution: '+expression,async t=>{const f=await fixture(t);await assert.rejects(async()=>f.run(expression),/execution-excluded/);assert.equal(f.fetches,0);assert.throws(()=>f.gate.markOfflineGenerationStartupReady(),/execution-excluded/);});
}
for(const mutation of ['extensionNames.push("third-party/x")','extensionTypes.x="system"','modules.push("x")','activeExtensions.add("x")','manifests.x={generate_interceptor:"evil"}','connectedToApi=true']){
 test('actual loader registry mutation cannot produce startup scope: '+mutation,async t=>{const f=await fixture(t);f.run(mutation);assert.throws(()=>f.run('assertStsyncOptionalExtensionsExcluded()'),/scope-not-empty/);assert.throws(()=>f.gate.markOfflineGenerationStartupReady(),/scope-not-empty/);});
}
test('interceptor skip reads actual empty registries and reload after ready poisons',async t=>{const f=await fixture(t);f.gate.markOfflineGenerationStartupReady();assert.equal(await f.run('runGenerationInterceptors([],1,"normal")'),false);await assert.rejects(f.run('loadExtensionSettings({},false,false)'),/expected:booting/);await assert.rejects(f.run('runGenerationInterceptors([],1,"normal")'),/expected:booting/);});
test('ordinary extension timer and no-op startup completion preserved',async t=>{const f=await fixture(t,false);assert.equal(f.timers,1);f.gate.assertOptionalExtensionExecutionAllowed();const startup=await f.load('public/scripts/stsync-offline-startup.js');assert.equal(await startup.completeOfflineGenerationStartup(),undefined);});
test('selection is before every former HTML module root, and late selection refuses',async t=>{
 const f=await fixture(t,false);const roots=['lib/structured-clone/monkey-patch.js','lib/swiped-events.js','lib/eventemitter.js','scripts/i18n.js','script.js'];
 for(const p of roots){await mkdir(join(f.dir,'public',p,'..'),{recursive:true});const relative=p==='script.js'?'./scripts/stsync-core-event-bootstrap.js':p.startsWith('lib/structured')?'../../scripts/stsync-core-event-bootstrap.js':p.startsWith('lib/')?'../scripts/stsync-core-event-bootstrap.js':'./stsync-core-event-bootstrap.js';await writeFile(join(f.dir,'public',p),`import {assertOfflineStartupPhase} from '${relative}'; assertOfflineStartupPhase('booting');`);}
 const startup=await f.load('public/scripts/stsync-offline-startup.js');await startup.startOfflineGenerationStartup();assert.throws(()=>startup.assertOfflineGenerationStartupScope(),/expected:ready/);
});
test('actual firstLoadInit awaits core initializers and APP_READY before completion hook',async t=>{
 const source=await readFile(join(base,'public/script.js'),'utf8');let code=source.slice(source.indexOf('async function firstLoadInit() {'),source.indexOf('\nasync function fixViewport()'));
 assert.equal((code.match(/await completeOfflineGenerationStartup\(\)/g)||[]).length,1);
 const calls=[];let release;const ready=new Promise(r=>release=r);const node={dataset:{},classList:{add(){}},prepend(){},appendChild(){}};
 const c={fetch:async()=>({json:async()=>({token:'fixture'})}),document:{createElement:()=>({...node})},loader:{createOverlay:()=>({...node}),show:()=>({hide:async()=>calls.push('hide')}),ToastMode:{NONE:0}},event_types:{APP_READY:'ready',APP_INITIALIZED:'initialized'},eventSource:{emit:async e=>{calls.push(e);if(e==='ready')await ready}},ToolManager:{initToolSlashCommands(){}},showdown:{},user_avatar:'x',completeOfflineGenerationStartup:async()=>calls.push('complete'),t:x=>x,console};
 for(const name of [...code.matchAll(/(?<![.\w])([A-Za-z_$][\w$]*)\(/g)].map(x=>x[1]))if(!(name in c)&&!['firstLoadInit','if','Error'].includes(name))c[name]=async()=>calls.push(name);
 vm.createContext(c);vm.runInContext(code,c);const task=vm.runInContext('firstLoadInit()',c);await new Promise(r=>setImmediate(r));assert.equal(calls.includes('complete'),false);assert.ok(calls.indexOf('initExtensions')<calls.indexOf('getSettings'));assert.ok(calls.indexOf('getSettings')<calls.indexOf('initReasoning'));release();await task;assert.equal(calls.at(-1),'complete');
});
