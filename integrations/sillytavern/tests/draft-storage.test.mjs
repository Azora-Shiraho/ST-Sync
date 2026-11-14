import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import vm from 'node:vm';
import { setup } from './helpers/normal-generation-fixture.mjs';
const root = process.env.STSYNC_PATCHED_TREE;
if (!root || !process.env.STSYNC_UPSTREAM_TREE) throw new Error('Missing pinned source or candidate');
const utils = await fs.readFile(process.env.STSYNC_UPSTREAM_TREE+'/public/scripts/utils.js','utf8');
const debounceSource = utils.slice(utils.indexOf('export function debounce('),utils.indexOf('\n/**',utils.indexOf('export function debounce('))).replace('export ','');
const ross = await fs.readFile(root+'/public/scripts/RossAscends-mods.js','utf8');
const source = (await fs.readFile(root+'/public/scripts/stsync-draft-storage.js','utf8')).replace(/^import .*;$/gm,'').replace(/^export /gm,'');
const block = ross.slice(ross.indexOf('const getUserInputKey'), ross.indexOf('// Make the DIV')).replace(/^export /gm,'');
const listener = ross.slice(ross.indexOf('    draftWriter.bind(sendTextArea);'), ross.indexOf('\n    restoreUserInput();',ross.indexOf('    draftWriter.bind(sendTextArea);')));
function fixture(active=true) {
    const h=setup(); const c=h.c, callbacks=[], map=new Map(), writes=[];
    let user='alice', chat='one', now=0;
    const input={value:'hello',isConnected:true,style:{},addEventListener(type,callback){this.listener=callback;},dispatchEvent(e){e.target=this;if(!this.block)this.listener(e);return true;}};
    const document={...c.document,getElementById(){return this.input;},input};input.ownerDocument=document;
    const $=c.$;c.$=selector=>{const obj=$(selector);obj.val=function(value){if(value===undefined)return document.input.value;document.input.value=value;return this;};obj[0]=document.input;return obj;};
    Object.assign(c,{document,sendTextArea:input,Event:class{constructor(type){this.type=type;}},cssAutofit:true,
        active_group:null,active_character:'char', getCurrentUserHandle:()=>user,getCurrentChatId:()=>chat,
        debounce_timeout:{standard:300},isOfflineGenerationStartup:()=>active,
        setTimeout(fn){callbacks.push(fn);return callbacks.length;},clearTimeout(){},
        localStorage:{setItem(k,v){writes.push([k,v]);map.set(k,v);},getItem(k){return map.get(k)??null;}},
        debounce:(fn)=>fn, Date:class extends Date {static now(){return now;}}});
    vm.runInContext('const debounceMap=new Map();'+debounceSource+source+'\n'+block+'\n'+listener+'\nvar participant=draftStorageParticipant;',c);
    return {...h,input,callbacks,map,writes,writer:c.participant, event(){input.dispatchEvent(new c.Event('input'));},
        user(value){user=value;},chat(value){chat=value;},clock(value){now=value;}};
}
test('actual Ross listener accepts pending debounce then strict flush/readback; stale timer inert',async()=>{
 const h=fixture();h.event();h.writer.stop();const receipt=await h.writer.drain();assert.deepEqual(h.writes,[['alice_userInput','hello']]);h.callbacks.forEach(fn=>fn());assert.equal(h.writes.length,1);h.writer.assertCompleted(receipt);assert.equal(receipt.exportReady,false);
});
test('real full Generate uses real private owner to clear and retain pending draft after stop',async()=>{
 const h=fixture();h.event();h.c.pingServer=async()=>{h.writer.stop();h.input.block=true;return true;};
 assert.equal(String(await h.run()),'reply');assert.deepEqual(h.writes,[['alice_userInput','hello']]);const receipt=await h.writer.drain();assert.deepEqual(h.writes,[['alice_userInput','hello'],['alice_userInput','']]);h.writer.assertCompleted(receipt);
});
test('generated event passes exact-event exemption, no reentrant ambient authority',async()=>{
 const h=fixture();h.event();h.c.pingServer=async()=>{h.writer.stop();return true;};await h.run();await h.writer.drain();assert.equal(h.writes.length,2);
});
for(const mode of ['user','chat','input','document','chatObject'])test('pending '+mode+' switch fails without moving draft',async()=>{
 const h=fixture();h.event();if(mode==='user')h.user('bob');if(mode==='chat')h.chat('two');if(mode==='input')h.c.document.input={...h.input};if(mode==='document')h.c.document={...h.c.document};if(mode==='chatObject')h.c.chat=[];
 try{h.writer.stop();}catch(error){assert.match(error.message,/changed/);}await assert.rejects(h.writer.drain(),/changed/);assert.equal(h.writes.length,0);
});
for(const reason of [undefined,null,false,0,''])for(const method of ['setItem','getItem'])test('falsy '+method+' failure '+String(reason)+' remains terminal',async()=>{
 const h=fixture();h.event();h.c.localStorage[method]=()=>{throw reason;};h.writer.stop();await assert.rejects(h.writer.drain(),e=>e===reason);await assert.rejects(h.writer.drain(),e=>e===reason);
});
test('readback mismatch and nonvoid setter fail',async()=>{
 for(const mode of ['read','write']){const h=fixture();h.event();h.c.localStorage[mode==='read'?'getItem':'setItem']=()=>false;h.writer.stop();await assert.rejects(h.writer.drain(),/mismatch|unconfirmed/);}
});
test('post-stop synthetic event rejects even if caught by dispatch boundary',async()=>{
 const h=fixture();h.event();h.writer.stop();assert.throws(()=>h.event(),/closed/);await assert.rejects(h.writer.drain(),/closed/);assert.equal(h.writes.length,0);
});
test('completed receipt revoked by context, storage tamper, new event or cancellation',async()=>{
 for(const mode of ['context','storage','event','cancel']){const h=fixture();h.event();h.writer.stop();const r=await h.writer.drain();if(mode==='context')h.user('bob');if(mode==='storage')h.map.set('alice_userInput','foreign');if(mode==='event')assert.throws(()=>h.event());if(mode==='cancel')h.writer.abort(false);assert.throws(()=>h.writer.assertCompleted(r));}
});
test('deadline and cancellation preserve failure; no late success',async()=>{
 const h=fixture();h.event();h.writer.stop();h.c.localStorage.setItem=(key,value)=>{h.map.set(key,value);h.clock(2000);};await assert.rejects(h.writer.drain({timeoutMs:1}),/deadline/);h.callbacks.forEach(fn=>fn());await assert.rejects(h.writer.drain(),/deadline/);
 const g=fixture();g.event();g.writer.stop();await assert.rejects(g.writer.drain({signal:{aborted:true}}),/cancelled/);assert.equal(g.writes.length,0);
});
test('forged generation token cannot clear composer after stop',async()=>{const h=fixture();h.writer.stop();assert.throws(()=>h.c.clearComposerForAcceptedGeneration({}),/owner/);assert.equal(h.input.value,'hello');await assert.rejects(h.writer.drain());});
test('ordinary real saveUserInput keeps original localStorage semantics',()=>{const h=fixture(false);h.c.localStorage.setItem=()=>false;h.event();assert.equal(h.writes.length,0);h.callbacks.at(-1)();assert.equal(h.input.style.height,'auto');assert.throws(()=>h.writer.stop(),/managed/);});
test('old timer does not flush newer debounce and valid newest timer flushes once',async()=>{const h=fixture();h.event();h.input.value='new';h.event();h.callbacks[0]();assert.equal(h.writes.length,0);h.callbacks[1]();assert.deepEqual(h.writes,[['alice_userInput','new']]);h.writer.stop();await h.writer.drain();assert.equal(h.writes.length,1);});

