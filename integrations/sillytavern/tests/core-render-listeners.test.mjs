import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import { harness, prompt } from './helpers/core-render-fixture.mjs';
test('actual legacy and current macro functions both update state; dry run and chat reset retained',()=>{
 const a=harness(); a.load('macros.js');vm.runInContext('initMacros()',a.c);
 const b=harness();b.load('macros/definitions/state-macros.js');vm.runInContext('registerStateMacros()',b.c);
 assert.equal(a.rows[0].slot,'macros.lastGenerationType');assert.equal(b.rows[0].slot,'stateMacros.lastGenerationType');
 a.rows[0].owned(a.scope,'normal',{},false);b.rows[0].owned(b.scope,'normal',{},false);
 assert.equal(vm.runInContext("MacrosParser.get('lastGenerationType')",a.c)(), 'normal');
 assert.equal(b.macros.get('lastGenerationType')(),'normal');
 b.rows[0].owned(b.scope,'swipe',{},true);assert.equal(b.macros.get('lastGenerationType')(),'normal');
 b.legacy.find(x=>x.e==='CHAT_CHANGED').f();assert.equal(b.macros.get('lastGenerationType')(),'');
});
test('state macro owned registration failures are not swallowed by legacy optional catch',()=>{
 const h=harness();h.c.registerCoreGenerationListener=()=>{throw Error('roster closed');};h.load('macros/definitions/state-macros.js');assert.throws(()=>vm.runInContext('registerStateMacros()',h.c),/roster closed/);
});
test('actual PromptManager init installs owned callback and waits actual render no-op timer',async()=>{const h=harness();const f=prompt(h);let done=false;const p=f(h.scope).then(()=>done=true);await Promise.resolve();assert.equal(done,false);await h.tick();await p;assert.equal(done,true);});
test('actual PromptManager callback rejects API switch before real detached render chain',async()=>{const h=harness();const f=prompt(h);const p=f(h.scope);h.c.main_api='openai';await h.tick();await assert.rejects(p,/context changed/);});
test('actual logprobs init and real UI render timer remain owned',async()=>{const h=harness();h.load('logprobs.js');vm.runInContext('initLogprobs()',h.c);const f=h.rows[0].owned;assert.equal(h.rows[0].event,'CHARACTER_MESSAGE_RENDERED');const p=f(h.scope);await h.tick();await p;});
test('logprobs refuses changed chat and unsupported entry',async()=>{const h=harness();h.load('logprobs.js');vm.runInContext('initLogprobs()',h.c);const f=h.rows[0].owned;const p=f(h.scope);h.setChat('other');await h.tick();await assert.rejects(p,/context changed/);assert.throws(()=>f(h.scope),/context changed/);});
test('owned debounce settles superseded owner and ignores retained stale timer',async()=>{const h=harness();h.c.renders=0;vm.runInContext('globalThis.f=createCoreGenerationDebounce(()=>{renders++},10,()=>()=>{})',h.c);const first=h.c.f(h.scope);const stale=h.timers[0];const second=h.c.f(h.scope);await first;await h.tick();await second;stale.f();assert.equal(h.c.renders,1);});
test('owned render throw and async reject propagate; expired spawn cancels timer',async()=>{for(const expr of ["()=>{throw Error('render failed')}","()=>Promise.reject(Error('render failed'))"]){const h=harness();vm.runInContext(`globalThis.f=createCoreGenerationDebounce(${expr},10,()=>()=>{})`,h.c);const p=h.c.f(h.scope);await h.tick();await assert.rejects(p,/render failed/);}const h=harness();vm.runInContext('globalThis.f=createCoreGenerationDebounce(()=>{throw Error("must not run")},10,()=>()=>{})',h.c);assert.throws(()=>h.c.f({assertContext(){},spawn(){throw Error('expired')}}),/expired/);await h.tick();});
test('default real macro and logprobs registration stays legacy',async()=>{for(const file of ['macros.js','macros/definitions/state-macros.js','logprobs.js']){const h=harness(false);h.load(file);vm.runInContext(file==='macros.js'?'initMacros()':file==='logprobs.js'?'initLogprobs()':'registerStateMacros()',h.c);assert.equal(h.rows.length,0);assert.ok(h.legacy.length);}});
test('actual initialized binding getters return frozen exact callback identities',()=>{for(const file of ['macros.js','macros/definitions/state-macros.js','logprobs.js','PromptManager.js']){const h=harness();if(file==='PromptManager.js')prompt(h);else{h.load(file);vm.runInContext(file==='macros.js'?'initMacros()':file==='logprobs.js'?'initLogprobs()':'registerStateMacros()',h.c);}const bindings=vm.runInContext('getStsyncCoreGenerationBindings()',h.c);assert.ok(Object.isFrozen(bindings));for(const row of h.rows)assert.equal(bindings[row.slot],row.owned);}});
test('legacy optional state event source still permits non-runtime initialization',()=>{const h=harness(false);h.c.eventSource=undefined;h.load('macros/definitions/state-macros.js');vm.runInContext('registerStateMacros()',h.c);assert.equal(h.macros.get('lastGenerationType')(),'');});
test('new macro engine does not create legacy slot',()=>{const h=harness();h.c.power_user.experimental_macro_engine=true;h.load('macros.js');vm.runInContext('initMacros()',h.c);assert.equal(h.rows.length,0);assert.equal(Object.keys(vm.runInContext('getStsyncCoreGenerationBindings()',h.c)).length,0);});
test('default PromptManager init retains debounce and real non-openai no-op',async()=>{const h=harness(false);prompt(h);const f=h.legacy.find(x=>x.e==='MESSAGE_RECEIVED').f;f();assert.equal(h.timers.length,1);await h.tick();assert.equal(h.rows.length,0);});

for (const experimental of [true,false]) {
 test(`actual ${experimental?'new':'legacy'} initializer does not certify a partial macro-system failure`,()=>{
  const h=harness();h.c.power_user.experimental_macro_engine=experimental;
  h.c.initRegisterMacros=()=>{throw Error('actual registration boundary failed')};
  h.load('macros.js');
  assert.throws(()=>vm.runInContext('initMacros()',h.c),/actual registration boundary failed/);
  const proof=h.getStsyncMacroEngineProfile();assert.equal(proof.initialized,false);assert.ok(Object.isFrozen(proof));
  assert.throws(()=>vm.runInContext('initMacros()',h.c),/core-profile-macro-initialized-once/);
 });
}
