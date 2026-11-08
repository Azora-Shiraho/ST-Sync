import {test} from 'node:test';
import assert from 'node:assert/strict';
import {chatBackupFixture} from './helpers/chat-backup-fixture.mjs';
import {fixture} from './helpers/settings-backup-fixture.mjs';
test('actual chat module retains every falsy synchronous primary failure', async t=>{
 for(const value of [undefined,null,false,0,'']) {
  const f=await chatBackupFixture(t);
  f.writeHook(()=>{throw value;});
  await f.save('bad').then(()=>assert.fail('accepted'),e=>assert.equal(e,value));
  f.control.stop(); await assert.rejects(f.control.drain(),e=>e.errors.includes(value));
 }
});
test('chat receipts cannot cross distinct module instances',async t=>{
 const a=await chatBackupFixture(t);
 const b=await chatBackupFixture(t);
 a.control.stop();b.control.stop(); const ra=await a.control.drain();const rb=await b.control.drain();
 assert.throws(()=>a.control.resume(rb)); assert.throws(()=>b.control.resume(ra));
 a.control.resume(ra);b.control.resume(rb);
});
test('settings receipts reject cross-instance and superseded same-stopped-state receipt',async t=>{
 const a=await fixture(t), b=await fixture(t);const ca=a.api.enableSettingsBackupLifecycle(),cb=b.api.enableSettingsBackupLifecycle();
 const ra=await ca.stopAndDrain(),rb=await cb.stopAndDrain();
 assert.throws(()=>ca.resume(rb));assert.throws(()=>cb.resume(ra));
 const ra2=await ca.stopAndDrain(); assert.throws(()=>ca.resume(ra));ca.resume(ra2);cb.resume(rb);
});
