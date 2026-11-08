import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { groupWorldFixture, deferred, tick } from './helpers/group-world-fixture.mjs';

test('default off preserves groups writes and late enable rejects',async t=>{
 const f=await groupWorldFixture(t,{enabled:false}); const res=await f.invoke('/create',{name:'group'});assert.equal(res.statusCode,200);assert.equal(f.writes.length,1);assert.throws(()=>f.enable(),/before first/);
});
test('groups all mkdir is admitted; stopped admission prevents it',async t=>{
 const f=await groupWorldFixture(t);fs.rmdirSync(f.directories.groups);f.control.stop();await assert.rejects(f.invoke('/all'),/closed/);assert.equal(fs.existsSync(f.directories.groups),false);
 const receipt=await f.control.drain();assert.equal(receipt.productionEligible,false);assert.throws(()=>f.control.resume({...receipt}),/Invalid/);f.control.resume(receipt);await f.invoke('/all');assert.equal(fs.existsSync(f.directories.groups),true);f.control.stop();const second=await f.control.drain();assert.notEqual(second,receipt);assert.throws(()=>f.control.resume(receipt));f.control.resume(second);
});
test('migration actual delayed atomic write remains owned after stop',async t=>{
 const f=await groupWorldFixture(t);f.seed();const gate=deferred(),entered=deferred();f.atomicHook(async()=>{entered.resolve();await gate.promise;});const migration=f.ns.migrateGroupChatsMetadataFormat([f.directories]);await entered.promise;f.control.stop();let done=false;const drain=f.control.drain().then(r=>{done=true;return r;});await tick();assert.equal(done,false);await assert.rejects(f.invoke('/edit',{id:'g'}),/closed/);gate.resolve();await migration;const receipt=await drain;assert.equal(f.writes.length,3);assert.equal(JSON.parse(fs.readFileSync(path.join(f.directories.groups,'g.json'))).chat_metadata,undefined);f.control.resume(receipt);
});
test('caught nested migration write errors poison receipt and preserve group metadata',async t=>{
 const f=await groupWorldFixture(t);f.seed();f.atomicHook(async file=>{if(file.endsWith('c.jsonl'))throw new Error('disk full');});await f.ns.migrateGroupChatsMetadataFormat([f.directories]);f.control.stop();await assert.rejects(f.control.drain(),/failed/);assert.ok(JSON.parse(fs.readFileSync(path.join(f.directories.groups,'g.json'))).chat_metadata);assert.throws(()=>f.control.resume({}));
});
test('caught directory and group backup errors poison receipt',async t=>{
 for(const mode of ['directory','backup']) {const f=await groupWorldFixture(t);f.seed();if(mode==='directory')fs.rmSync(f.directories.groups,{recursive:true});else f.copyHook(async()=>{throw new Error('backup denied');});await f.ns.migrateGroupChatsMetadataFormat([f.directories]);f.control.stop();await assert.rejects(f.control.drain(),/failed/);}
});
test('partial group delete reports failure and cannot drain successfully',async t=>{
 const f=await groupWorldFixture(t);f.seed();f.unlinkHook(file=>{if(file.endsWith('d.jsonl'))throw new Error('denied');});const res=await f.invoke('/delete',{id:'g'});assert.equal(res.statusCode,500);assert.equal(res.body.ok,false);assert.equal(fs.existsSync(path.join(f.directories.groupChats,'c.jsonl')),false);assert.equal(fs.existsSync(path.join(f.directories.groups,'g.json')),true);f.control.stop();await assert.rejects(f.control.drain(),/failed/);
});
test('world import is gated before upload unlink; normal import writes real file',async t=>{
 const f=await groupWorldFixture(t,{name:'worldinfo'});const file={originalname:'lore.json',filename:'upload',destination:f.directories.uploads};const upload=path.join(file.destination,file.filename);fs.writeFileSync(upload,'{"entries":{}}');f.control.stop();await assert.rejects(f.invoke('/import',{}, {file}),/closed/);assert.equal(fs.existsSync(upload),true);const receipt=await f.control.drain();f.control.resume(receipt);const res=await f.invoke('/import',{}, {file});assert.equal(res.body.name,'lore');assert.equal(fs.existsSync(upload),false);assert.equal(fs.existsSync(path.join(f.directories.worlds,'lore.json')),true);
});
test('invalid world import after upload unlink is sticky failure',async t=>{
 const f=await groupWorldFixture(t,{name:'worldinfo'});const file={originalname:'bad.json',filename:'upload',destination:f.directories.uploads};fs.writeFileSync(path.join(file.destination,file.filename),'invalid');const res=await f.invoke('/import',{}, {file});assert.equal(res.statusCode,400);f.control.stop();await assert.rejects(f.control.drain(),/failed/);
});
test('world edit/delete real writes and read-only handlers remain available while stopped',async t=>{
 const f=await groupWorldFixture(t,{name:'worldinfo'});await f.invoke('/edit',{name:'lore',data:{entries:{}}});f.control.stop();await assert.rejects(f.invoke('/delete',{name:'lore'}),/closed/);assert.equal((await f.invoke('/get',{name:'lore'})).statusCode,200);assert.equal((await f.invoke('/list')).body.length,1);f.control.resume(await f.control.drain());await f.invoke('/delete',{name:'lore'});assert.equal(fs.existsSync(path.join(f.directories.worlds,'lore.json')),false);
});
test('sync write exception is sticky',async t=>{
 const f=await groupWorldFixture(t,{name:'worldinfo'});f.syncHook(()=>{throw new Error('write denied');});await assert.rejects(f.invoke('/edit',{name:'lore',data:{entries:{}}}),/denied/);f.control.stop();await assert.rejects(f.control.drain(),/failed/);
});
test('owned children drain after parent result and retain false/caught failures',async t=>{
 const f=await groupWorldFixture(t);const control=f.helper.createGroupWorldLifecycle('child-test'),gate=deferred();let replied=false;const op=control.run(token=>{replied=true;token.child(async()=>{await gate.promise;token.child(async()=>{throw new Error('child failure');});});return false;});assert.equal(replied,true);control.stop();let done=false;const drain=control.drain().finally(()=>{done=true;});drain.catch(()=>{});await tick();assert.equal(done,false);gate.resolve();await op;await assert.rejects(drain,/failed/);
});
test('default off migration and delete keep legacy caught-error behavior',async t=>{
 const f=await groupWorldFixture(t,{enabled:false});f.seed();f.atomicHook(async()=>{throw new Error('legacy failure');});await f.ns.migrateGroupChatsMetadataFormat([f.directories]);f.unlinkHook(()=>{throw new Error('delete failure');});fs.unlinkSync(path.join(f.directories.groups,'g.json'));const res=await f.invoke('/delete',{id:'g'});assert.equal(res.body.ok,true);
});
test('default off world writes and late-enable rejection',async t=>{
 const f=await groupWorldFixture(t,{name:'worldinfo',enabled:false});await f.invoke('/edit',{name:'lore',data:{entries:{}}});assert.equal(f.writes.length,1);assert.throws(()=>f.enable(),/before first/);
});
test('all explicitly audited routes reject synchronously when stopped',async t=>{
 for(const name of ['groups','worldinfo']) {const f=await groupWorldFixture(t,{name});f.control.stop();for(const route of name==='groups'?['/all','/create','/edit','/delete']:['/import','/edit','/delete'])assert.throws(()=>f.routes.get(route)(f.request({}),f.response()),/closed/);if(name==='groups')assert.throws(()=>f.ns.migrateGroupChatsMetadataFormat([]),/closed/);const receipt=await f.control.drain();f.control.stop();f.control.resume(receipt);}
});
test('child false result blocks successful receipt',async t=>{
 const f=await groupWorldFixture(t);const control=f.helper.createGroupWorldLifecycle('child-false');await control.run(token=>{token.child(()=>false);});control.stop();await assert.rejects(control.drain(),/failed/);
});
