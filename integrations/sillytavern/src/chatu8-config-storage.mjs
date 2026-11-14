// SPDX-License-Identifier: Apache-2.0
// Independent fixed-extension storage adapter. Not a capture/publication capability.
export const CHATU8_CONFIG_PROFILE=Object.freeze({extension:'st-chatu8',version:'3.1.5',sourceSha256:'b3735016ba71d217385ec75bb2c7c50d346fc6d1c5b493ba358a7d00c72fc5fc',database:'chatu8_config_images',databaseVersion:2,store:'config_images'});
const ownKeys=(value,keys)=>value&&Object.getPrototypeOf(value)===Object.prototype&&Object.keys(value).every(key=>keys.includes(key));
const recordKeys=['id','data','date','kind','mimeType','fileName','size'];
const views={Int8Array,Uint8Array,Uint8ClampedArray,Int16Array,Uint16Array,Int32Array,Uint32Array,Float32Array,Float64Array,BigInt64Array,BigUint64Array,DataView};
const exact=(a,b)=>JSON.stringify(a)===JSON.stringify(b);
const done=tx=>{const completion=new Promise((resolve,reject)=>{tx.oncomplete=resolve;tx.onabort=()=>reject(Error('chatu8-transaction-aborted'));tx.onerror=()=>{};});completion.catch(()=>{});return completion;};
const request=req=>new Promise((resolve,reject)=>{req.onsuccess=()=>resolve(req.result);req.onerror=()=>reject(Error('chatu8-request-failed'));});
async function encode(record){
 if(!ownKeys(record,recordKeys)||typeof record.id!=='string'||!record.id||!Number.isSafeInteger(record.date)||record.date<0)throw Error('chatu8-record-schema');
 for(const key of ['kind','mimeType','fileName'])if(record[key]!==undefined&&typeof record[key]!=='string')throw Error('chatu8-record-schema');
 if(record.size!==undefined&&(!Number.isSafeInteger(record.size)||record.size<0))throw Error('chatu8-record-schema');
 let type,bytes,mime,view;
 if(record.data instanceof ArrayBuffer){type='ArrayBuffer';bytes=new Uint8Array(record.data);}
 else if(ArrayBuffer.isView(record.data)){type=record.data.constructor.name;if(!Object.hasOwn(views,type))throw Error('chatu8-record-view');bytes=new Uint8Array(record.data.buffer);view={offset:record.data.byteOffset,length:record.data instanceof DataView?record.data.byteLength:record.data.length};}
 else if(record.data instanceof Blob){type='Blob';mime=record.data.type;bytes=new Uint8Array(await record.data.arrayBuffer());}
 else if(typeof record.data==='string'){type='string';bytes=new TextEncoder().encode(record.data);}
 else throw Error('chatu8-record-data-unsupported');
 const metadata={};for(const key of recordKeys)if(key!=='data'&&Object.hasOwn(record,key))metadata[key]=record[key];
 return {metadata,type,...(mime!==undefined?{mime}:{}),...(view?{view}:{}),bytes};
}
function decode(row){
 if(!row||!ownKeys(row,['metadata','type','mime','view','bytes'])||!(row.bytes instanceof Uint8Array))throw Error('chatu8-export-schema');
 let data;
 if(row.view){if(!Object.hasOwn(views,row.type)||!ownKeys(row.view,['offset','length'])||!Number.isSafeInteger(row.view.offset)||!Number.isSafeInteger(row.view.length)||row.view.offset<0||row.view.length<0||Object.hasOwn(row,'mime'))throw Error('chatu8-export-view');data=new views[row.type](row.bytes.slice().buffer,row.view.offset,row.view.length);}
 else if(row.type==='ArrayBuffer'&&!Object.hasOwn(row,'mime'))data=row.bytes.slice().buffer;
 else if(row.type==='Blob'&&typeof row.mime==='string')data=new Blob([row.bytes],{type:row.mime});
 else if(row.type==='string'&&!Object.hasOwn(row,'mime'))data=new TextDecoder('utf-8',{fatal:true}).decode(row.bytes);
 else throw Error('chatu8-export-type');
 return {...row.metadata,data};
}
function equalRows(a,b){return a.length===b.length&&a.every((row,i)=>exact(row.metadata,b[i].metadata)&&row.type===b[i].type&&row.mime===b[i].mime&&exact(row.view,b[i].view)&&row.bytes.length===b[i].bytes.length&&row.bytes.every((v,j)=>v===b[i].bytes[j]));}
export async function createFreshChatu8ConfigContainer({indexedDB,user,accountId,currentUser,sourceSha256,assertIsolatedContext,maxBytes=512*1024*1024,maxRecords=32000}){
 if(!indexedDB||typeof user!=='string'||!user||typeof accountId!=='string'||!accountId||typeof currentUser!=='function'||typeof assertIsolatedContext!=='function'||sourceSha256!==CHATU8_CONFIG_PROFILE.sourceSha256||!Number.isSafeInteger(maxBytes)||maxBytes<1||!Number.isSafeInteger(maxRecords)||maxRecords<1)throw Error('chatu8-container-binding');
 let state='opening',failure;const writers=new Set();
 const check=()=>{if(failure)throw failure;assertIsolatedContext();if(currentUser()!==user)throw Error('chatu8-account-changed');};
 const fail=error=>{failure=error;state='failed';return error;};
 check();
 // Opening an existing unowned database is rejected without clearing or migrating it.
 let created=false;
 const db=await new Promise((resolve,reject)=>{
  const req=indexedDB.open(CHATU8_CONFIG_PROFILE.database,CHATU8_CONFIG_PROFILE.databaseVersion);
  req.onupgradeneeded=event=>{if(event.oldVersion!==0){req.transaction.abort();return;}created=true;req.result.createObjectStore(CHATU8_CONFIG_PROFILE.store,{keyPath:'id'});};
  req.onerror=()=>reject(Error('chatu8-fresh-container-required'));req.onblocked=()=>reject(Error('chatu8-database-blocked'));
  req.onsuccess=()=>{if(!created){req.result.close();reject(Error('chatu8-unowned-database'));return;}resolve(req.result);};
 });
 db.onversionchange=()=>{fail(Error('chatu8-schema-changed'));db.close();};
 function schema(){check();if(db.version!==2||db.objectStoreNames.length!==1||db.objectStoreNames[0]!=='config_images')throw Error('chatu8-schema-changed');}
 async function read(){
  schema();const tx=db.transaction('config_images','readonly'),completion=done(tx),store=tx.objectStore('config_images');
  if(store.keyPath!=='id'||store.autoIncrement||store.indexNames.length){tx.abort();await completion.catch(()=>{});throw Error('chatu8-schema-changed');}
  const records=await request(store.getAll());await completion;check();
  if(records.length>maxRecords)throw Error('chatu8-record-budget');
  const rows=[];let bytes=0;
  for(const record of records){const row=await encode(record);check();bytes+=row.bytes.byteLength+new TextEncoder().encode(JSON.stringify(row.metadata)).length;if(bytes>maxBytes)throw Error('chatu8-byte-budget');rows.push(row);}
  return rows;
 }
 try{schema();}catch(error){db.close();throw error;}state='open';
 return Object.freeze({
  async write(operation){
   check();if(state!=='open'||typeof operation!=='function')throw Error('chatu8-writer-closed');
   const flight=Promise.resolve().then(()=>{check();return operation(db);});writers.add(flight);
   try{return await flight;}catch(error){throw fail(error);}finally{writers.delete(flight);}
  },
  async freezeAndExport(){
   check();if(state!=='open')throw Error('chatu8-freeze-once');state='closing';
   try{await Promise.all([...writers]);check();const rows=await read();check();state='frozen';return {schema:1,profile:{...CHATU8_CONFIG_PROFILE},user,accountId,rows};}catch(error){throw fail(error);}
  },
  async restore(snapshot){
   check();if(state!=='open'||writers.size)throw Error('chatu8-restore-not-idle');state='restoring';
   try{
    if(!ownKeys(snapshot,['schema','profile','user','accountId','rows'])||snapshot.schema!==1||snapshot.user!==user||snapshot.accountId!==accountId||!exact(snapshot.profile,CHATU8_CONFIG_PROFILE)||!Array.isArray(snapshot.rows)||snapshot.rows.length>maxRecords)throw Error('chatu8-restore-binding');
    const rows=[],records=[],ids=new Set();let bytes=0;
    for(const row of snapshot.rows){const record=decode(row),encoded=await encode(record);if(!equalRows([row],[encoded])||ids.has(record.id))throw Error('chatu8-restore-record');ids.add(record.id);bytes+=row.bytes.byteLength+new TextEncoder().encode(JSON.stringify(row.metadata)).length;if(bytes>maxBytes)throw Error('chatu8-byte-budget');rows.push(encoded);records.push(record);}
    check();const before=await read();if(before.length&&!equalRows(before,rows))throw Error('chatu8-target-conflict');
    if(!before.length&&records.length){check();const tx=db.transaction('config_images','readwrite'),completion=done(tx);for(const record of records)tx.objectStore('config_images').add(record);await completion;}
    check();if(!equalRows(await read(),rows))throw Error('chatu8-restore-readback');state='open';return Object.freeze({schema:1,user,records:rows.length,scope:'st-chatu8-config-images-only',productionEligible:false});
   }catch(error){throw fail(error);}
  },
  close(){state='closed';db.close();},get state(){return state;},
 });
}
