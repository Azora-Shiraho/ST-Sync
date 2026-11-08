import {test} from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import {chatBackupFixture as fixture, deferred, tick} from './helpers/chat-backup-fixture.mjs';

test('disabled lifecycle retains legacy backup queue and exit flush',async t=>{
    const f=await fixture(t,{enabled:false}); await f.save('first');await f.save('second');
    assert.equal(f.legacy.length,1);assert.equal(f.backupWrites().length,1);
    f.exits[0]();assert.equal(f.backupWrites().length,2);
    assert.throws(()=>f.ns.enableChatBackupLifecycle(),/before chat saves/);
});
test('enable after a save is denied even with backups disabled',async t=>{
    const f=await fixture(t,{enabled:false,backups:false});await f.save('first');
    assert.throws(()=>f.ns.enableChatBackupLifecycle(),/before chat saves/);
    assert.equal(f.backupWrites().length,0);
});
test('stop closes save admission immediately; drain persists final coalesced backup',async t=>{
    const f=await fixture(t);await f.save('one');await f.save('two');
    f.control.stop();assert.equal(f.timers[0].cleared,true);
    await assert.rejects(f.save('blocked'),/closed/);
    const receipt=await f.control.drain();assert.equal(receipt.productionEligible,false);
    assert.equal(f.disk(),'two');assert.equal(f.backupWrites().length,2);
    assert.match(f.backupWrites().at(-1).data,/two/);
    assert.throws(()=>f.control.resume({...receipt}),/Invalid/);
    f.control.resume(receipt);assert.throws(()=>f.control.resume(receipt),/Invalid/);
    await f.save('three');assert.equal(f.disk(),'three');
});
test('drain waits admitted integrity await, then its final chat and backup writes',async t=>{
    const f=await fixture(t);await f.save('old');const gate=deferred();f.integrityHook(()=>gate.promise);
    const saving=f.save('new');f.control.stop();let done=false;
    const draining=f.control.drain().then(value=>{done=true;return value;});
    await tick();assert.equal(done,false);assert.equal(f.disk(),'old');
    gate.resolve();await saving;await draining;
    assert.equal(f.disk(),'new');assert.match(f.backupWrites().at(-1).data,/new/);
});
test('stale retained timer is inert after stop and resume, including newer same-key timer',async t=>{
    const f=await fixture(t);await f.save('one');await f.save('two');const old=f.timers[0].callback;
    f.control.stop();old();assert.equal(f.backupWrites().length,1);
    const receipt=await f.control.drain();f.exits[0]();const count=f.writes.length;
    old();assert.equal(f.writes.length,count);f.control.resume(receipt);
    await f.save('three');await f.save('four');const before=f.writes.length;
    old();assert.equal(f.writes.length,before);f.timers.at(-1).callback();assert.match(f.backupWrites().at(-1).data,/four/);
});
test('independent chat keys retain both final backups',async t=>{
    const f=await fixture(t);await f.save('a1','a');await f.save('b1','b');await f.save('a2','a');await f.save('b2','b');
    f.control.stop();await f.control.drain();assert.equal(f.backupWrites().length,4);
    assert.match(f.backupWrites().at(-2).data,/a2/);assert.match(f.backupWrites().at(-1).data,/b2/);
});
test('admitted async failure rejects drain and cannot resume',async t=>{
    const f=await fixture(t);await f.save('old');const gate=deferred();f.integrityHook(()=>gate.promise);
    const saving=f.save('bad');const rejected=assert.rejects(saving,/read failure/);
    f.control.stop();const drain=f.control.drain();gate.reject(new Error('read failure'));
    await rejected;await assert.rejects(drain,/drain failed/);assert.throws(()=>f.control.resume({}),/Invalid/);
    await assert.rejects(f.save('blocked'),/closed/);
});
test('timer backup failure is retained even though callback does not throw',async t=>{
    const f=await fixture(t);await f.save('one');await f.save('two');
    f.writeHook(file=>{if(file.startsWith(f.backupDirectory+path.sep))throw new Error('disk full');});
    f.timers[0].callback();f.control.stop();await assert.rejects(f.control.drain(),/drain failed/);
});
test('retention failure fails drain but remaining keys still flush',async t=>{
    const f=await fixture(t);await f.save('a1','a');await f.save('b1','b');await f.save('a2','a');await f.save('b2','b');
    f.retentionHook(()=>{throw new Error('retention failure');});f.control.stop();
    await assert.rejects(f.control.drain(),/drain failed/);assert.equal(f.backupWrites().length,4);
});
test('backups disabled still tracks save lifetime and admits no background timers',async t=>{
    const f=await fixture(t,{backups:false});await f.save('old');const gate=deferred();f.integrityHook(()=>gate.promise);
    const save=f.save('new');f.control.stop();let done=false;const drain=f.control.drain().then(()=>done=true);
    await tick();assert.equal(done,false);gate.resolve();await save;await drain;assert.equal(f.disk(),'new');assert.equal(f.timers.length,0);
});
test('actual group save route shares tracking and reports closed admission as failure',async t=>{
    const f=await fixture(t);f.control.stop();let status=200;
    const response={status(value){status=value;return this;},send(value){return value;},sendStatus(value){status=value;return value;}};
    const result=await f.routes.get('/group/save')({body:{id:'group',chat:f.data('blocked')},user:{profile:{handle:'user'},directories:{groupChats:f.root,backups:f.backupDirectory}}},response);
    assert.equal(status,500);assert.ok(result.error);assert.equal(fs.existsSync(path.join(f.root,'group.jsonl')),false);
    await f.control.drain();
});
test('primary write failure poisons drain even if caller catches rejection',async t=>{
    const f=await fixture(t);f.writeHook(()=>{throw new Error('primary write failure');});
    await assert.rejects(f.save('bad'),/primary write failure/);f.control.stop();
    await assert.rejects(f.control.drain(),/drain failed/);assert.equal(f.backupWrites().length,0);
});
test('leading backup failure propagates only in enabled mode',async t=>{
    for(const enabled of [false,true]) {
        const f=await fixture(t,{enabled});f.retentionHook(()=>{throw new Error('cleanup');});
        if(enabled){await assert.rejects(f.save('data'),/cleanup/);f.control.stop();await assert.rejects(f.control.drain(),/drain failed/);}
        else await f.save('data');
        assert.equal(f.disk(),'data');
    }
});
test('drain is single-flight, requires stop and issues a fresh receipt each cycle',async t=>{
    const f=await fixture(t);await assert.rejects(f.control.drain(),/Stop/);
    f.control.stop();const a=f.control.drain();assert.equal(a,f.control.drain());const receipt=await a;
    f.control.resume(receipt);f.control.stop();const next=await f.control.drain();assert.notEqual(next,receipt);
    assert.throws(()=>f.control.resume(receipt),/Invalid/);f.control.resume(next);
});
