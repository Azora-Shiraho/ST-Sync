import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
const root=process.env.STSYNC_PATCHED_TREE;
const source=fs.readFileSync(path.join(root,'public/scripts/stsync-scoped-command-client.js'),'utf8');
const flush=async()=>{for(let i=0;i<30;i++)await Promise.resolve();};
function fixture({readyAt=Infinity}={}) {
 let now=0,id=0,polls=0,inFlight=0,maxInFlight=0,aborted=0;
 const timers=new Map(), sleeps=[];
 const page={querySelectorAll(selector){return [{getAttribute(){return selector.includes('boot')?'boot':'document';}}];}};
 const command={bootId:'boot',document:'document',job:'test-job',round:'r'.repeat(43),nonce:'n'.repeat(43),deadline:30000,sequence:1,command:'freeze-drain-scoped'};
 const receipt={};const browser={freeze(){},async drain(){return receipt;},accepts(r){return r===receipt;},abort(){aborted++;},acquireHold(r){assert.equal(r,receipt);return {assertCurrent(){return true;},release(){}};}};
 const ctx={document:page,AbortController,Promise,Error,Date:{now:()=>now},setTimeout(fn,ms){timers.set(++id,{fn,at:now+ms});if(ms===250)sleeps.push(ms);return id;},clearTimeout(id){timers.delete(id);}};
 vm.createContext(ctx);vm.runInContext(source.replace('export function createScopedCommandClient','function createScopedCommandClient')+'\nglobalThis.factory=createScopedCommandClient;',ctx);
 const fetcher=async(url,options)=>{
  assert.equal(options.signal.aborted,false);inFlight++;maxInFlight=Math.max(maxInFlight,inFlight);await Promise.resolve();inFlight--;
  if(url==='/csrf-token')return {ok:true,json:async()=>({token:'csrf'})};
  if(url.endsWith('/ack'))return {ok:true,status:200};
  polls++;const sequence=JSON.parse(options.body).sequence;
  if(sequence===0)return {ok:true,status:200,json:async()=>command};
  if(now<readyAt)return {ok:true,status:204};
  return {ok:true,status:200,json:async()=>({...command,sequence:3,command:'recheck-scoped'})};
 };
 const controller=new AbortController();const client=ctx.factory({browser,page,fetcher});const result=client.run({signal:controller.signal});result.catch(()=>{});
 return {client,result,controller,timers,sleeps,get polls(){return polls;},get maxInFlight(){return maxInFlight;},get aborted(){return aborted;},async next(){await flush();const next=[...timers.entries()].sort((a,b)=>a[1].at-b[1].at)[0];assert.ok(next);now=next[1].at;timers.delete(next[0]);next[1].fn();await flush();}};
}
test('29 second drain stays serial and below old 256 request ceiling',async()=>{
 const f=fixture({readyAt:29000});await flush();
 while(f.client.state!=='claimed')await f.next();
 const result=await f.result;assert.equal(result.exportReady,false);assert.equal(f.client.assertCurrent(),true);
 assert.ok(f.polls<=119);assert.equal(f.maxInFlight,1);assert.ok(f.sleeps.length>100);
 f.controller.abort();assert.equal(f.timers.size,0);assert.throws(()=>f.client.assertCurrent());
});
test('30 second deadline interrupts poll wait and never issues a late poll',async()=>{
 const f=fixture();await flush();while(f.client.state!=='failed')await f.next();
 await assert.rejects(f.result);assert.ok(f.polls<=121);assert.equal(f.maxInFlight,1);assert.equal(f.timers.size,0);assert.ok(f.aborted>0);
 const count=f.polls;await flush();assert.equal(f.polls,count);
});
test('cancel while waiting removes timer and prevents further requests',async()=>{
 const f=fixture();await flush();assert.equal(f.client.state,'awaiting-server');assert.equal(f.timers.size,2);
 const count=f.polls;f.controller.abort();await assert.rejects(f.result);assert.equal(f.timers.size,0);await flush();assert.equal(f.polls,count);
});
