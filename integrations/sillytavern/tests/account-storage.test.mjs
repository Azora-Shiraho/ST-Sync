import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import vm from 'node:vm';
const tree = process.env.STSYNC_PATCHED_TREE;
if (!tree) throw Error('Missing candidate tree');
const main = await fs.readFile(tree+'/public/script.js','utf8');
const account = (await fs.readFile(tree+'/public/scripts/util/AccountStorage.js','utf8')).replace(/^import .*;$/gm,'').replace(/^export /gm,'');
const scheduler = (await fs.readFile(tree+'/public/scripts/stsync-save-scheduler.js','utf8')).replace(/^export /gm,'');
const result = (await fs.readFile(tree+'/public/scripts/stsync-save-result.js','utf8')).replace(/^export /gm,'');
const extract=(start,end)=>{const i=main.indexOf(start);assert.notEqual(i,-1);const j=main.indexOf(end,i);assert.notEqual(j,-1);return main.slice(i,j).replace(/^export /gm,'');};
function fixture(active=true, {realTimers=false}={}) {
 const map=new Map([['Characters_PerPage','25'],['unrelated','keep']]), removed=[], timers=[];
 const c={console,structuredClone,document:{},getCurrentUserHandle:()=> 'default-user',isOfflineGenerationStartup:()=>active,
  setTimeout:realTimers?setTimeout:function(fn){timers.push(fn);return timers.length;},clearTimeout:realTimers?clearTimeout:function(){},debounce:fn=>()=>fn(),DEFAULT_SAVE_EDIT_TIMEOUT:1000,
  settingsReady:true,TempResponseLength:{isCustomized:()=>false},getWorldInfoSettings:()=>({}),getRequestHeaders:()=>({}),compressRequest:async x=>x,
  eventSource:{emit:async()=>{}},event_types:{SETTINGS_UPDATED:'updated'},fetch:async()=>({ok:true,json:async()=>({result:'ok'})}),
  localStorage:{get length(){return map.size;},key:i=>[...map.keys()][i],getItem:k=>map.get(k)??null,removeItem:k=>{removed.push(k);map.delete(k);}},
  t:x=>x,toastr:{error(){}}};
 for (const key of ['firstRun','currentVersion','name1','active_character','active_group','user_avatar','amount_gen','max_context','main_api','textgen_settings','swipes','horde_settings','power_user','extension_settings','tags','tag_map','nai_settings','kai_settings','oai_settings','background_settings','proxies','selected_proxy','settings'])c[key]={};
 vm.createContext(c);
 vm.runInContext(['const coreSaveScheduler=(()=>{'+scheduler+';return coreSaveScheduler;})();', result, 'const {accountStorage,accountStorageParticipant,bindAccountStorageSettingsOwner}=(()=>{'+account+';return {accountStorage,accountStorageParticipant,bindAccountStorageSettingsOwner};})();',
  'const accountStorageSettingsOwner = bindAccountStorageSettingsOwner();',
  extract('const ordinarySaveSettingsDebounced','\nexport const saveCharacterDebounced'),
  extract('export async function saveSettings(','\n/**\n * Sets the generation'),
  'var store=accountStorage, participant=accountStorageParticipant, schedule=coreSaveScheduler;'].join('\n'),c);
 // Save-only fixtures start after the explicitly modeled initialization boundary.
 vm.runInContext('stsyncSettingsSaveInitialized=true;',c);
 if(active)c.schedule.enable({epoch:1,currentEpoch:()=>1});
 return {c,map,removed,timers,init:(json='{}')=>vm.runInContext('store.init('+json+')',c),async drain(){c.participant.stop();c.schedule.stop();const s=await c.schedule.drain();assert.equal(s.status,'saved');return c.participant.drain();}};
}
test('actual startup migrates allowlist and actual settings save confirms private receipt',async()=>{
 const h=fixture();h.init();assert.deepEqual(h.removed,[]);assert.equal(h.map.get('unrelated'),'keep');
 h.c.store.setItem('x','one');h.c.store.setItem('x','two');h.c.store.removeItem('x');
 const r=await h.drain();assert.deepEqual(h.removed,['Characters_PerPage']);h.c.participant.assertCompleted(r);assert.equal(r.exportReady,false);
 assert.throws(()=>h.c.participant.assertCompleted({...r}),/private-receipt/);
});
test('already migrated init still confirms exact settings snapshot',async()=>{const h=fixture();h.init('{"__migrated":"1","x":"v"}');assert.equal(h.removed.length,0);await h.drain();});
for(const operation of ['init','setItem','removeItem'])test('post-freeze '+operation+' fails before state/storage change and revokes receipt',async()=>{
 const h=fixture();h.init();const r=await h.drain();const before=JSON.stringify(h.c.store.getState());
 assert.throws(()=>h.c.store[operation]('x','bad'),/closed/);assert.equal(JSON.stringify(h.c.store.getState()),before);
 assert.throws(()=>h.c.participant.assertCompleted(r),/closed/);
});
for(const reason of [undefined,null,false,0,''])for(const method of ['key','getItem','removeItem'])test('migration sticky falsy '+method+' '+String(reason),async()=>{
 const h=fixture();h.c.localStorage[method]=()=>{throw reason;};if(method==='removeItem'){h.init();h.c.participant.stop();h.c.schedule.stop();await h.c.schedule.drain();}else assert.throws(()=>h.init(),e=>e===reason);await assert.rejects(h.c.participant.drain(),e=>e===reason);
});
for(const expression of ['({__proto__:{x:"y"}})','JSON.parse(\'{"__proto__":"v"}\')','({get x(){throw Error("getter executed")}})','({x:1})'])test('unsupported initial shape rejected without migration '+expression,async()=>{
 const h=fixture();assert.throws(()=>h.init(expression),/unsupported/);assert.equal(h.removed.length,0);await assert.rejects(h.c.participant.drain());
});
for(const key of ['__proto__','constructor','prototype',{},Symbol('x')])test('unsupported mutation key '+String(key),async()=>{
 const h=fixture();h.init();assert.throws(()=>h.c.store.setItem(key,'x'),/unsupported-key/);await assert.rejects(h.c.participant.drain());
});
test('value coercion is not invoked in candidate; ordinary coercion unchanged',async()=>{
 let count=0;const value={toString(){count++;return 'v';}};const h=fixture();h.init();assert.throws(()=>h.c.store.setItem('x',value),/unsupported-value/);assert.equal(count,0);
 const ordinary=fixture(false);ordinary.init('{"__migrated":"1"}');ordinary.c.store.setItem('x',value);assert.equal(ordinary.c.store.getItem('x'),'v');assert.ok(count>0);
});
for(const phase of ['key','getItem','removeItem'])test('reentrant freeze in migration '+phase+' stays failed',async()=>{
 const h=fixture(),original=h.c.localStorage[phase];h.c.localStorage[phase]=(...args)=>{try{h.c.participant.stop();}catch{}return original(...args);};if(phase==='removeItem'){h.init();h.c.participant.stop();h.c.schedule.stop();await h.c.schedule.drain();}else assert.throws(()=>h.init(),/reentrant/);await assert.rejects(h.c.participant.drain(),/reentrant/);
 if(phase!=='removeItem')assert.equal(h.removed.length,0);
});
test('settings rejection, not-ready and callback failure cannot become completion',async()=>{
 for(const mode of ['http','ready','event']){const h=fixture();h.init();if(mode==='http')h.c.fetch=async()=>({ok:false});if(mode==='ready')h.c.settingsReady=false;if(mode==='event')h.c.eventSource.emit=async()=>{throw false;};h.c.participant.stop();h.c.schedule.stop();const s=await h.c.schedule.drain();assert.notEqual(s.status,'saved');assert.equal(h.map.get('Characters_PerPage'),'25');await assert.rejects(h.c.participant.drain(),/not-persisted/);}
});
test('post-snapshot mutation cannot be covered by earlier HTTP success',async()=>{
 const h=fixture();h.init();let release,started;const gate=new Promise(r=>release=r),ready=new Promise(r=>started=r);
 h.c.fetch=async()=>{started();await gate;return {ok:true,json:async()=>({result:'ok'})};};
 const save=h.c.saveSettings();await ready;h.c.store.setItem('late','value');release();await save;
 h.c.participant.stop();await assert.rejects(h.c.participant.drain(),/not-persisted/);
});
test('missing owner, duplicate binding, document change and forged ticket fail closed',async()=>{
 const h=fixture();assert.throws(()=>vm.runInContext('bindAccountStorageSettingsOwner()',h.c),/already-bound/);h.init();const r=await h.drain();h.c.document={};assert.throws(()=>h.c.participant.assertCompleted(r),/owner-unavailable/);
 const f=fixture();f.init();assert.throws(()=>vm.runInContext('accountStorageSettingsOwner.confirm({}, {})',f.c),/unowned/);
});
test('nonvoid remove and readback retention fail closed',async()=>{for(const mode of ['return','retain']){const h=fixture();h.c.localStorage.removeItem=()=>mode==='return'?false:undefined;h.init();h.c.participant.stop();h.c.schedule.stop();await h.c.schedule.drain();await assert.rejects(h.c.participant.drain(),/remove-unconfirmed/);}});
test('scheduler refusal after state mutation is terminal, no receipt',async()=>{const h=fixture();h.init();h.c.schedule.stop();assert.throws(()=>h.c.store.setItem('x','v'),/schedule-unconfirmed/);await assert.rejects(h.c.participant.drain(),/schedule-unconfirmed/);});

