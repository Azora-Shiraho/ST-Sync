import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
const source=fs.readFileSync(path.join(process.env.STSYNC_PATCHED_TREE,'public/script.js'),'utf8');
const start=source.indexOf('export async function sendTextareaMessage()');
const end=source.indexOf('\n/**',start);
assert.ok(start>=0&&end>start);
function fixture({offline=true,send=false,command=false,swipe=0,run=async()=> 'owned',legacy=async()=> 'legacy'}={}){
 const calls=[];const ctx=vm.createContext({
  swipeState:swipe,SWIPE_STATE:{NONE:0,EDITING:1},is_send_press:send,isExecutingCommandsFromChatInput:command,
  toastr:{warning(){calls.push('warning');}},t:(x)=>x,
  isOfflineGenerationStartup:()=>offline,hideSwipeButtons:()=>calls.push('hide'),showSwipeButtons:()=>calls.push('show'),
  generateNormalForSync:async()=>{calls.push('owned');return run();},Generate:async type=>{calls.push('legacy:'+type);return legacy();},
  $:()=>({val:()=> 'hello'}),chat:[],power_user:{continue_on_send:false},selected_group:null,this_chid:0,name2:'card',neutralCharacterName:'Assistant',
  newAssistantChat:()=>assert.fail('must not create a chat outside owned path'),hasPendingFileAttachment:()=>false,
 });
 vm.runInContext(source.slice(start,end).replace('export ',''),ctx);
 return {calls,send:()=>ctx.sendTextareaMessage()};
}
test('real send entry dispatches offline mode only to owned normal generation',async()=>{
 const f=fixture();assert.equal(await f.send(),'owned');assert.deepEqual(f.calls,['hide','owned','show']);
});
test('unsupported offline scope is not retried through legacy Generate and restores controls',async()=>{
 const error=new Error('normal-generation-scope-unsupported');const f=fixture({run:async()=>{throw error;}});
 await assert.rejects(f.send(),e=>e===error);assert.deepEqual(f.calls,['hide','owned','show']);
});
test('ordinary default send path remains legacy and never claims offline ownership',async()=>{
 const f=fixture({offline:false});assert.equal(await f.send(),'legacy');assert.deepEqual(f.calls,['hide','legacy:normal','show']);
});
test('existing busy and edit exclusions precede any offline admission',async()=>{
 for(const args of [{send:true},{command:true},{swipe:2},{swipe:1}]){
  const f=fixture(args);await f.send();assert.equal(f.calls.includes('owned'),false);assert.equal(f.calls.includes('hide'),false);
 }
});
