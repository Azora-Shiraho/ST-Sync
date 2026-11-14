import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import {createHash} from 'node:crypto';
import {pathToFileURL} from 'node:url';
import {CHATU8_CONFIG_PROFILE as profile,createFreshChatu8ConfigContainer} from '../src/chatu8-config-storage.mjs';
const {IDBFactory}=await import(pathToFileURL(process.env.STSYNC_FAKE_INDEXEDDB_MODULE).href);
const source=fs.readFileSync(process.env.STSYNC_CHATU8_SOURCE,'utf8');
assert.equal(createHash('sha256').update(source).digest('hex'),profile.sourceSha256);
const writerSource=source.slice(source.indexOf('async function openConfigDB()'),source.indexOf('async function dbReadConfigImage('));
assert.ok(writerSource.includes('async function dbWriteConfigImage('));
function owner(factory=new IDBFactory(),user='fixture-alice'){
 const binding={user,live:true};return{factory,binding,open:()=>createFreshChatu8ConfigContainer({indexedDB:factory,user,accountId:'isolated-source/account',currentUser:()=>binding.user,sourceSha256:profile.sourceSha256,assertIsolatedContext(){if(!binding.live)throw Error('isolated-context-revoked');}})};
}
function upstreamWriter(factory){return new Function('indexedDB','console',`const CONFIG_DB_NAME='chatu8_config_images',CONFIG_DB_VERSION=2,CONFIG_STORE_NAME='config_images';let configDb;${writerSource};let pending=0;const originalOpen=openConfigDB;openConfigDB=async()=>{const value=await originalOpen();if(!value.__tracked){value.__tracked=true;const originalTransaction=value.transaction.bind(value);value.transaction=(...args)=>{const tx=originalTransaction(...args);if(args[1]==='readwrite'){pending++;tx.addEventListener('complete',()=>pending--,{once:true});tx.addEventListener('abort',()=>pending--,{once:true});}return tx;};}return value;};return {write:dbWriteConfigImage,close:()=>configDb?.close(),get pending(){return pending;}};`)(factory,{log(){},error(){}});}
async function count(factory){const db=await new Promise((resolve,reject)=>{const req=factory.open(profile.database);req.onsuccess=()=>resolve(req.result);req.onerror=reject;});const value=await new Promise((resolve,reject)=>{const req=db.transaction(profile.store).objectStore(profile.store).count();req.onsuccess=()=>resolve(req.result);req.onerror=reject;});db.close();return value;}
test('actual pinned config-image writer drains and roundtrips every record into an isolated account container',async()=>{
 const a=owner(),sourceContainer=await a.open(),writer=upstreamWriter(a.factory);
 const pending=sourceContainer.write(()=>writer.write('cfgfile_fixture',{data:new Uint8Array([1,2,255]).buffer,kind:'audio',mimeType:'audio/mpeg',fileName:'isolated.mp3',size:3,date:11}));
 await pending;assert.ok(writer.pending>0,'upstream request promise precedes transaction completion');await sourceContainer.write(()=>writer.write('image_fixture',new Blob(['image-bytes'],{type:'image/png'})));const viewWrite=sourceContainer.write(()=>writer.write('text_fixture','data:image/png;base64,AQID'));
 const exporting=sourceContainer.freezeAndExport();await viewWrite;const snapshot=await exporting;
 assert.equal(writer.pending,0,'export waits for completed write transactions');assert.equal(snapshot.rows.length,3);assert.deepEqual([...snapshot.rows[0].bytes],[1,2,255]);
 await assert.rejects(sourceContainer.write(()=>writer.write('late',new ArrayBuffer(1))),/writer-closed/);
 const b=owner(),target=await b.open();const result=await target.restore(snapshot);assert.equal(result.productionEligible,false);assert.equal(await count(b.factory),3);
 const again=await target.freezeAndExport();assert.deepEqual(again,snapshot);writer.close();sourceContainer.close();target.close();
});
test('existing unowned database cannot be adopted and remains intact',async()=>{const a=owner(),writer=upstreamWriter(a.factory);await writer.write('existing',new Blob(['synthetic'],{type:'image/png'}));await assert.rejects(a.open(),/unowned-database/);assert.equal(await count(a.factory),1);writer.close();});
test('account changes, wrong source identity and target conflicts reject without overwriting',async()=>{
 await assert.rejects(createFreshChatu8ConfigContainer({indexedDB:new IDBFactory(),user:'fixture-alice',accountId:'scope',currentUser:()=> 'fixture-alice',sourceSha256:'0'.repeat(64),assertIsolatedContext(){}}),/container-binding/);
 const a=owner(),s=await a.open(),w=upstreamWriter(a.factory);await s.write(()=>w.write('one',new ArrayBuffer(2)));const snapshot=await s.freezeAndExport();
 const b=owner(undefined,'fixture-bob'),target=await b.open();await assert.rejects(target.restore(snapshot),/restore-binding/);assert.equal(await count(b.factory),0);target.close();
 const c=owner(),conflict=await c.open(),cw=upstreamWriter(c.factory);await conflict.write(()=>cw.write('other',new ArrayBuffer(3)));await assert.rejects(conflict.restore(snapshot),/target-conflict/);assert.equal(await count(c.factory),1);cw.close();conflict.close();
 const d=owner(),changed=await d.open();d.binding.user='fixture-bob';await assert.rejects(changed.freezeAndExport(),/account-changed/);changed.close();w.close();s.close();
});

test('cursor budgets and unsupported views reject before byte encoding',async()=>{
 const factory=new IDBFactory();const container=await createFreshChatu8ConfigContainer({indexedDB:factory,user:'fixture',accountId:'scope',currentUser:()=> 'fixture',sourceSha256:profile.sourceSha256,assertIsolatedContext(){},maxBytes:16});
 const writer=upstreamWriter(factory);await container.write(()=>writer.write('large',new Blob([new Uint8Array(32)])));
 await assert.rejects(container.freezeAndExport(),/byte-budget/);writer.close();container.close();
 const other=owner(),viewContainer=await other.open(),viewWriter=upstreamWriter(other.factory);
 await viewContainer.write(()=>viewWriter.write('view',new Uint8Array([1,2])));await assert.rejects(viewContainer.freezeAndExport(),/data-unsupported/);viewWriter.close();viewContainer.close();
});