test('external migration source replacement is retained, never rolled back',async()=>{const h=fixture();h.init();h.map.set('Characters_PerPage','newer');h.c.participant.stop();h.c.schedule.stop();await h.c.schedule.drain();await assert.rejects(h.c.participant.drain(),/source-changed/);assert.equal(h.map.get('Characters_PerPage'),'newer');assert.equal(h.removed.length,0);});
test('same-value write after freeze cannot escape admission',async()=>{const h=fixture();h.init();h.c.store.setItem('x','same');await h.drain();assert.throws(()=>h.c.store.setItem('x','same'),/closed/);await assert.rejects(h.c.participant.drain(),/closed/);});
test('repeated init before freeze fails without second migration',async()=>{const h=fixture();h.init();assert.throws(()=>h.init(),/init-once/);assert.equal(h.removed.length,0);await assert.rejects(h.c.participant.drain(),/init-once/);});

test('startup user discovery before first save is accepted; user switch after freeze revokes',async()=>{const h=fixture();h.init();h.c.getCurrentUserHandle=()=> 'alice';const r=await h.drain();h.c.getCurrentUserHandle=()=> 'bob';assert.throws(()=>h.c.participant.assertCompleted(r),/user-changed/);});

// Complete real getSettings body + actual AccountStorage/scheduler/settings save.
// HTTP, other settings loaders and DOM are explicit boundaries, not device proof.
async function actualSettingsStartup(h,{holdUserControls=async()=>{},holdSettingsLoaded=async()=>{},saveResponse=()=>({ok:true,json:async()=>({result:'ok'})})}={}) {
 const source=extract('export async function getSettings(', '\n//MARK: saveSettings()');
 const c=h.c,calls=[];
 vm.runInContext('stsyncSettingsSaveInitialized=false;',c);
 for(const name of new Set([...source.matchAll(/(?<![.\w])([A-Za-z_$][\w$]*)\s*\(/g)].map(m=>m[1]))) {
  if(!['if','for','while','switch','catch','function','return','new','Boolean','JSON','Object','Number','String','parseInt','Promise','Error','TypeError','RangeError','SyntaxError','Array','Map','Set','Date','RegExp'].includes(name)&&!(name in c))c[name]=()=>{};
 }
 const node=new Proxy({},{get:()=>()=>node});
 Object.assign(c,{$:()=>node,settingsReady:false,
  event_types:{SETTINGS_LOADED:"loaded",SETTINGS_UPDATED:"updated"},eventSource:{emit:async event=>{if(event==="loaded")await holdSettingsLoaded(calls);}},
  fetch:async(url,options)=>{
   calls.push(url);
   if(url==='/api/settings/get')return {ok:true,json:async()=>({enable_accounts:true,enable_extensions:false,settings:JSON.stringify({main_api:'textgenerationwebui',firstRun:false})})};
   assert.equal(url,'/api/settings/save');return saveResponse(options);
  },setUserControls:async()=>{await holdUserControls(calls);}});
 vm.runInContext(source,c);
 await c.getSettings();
 return calls;
}
test('real getSettings lasting over debounce interval retains dirty account state until ready then saves',async()=>{
 const h=fixture(true,{realTimers:true});let observed;
 const calls=await actualSettingsStartup(h,{holdUserControls:async calls=>{
  await new Promise(resolve=>setTimeout(resolve,1150));
  assert.equal(h.c.settingsReady,false);assert.deepEqual(calls,['/api/settings/get']);
  assert.equal(h.map.get('Characters_PerPage'),'25','durable migration source not prematurely removed');
  observed=h.c.saveSettingsDebounced();assert.equal(observed,undefined,'readiness wait must not poison scheduler');
 }});
 assert.equal(h.c.settingsReady,true);
 await h.drain();assert.equal(calls.filter(x=>x==='/api/settings/save').length,1);
 assert.equal(h.map.has('Characters_PerPage'),false);
});
test('real initialized account stopped before settings readiness fails drain without sending or confirming',async()=>{
 const h=fixture();h.c.settingsReady=false;let writes=0;h.c.fetch=async()=>{writes++;return {ok:true,json:async()=>({result:'ok'})};};h.init();
 h.c.participant.stop();h.c.schedule.stop();const result=await h.c.schedule.drain();
 assert.equal(result.status,'failed');assert.equal(result.reason,'save-not-ready');assert.equal(result.unresolved,1);assert.equal(writes,0);
 assert.equal(h.map.get('Characters_PerPage'),'25');await assert.rejects(h.c.participant.drain(),/not-persisted/);
});
test('real ready release still permanently latches HTTP settings failure and rejects later account changes',async()=>{
 const h=fixture();const calls=await actualSettingsStartup(h,{saveResponse:()=>({ok:false,statusText:'injected failure'})});
 await new Promise(resolve=>setImmediate(resolve));
 const next=h.c.saveSettingsDebounced();assert.equal(next.status,'failed');assert.equal(next.reason,'settings-save-failed');
 assert.throws(()=>h.c.store.setItem('SelectedNavTab','characters'),/account-settings-schedule-unconfirmed/);
 h.c.schedule.stop();const result=await h.c.schedule.drain();assert.equal(result.reason,'settings-save-failed');assert.ok(result.unresolved>0);
 assert.equal(calls.filter(x=>x==='/api/settings/save').length,1);assert.equal(h.map.get('Characters_PerPage'),'25');
});

test('real settingsReady flag alone does not release saves before awaited SETTINGS_LOADED handlers complete',async()=>{
 const h=fixture(true,{realTimers:true});
 const calls=await actualSettingsStartup(h,{holdSettingsLoaded:async calls=>{
  assert.equal(h.c.settingsReady,true);await new Promise(resolve=>setTimeout(resolve,1150));
  assert.deepEqual(calls,['/api/settings/get']);assert.equal(h.map.get('Characters_PerPage'),'25');
 }});
 await h.drain();assert.equal(calls.filter(x=>x==='/api/settings/save').length,1);
});
