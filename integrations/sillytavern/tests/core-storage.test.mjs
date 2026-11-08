import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import vm from 'node:vm';
const tree=process.env.STSYNC_PATCHED_TREE;
const source=(await fs.readFile(tree+'/public/scripts/stsync-core-storage.js','utf8')).replace(/^import .*;$/gm,'').replace(/^export /gm,'');
function fixture(active=true) {
 const local=new Map(),session=new Map(),calls=[];
 const driver=(map)=>({setItem(k,v){calls.push(['set',k,v]);map.set(String(k),String(v));},removeItem(k){calls.push(['remove',k]);map.delete(String(k));},getItem:k=>map.get(k)??null,clear(){calls.push(['clear']);map.clear();}});
 const c={document:{},localStorage:driver(local),sessionStorage:driver(session),handle:'user-a',isOfflineGenerationStartup:()=>active,getCurrentUserHandle:()=>c.handle};
 vm.createContext(c);vm.runInContext(source+';var api=coreStorage,p=coreStorageParticipant;',c);
 return {c,local,session,calls,drain(){c.p.stop();const r=c.p.drain();c.p.assertCompleted(r);return r;}};
}
test('fixed actual writers strict readback and private receipt',()=>{const h=fixture();h.c.api.language.set('zh');h.c.api.tokenizerWarning.set('true');h.c.api.tokenizerWarning.remove();const r=h.drain();assert.equal(r.exportReady,false);assert.throws(()=>h.c.p.assertCompleted({...r}),/private-receipt/);});
for(const name of ['language','neutralChat','eventTracing','tokenizerWarning','tokenizerSupported','mancerServer','reloads','trackDynamicTranslate','webllmBrowserWarning','webllmExtensionWarning'])test('late programmatic/event writer '+name,()=>{const h=fixture();const r=h.drain();assert.throws(()=>h.c.api[name].set('x'),/closed/);assert.equal(h.calls.length,0);assert.throws(()=>h.c.p.assertCompleted(r),/closed/);});
for(const drift of ['document','localStorage','sessionStorage','user'])test('identity drift before mutation '+drift,()=>{const h=fixture();h.c.api.language.set('en');if(drift==='user')h.c.handle='user-b';else h.c[drift]={};const n=h.calls.length;assert.throws(()=>h.c.api.language.set('zh'),/changed/);assert.equal(h.calls.length,n);assert.throws(()=>h.c.p.drain(),/changed/);});
for(const reason of [undefined,null,false,0,''])for(const method of ['setItem','getItem','removeItem'])test('sticky falsy driver failure '+method+' '+String(reason),()=>{const h=fixture();h.c.localStorage[method]=()=>{throw reason;};assert.throws(()=>method==='removeItem'?h.c.api.language.remove():h.c.api.language.set('en'),e=>e===reason);assert.throws(()=>h.c.p.stop(),e=>e===reason);});
for(const value of [false,null,0,Promise.resolve()])test('non-undefined driver result '+String(value),()=>{const h=fixture();h.c.localStorage.setItem=()=>value;assert.throws(()=>h.c.api.language.set('en'),/unconfirmed/);});
test('readback mismatch and out of band changed observed key revoke receipt',()=>{let h=fixture();h.c.localStorage.setItem=()=>{};assert.throws(()=>h.c.api.language.set('en'),/readback/);h=fixture();h.c.api.language.set('en');const r=h.drain();h.local.set('language','zh');assert.throws(()=>h.c.p.assertCompleted(r),/state-changed/);});
test('no key/value coercion and unsupported whole-store mutations',()=>{for(const fn of [h=>h.c.api.language.set({toString(){throw Error('coerced');}}),h=>h.c.api.legacySet({toString(){throw Error('coerced');}},'x'),h=>h.c.api.legacyClear()]){const h=fixture();assert.throws(()=>fn(h),/string-required|unsupported/);assert.equal(h.calls.length,0);}});
test('ordinary mode retains coercion, dynamic keys and clear',()=>{const h=fixture(false);h.c.api.language.set(23);h.c.api.legacySet('other',false);assert.equal(h.local.get('language'),'23');assert.equal(h.local.get('other'),'false');h.c.api.legacyClear();assert.equal(h.local.size,0);assert.throws(()=>h.c.p.stop(),/unavailable/);});
test('startup choice cannot be enabled late',()=>{const h=fixture(false);h.c.isOfflineGenerationStartup=()=>true;h.c.api.legacySet('x','v');assert.throws(()=>h.c.p.stop(),/unavailable/);});
test('reentrant driver closure fails sticky',()=>{const h=fixture();h.c.localStorage.setItem=()=>h.c.p.stop();assert.throws(()=>h.c.api.language.set('en'),/reentrant/);assert.throws(()=>h.c.p.drain(),/reentrant/);});
test('actual SaveLocal and ClearLocal fail before storage or logging in candidate',async()=>{const s=(await fs.readFile(tree+'/public/scripts/f-localStorage.js','utf8')).replace(/^import .*;$/gm,'').replace(/^export /gm,'');const h=fixture();h.c.coreStorage=h.c.api;h.c.console={debug(){throw Error('late log');},log(){throw Error('late log');}};vm.runInContext(s,h.c);assert.throws(()=>h.c.SaveLocal('x','v'),/unsupported/);assert.equal(h.calls.length,0);});
test('audited source direct mutators routed, reads remain ordinary',async()=>{for(const file of ['script.js','scripts/tokenizers.js','scripts/chats.js','scripts/i18n.js','scripts/f-localStorage.js','scripts/textgen-settings.js','scripts/extensions/shared.js']){const s=await fs.readFile(tree+'/public/'+file,'utf8');assert.doesNotMatch(s,/(?:localStorage|sessionStorage)\.(?:setItem|removeItem|clear)\(/,file);assert.match(s,/coreStorage\./);}});
test('actual neutral-chat functions execute fixed writer and block late writes',async()=>{
 const s=await fs.readFile(tree+'/public/scripts/chats.js','utf8');
 const start=s.indexOf("const NEUTRAL_CHAT_KEY =");
 const section=s.slice(start).match(/const NEUTRAL_CHAT_KEY[\s\S]*?export function restoreNeutralChat\(\)[\s\S]*?\n\}/)?.[0];
 assert.ok(section);
 const h=fixture();Object.assign(h.c,{coreStorage:h.c.api,this_chid:undefined,selected_group:null,name2:'neutral',neutralCharacterName:'neutral',chat:[{mes:'test'}],chat_metadata:{},setChatMetadata(){},clearChat(){},addOneMessage(){}});
 vm.runInContext(section.replace(/^export /gm,''),h.c);
 h.c.preserveNeutralChat();assert.equal(JSON.parse(h.session.get('neutralChat')).chat[0].mes,'test');
 h.drain();const n=h.calls.length;assert.throws(()=>h.c.preserveNeutralChat(),/closed/);assert.equal(h.calls.length,n);
});
test('fixed binding storage names resolve as real module imports, not injected VM globals',async()=>{
 const main=await fs.readFile(tree+'/public/script.js','utf8');
 const imports=main.split('\n').filter(line=>/^import .*\b(?:accountStorageParticipant|coreStorageParticipant)\b/.test(line));
 assert.equal(imports.length,2);
 const ctx=vm.createContext({});const module=new vm.SourceTextModule(imports.join('\n')+'\nexport const bindings = {accountStorageParticipant, coreStorageParticipant};',{context:ctx});
 const values={};
 await module.link(spec=>{const line=imports.find(x=>x.includes("'"+spec+"'"));const names=line.match(/\{([^}]+)\}/)[1].split(',').map(x=>x.trim());return new vm.SyntheticModule(names,function(){for(const name of names)this.setExport(name,values[name]??=(Object.freeze({name})));},{context:ctx});});
 await module.evaluate();assert.equal(module.namespace.bindings.accountStorageParticipant,values.accountStorageParticipant);assert.equal(module.namespace.bindings.coreStorageParticipant,values.coreStorageParticipant);
 assert.match(main,/browserCacheParticipant, draftStorageParticipant, accountStorageParticipant, coreStorageParticipant,/);
});
