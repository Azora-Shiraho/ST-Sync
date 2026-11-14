import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import path from 'node:path';
import {pathToFileURL} from 'node:url';
if (!process.env.STSYNC_PATCHED_TREE) throw Error('Missing actual patched tree');
const runtime=pathToFileURL(path.resolve(process.env.STSYNC_PATCHED_TREE)+'/');
const read=n=>fs.readFileSync(new URL('public/'+n,runtime),'utf8');
// Execute the actual appended binding, with DOM/application module boundaries named as doubles.
test('actual fixed script binding selects application identities and rejects unsupported startup/editor',()=>{
 const source=read('script.js').slice(read('script.js').indexOf('// Fixed offline application binding.')).replace('export function','function');
 let ready=false,opened=false,count=1;const scheduler={active:true};const doc={};const root={get length(){return count;}};
 const context={document:doc,this_edit_mes_id:2,coreSaveScheduler:scheduler,normalGenerationLifecycle:{},browserCacheParticipant:{},draftStorageParticipant:{},accountStorageParticipant:{},coreStorageParticipant:{},
  eventSource:{},event_types:{MESSAGE_EDITED:'edit',MESSAGE_UPDATED:'update'},
  assertOfflineGenerationStartupScope(){if(!ready)throw Error('startup');},freezeCoreCaptureContext(){if(!opened)throw Error('not-open');},requireCoreProfileReady(){if(!opened)throw Error('not-open');},
  createMessageEditCompletionCandidate:()=>({}),drainCoreGenerationEvents(){},abortCoreGenerationEvents(){},
  $:()=>({filter(fn){assert.equal(fn(0,{getAttribute:()=>2}),true);assert.equal(fn(0,{getAttribute:()=>3}),false);return {find(selector){assert.equal(selector,'.mes_edit_done');return root;}};}})};
 vm.createContext(context);vm.runInContext(source,context);const bind=context.createOfflineBrowserBindings;
 assert.throws(()=>bind({inputFence:{}}),/startup/);ready=true;assert.throws(()=>bind({inputFence:{}}),/not-open/);opened=true;
 count=2;assert.throws(()=>bind({inputFence:{}}),/single-active/);count=1;
 const input={};const b=bind({inputFence:input});assert.equal(b.scheduler,scheduler);assert.equal(b.inputFence,input);assert.equal(b.accountStorageParticipant,context.accountStorageParticipant);assert.equal(b.editRoot,root);assert.equal(b.documentIdentity,doc);assert.throws(()=>bind({inputFence:{}}),/unavailable/);
});
test('actual separate entry enables scheduler before dynamic application import; no automatic remote poll',async()=>{
 let source=read('scripts/stsync-scoped-command-entry.js').replace(/^import .*;\n/gm,'').replace('export async function','async function').replace("await import('../script.js')",'await loadScript()');
 const log=[],page={};let closed=false;const fence={activate(){log.push('activate');},assertOpen(){assert.equal(closed,false);},abort(){closed=true;}};
 const bindings={};let received;
 const context={document:page,claimEarlyInputFence:async()=>fence,bindOfflineStartupInputFence:x=>{assert.equal(x,fence);log.push('bind');},
  coreSaveScheduler:{enable(x){assert.equal(x.epoch,page);assert.equal(x.currentEpoch(),page);log.push('enable');}},
  startOfflineGenerationStartup:async()=>log.push('actual-import-boundary'),
  loadScript:async()=>({createOfflineBrowserBindings({inputFence}){assert.equal(inputFence,fence);return bindings;}}),
  createScopedBrowserParticipant:b=>{assert.equal(b,bindings);return {};},
  createScopedCommandClient:({browser,page:p})=>{assert.equal(p,page);received=browser;return {run:async()=>({exportReady:false}),assertCurrent:()=>true};}};
 vm.createContext(context);await vm.runInContext(`(async()=>{${source};return runOfflineScopedCommand;})()`,context).then(async run=>{
  assert.deepEqual(log,['bind','enable','activate','actual-import-boundary']);assert.equal(received,undefined);
  const local=await run();assert.equal(local.result.exportReady,false);assert.equal(local.assertCurrent(),true);assert.ok(received);await assert.rejects(run(),/fresh-page/);
 });
});

test('new entry has no eager application graph and legacy report-only stays distinct',()=>{
 const entry=read('scripts/stsync-scoped-command-entry.js');
 const imports=[...entry.matchAll(/^import .* from '([^']+)';$/gm)].map(x=>x[1]);
 assert.deepEqual(imports,['./stsync-core-event-bootstrap.js','./stsync-input-fence.js','./stsync-save-scheduler.js','./stsync-offline-startup.js','./stsync-scoped-browser-participant.mjs','./stsync-scoped-command-client.js']);
 for(const name of ['stsync-scoped-browser-participant.mjs','stsync-scoped-command-client.js'])assert.equal(/^import /m.test(read('scripts/'+name)),false);
 assert.ok(entry.indexOf("await import('../script.js')")>entry.indexOf('export async function runOfflineScopedCommand'));
});

// The runtime copy must not drift from the same audited local implementation.
test('runtime participant is byte-identical to canonical local controller',()=>{
 assert.equal(read('scripts/stsync-scoped-browser-participant.mjs'),fs.readFileSync(new URL('../src/scoped-continuity-controller.mjs',import.meta.url),'utf8'));
});