test('receipt readback cannot conceal synchronous revocation',async()=>{const h=fixture();h.event();h.writer.stop();const r=await h.writer.drain();h.c.localStorage.getItem=key=>{h.writer.abort(false);return h.map.get(key);};assert.throws(()=>h.writer.assertCompleted(r),e=>e===false);});
test('stale generation owner cannot clear after its real root completes',async()=>{const h=fixture();let owner;await h.c.authority.controller.run(token=>{owner=token;});h.writer.stop();assert.throws(()=>h.c.clearComposerForAcceptedGeneration(owner),/owner/);assert.equal(h.input.value,'hello');});
test('unattributed event nested inside generation dispatch revokes the result',async()=>{const h=fixture();h.c.pingServer=async()=>{h.writer.stop();return true;};const dispatch=h.input.dispatchEvent;h.input.dispatchEvent=function(event){dispatch.call(this,event);try{dispatch.call(this,new h.c.Event('input'));}catch{}};await assert.rejects(h.run(),/closed|reentrant/);await assert.rejects(h.writer.drain(),/closed|reentrant/);});
test('unbound participant cannot stop or create receipt',async()=>{const h=fixture();const writer=vm.runInContext('createDraftWriter(()=>({}),()=>{},()=>{})',h.c);assert.throws(()=>writer.stop(),/not-bound/);await assert.rejects(writer.drain(),/not-bound/);});

test('no-pending stop cannot adopt programmatic changes during later phases',async()=>{for(const mode of ['value','user','chat','input']){const h=fixture();h.writer.stop();await Promise.resolve();if(mode==='value')h.input.value='untracked';if(mode==='user')h.user('bob');if(mode==='chat')h.chat('two');if(mode==='input')h.c.document.input={...h.input};await assert.rejects(h.writer.drain(),/changed/);assert.equal(h.writes.length,0);}});
test('no-pending returned receipt cannot adopt programmatic mutation during server wait',async()=>{const h=fixture();h.writer.stop();const r=await h.writer.drain();await Promise.resolve();h.input.value='untracked';assert.throws(()=>h.writer.assertCompleted(r),/changed/);});
test('repeated stop does not replace the frozen baseline',async()=>{const h=fixture();h.writer.stop();h.input.value='untracked';h.writer.stop();await assert.rejects(h.writer.drain(),/changed/);});

test('authentic generation clear cannot adopt untracked post-stop mutation',async()=>{const h=fixture();await assert.rejects(h.c.authority.controller.run(owner=>{h.writer.stop();h.input.value='foreign';h.c.clearComposerForAcceptedGeneration(owner);}),/changed/);assert.equal(h.input.value,'foreign');assert.equal(h.writes.length,0);});

test('same-tab replacement synchronously seals and restores composer only for exact context',()=>{
 const h=fixture();h.event();h.writer.assertReplacementIdle();const saved=h.writer.sealReplacementDraft();assert.equal(saved.value,'hello');assert.equal(h.map.get('alice_userInput'),'hello');assert.throws(()=>h.writer.assertReplacementIdle());
 const restored=fixture();restored.writer.restoreReplacementDraft(saved);assert.equal(restored.input.value,'hello');assert.equal(restored.map.get('alice_userInput'),'hello');
 const other=fixture();other.user('bob');assert.throws(()=>other.writer.restoreReplacementDraft(saved),/context-mismatch/);assert.equal(other.writes.length,0);
});
