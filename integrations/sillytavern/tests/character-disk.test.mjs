import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { fixture,deferred } from './helpers/character-disk-fixture.mjs';
const tick=()=>new Promise(r=>setImmediate(r));
test('init race shares initialization, stop blocks admission synchronously and waits cache fill',async t=>{
 const gate=deferred(), parse=deferred();const f=await fixture(t,{init:()=>gate.promise,parse:()=>parse.promise}); const ctl=f.diskCache.enableLifecycle();
 const a=f.read(),b=f.read();await tick();assert.equal(f.events.filter(x=>x==='init').length,1);
 const drain=ctl.drain();let done=false;drain.then(()=>done=true);await assert.rejects(f.read(),/closed/);gate.resolve();await tick();assert.equal(done,false);assert.equal(f.timers.length,0);
 parse.resolve();await Promise.all([a,b]);const receipt=await drain;assert.equal(receipt.productionEligible,false);assert.equal(f.events.filter(x=>x==='set-end').length,2);assert.equal(f.options().writeQueue,false);assert.ok(!f.events.includes('internal-timer'));
});
test('managed raw handles cannot escape and activation after a disabled operation is rejected',async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();await assert.rejects(f.diskCache.instance(),/Raw/);await ctl.drain();
 const g=await fixture(t);await g.read();assert.throws(()=>g.diskCache.enableLifecycle(),/before first/);
});
test('stop invalidates queued old timers across resume and dispose closes admission',async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();await f.read();const old=f.timers[0];ctl.stop();assert.equal(old.cleared,true);const receipt=await ctl.drain();ctl.resume(receipt);const n=f.events.length;old.fn();await tick();assert.equal(f.events.length,n);assert.equal(f.timers.length,2);f.diskCache.dispose();await assert.rejects(f.read(),/closed/);
});
for(const value of [undefined,null,false,0,'']) test('falsy initialization rejection stays failed: '+String(value),async t=>{
 const f=await fixture(t,{init:()=>Promise.reject(value)});const ctl=f.diskCache.enableLifecycle();await assert.rejects(f.read());await assert.rejects(ctl.drain(),e=>e instanceof AggregateError&&e.errors.length===1);assert.throws(()=>ctl.resume(),/Successful/);
});
test('accepted setItem failure remains visible even if caller catches it',async t=>{
 const f=await fixture(t,{set:()=>Promise.reject(false)});const ctl=f.diskCache.enableLifecycle();await assert.rejects(f.read());await assert.rejects(ctl.drain(),AggregateError);
});
test('final queued pruning awaits actual removeItem and uses original keys',async t=>{
 const gate=deferred();const f=await fixture(t,{remove:()=>gate.promise});const ctl=f.diskCache.enableLifecycle();await f.read();await f.write();
 const drain=ctl.drain();let done=false;drain.then(()=>done=true);while(!f.events.includes('remove-start'))await tick();assert.equal(done,false);gate.resolve();await drain;assert.ok(f.events.includes('remove-end'));
});
test('final pruning failures propagate and false character writes fail closed',async t=>{
 const f=await fixture(t,{remove:()=>Promise.reject(null)});const ctl=f.diskCache.enableLifecycle();await f.read();await f.write();await assert.rejects(ctl.drain(),AggregateError);
 const g=await fixture(t,{write:()=>{throw Error('write failed');}});const c=g.diskCache.enableLifecycle();await assert.rejects(g.write(),/Character write failed/);await assert.rejects(c.drain(),AggregateError);
});
test('verification tracks in-flight remove and preserves other users cache entries',async t=>{
 const gate=deferred();const f=await fixture(t,{remove:()=>gate.promise});const ctl=f.diskCache.enableLifecycle();await f.read();
 const cache=path.join(f.dir,'_cache','characters');const key='/another-user/other.png-1';const hashed=crypto.createHash('sha256').update(key).digest('hex');fs.writeFileSync(path.join(cache,hashed),JSON.stringify({key,value:'other'}));
 const p=f.diskCache.verify([{characters:f.characters}]);while(!f.events.includes('remove-start'))await tick();const drain=ctl.drain();gate.resolve();await p;await drain;assert.equal(fs.existsSync(path.join(cache,hashed)),true);
});
test('queued handle added during periodic pruning is retained for final pass',async t=>{
 const gate=deferred();let first=true;const f=await fixture(t,{remove:()=>{if(first){first=false;return gate.promise;}}});const ctl=f.diskCache.enableLifecycle();await f.read();await f.write();
 f.timers[0].fn();while(!f.events.includes('remove-start'))await tick();await f.read();await f.write();const drain=ctl.drain();gate.resolve();await drain;assert.ok(f.events.filter(x=>x==='remove-end').length>=1);
});
test('init completion after stop never installs periodic timer',async t=>{
 const gate=deferred();const f=await fixture(t,{init:()=>gate.promise});const ctl=f.diskCache.enableLifecycle();const p=f.diskCache.verify([{characters:f.characters}]);await tick();ctl.stop();gate.resolve();await p;await ctl.drain();assert.equal(f.timers.length,0);
});
test('pinned real node-persist 4.0.4 writes and removes real isolated cache files',async t=>{
 const f=await fixture(t,{realStorage:true});const ctl=f.diskCache.enableLifecycle();await f.read();
 const cache=path.join(f.dir,'_cache','characters');assert.equal(fs.readdirSync(cache).length,1);await f.write();const result=await ctl.drain();assert.equal(result.productionEligible,false);assert.equal(fs.readdirSync(cache).length,0);
 ctl.resume(result);await f.read();await ctl.drain();assert.equal(fs.readdirSync(cache).length,1);
});
test('resume requires exact frozen successful receipt, never copied, cross-instance or reused',async t=>{
 const f=await fixture(t),g=await fixture(t);const a=f.diskCache.enableLifecycle(),b=g.diskCache.enableLifecycle();
 const receipt=await a.drain(),other=await b.drain();assert.equal(Object.isFrozen(receipt),true);
 for(const invalid of [undefined,{}, {...receipt},other])assert.throws(()=>a.resume(invalid),/Exact/);
 a.resume(receipt);assert.throws(()=>a.resume(receipt),/Successful/);const next=await a.drain();assert.throws(()=>a.resume(receipt),/Exact/);a.resume(next);await a.drain();
});
test('unsupported private instance methods and queue options fail closed before init',async t=>{
 for(const mutateInstance of [x=>delete x.startWriteQueueInterval,x=>delete x.queueWriteFile,x=>x.options.writeQueue=true,x=>x.options.expiredInterval=1]){
  const f=await fixture(t,{mutateInstance});const ctl=f.diskCache.enableLifecycle();await assert.rejects(f.read(),/queue contract/);await assert.rejects(ctl.drain(),AggregateError);assert.equal(f.events.includes('init'),false);
 }
});
test('disabled write keeps original false-result behavior for malformed requests',async t=>{
 const f=await fixture(t);
 for(const request of [undefined,{}, {user:{}}, {user:{profile:{}}}]) {
  assert.equal(await f.writeCharacterData('source','data','a',request),false);
 }
});
test('managed malformed write is admitted and remains a failed drain',async t=>{
 const f=await fixture(t);const ctl=f.diskCache.enableLifecycle();await assert.rejects(f.writeCharacterData('source','data','a',undefined));await assert.rejects(ctl.drain(),AggregateError);
});
