import test from 'node:test';
import assert from 'node:assert/strict';
import { EventEmitter } from 'node:events';
import { pathToFileURL } from 'node:url';
import path from 'node:path';
const load = name => import(pathToFileURL(path.join(process.env.STSYNC_PATCHED_TREE,'src/stsync',name)));
const { selectPrivateParentChannel } = await load('private-parent-channel.mjs');
const { createPrivateLineChannel, isOwnedWindowsPrivateChannel } = await load('windows-private-channel.mjs');
const { createPinnedPrivateCommandHost } = await load('pinned-scoped-command.mjs');
const env={STSYNC_OFFLINE_PRIVATE_PARENT:'1',STSYNC_OFFLINE_SCOPED_COMMAND:'1',STSYNC_OFFLINE_SCOPED_DRAIN:'1'};
test('default ignores stale pipe variable without enabling a private host',async()=>{
 assert.equal(await selectPrivateParentChannel({env:{STSYNC_PRIVATE_WINDOWS_PIPE:'bad'}}),null);
});
test('inherited Android channel identity is unchanged',async()=>{
 const runtime={env,connected:true,channel:{},send(){}};
 assert.equal(await selectPrivateParentChannel(runtime),runtime);
});
test('missing command/drain or competing public control is rejected',async()=>{
 for(const e of [{...env,STSYNC_OFFLINE_SCOPED_COMMAND:'0'},{...env,STSYNC_OFFLINE_SCOPED_DRAIN:'0'},{...env,STSYNC_OFFLINE_CONTROL_TRANSPORT:'1'}])
  await assert.rejects(selectPrivateParentChannel({env:e,connected:true,channel:{},send(){}}),/isolated-command/);
});
test('pipe selection never falls back to inherited IPC',async()=>{
 await assert.rejects(selectPrivateParentChannel({env:{...env,STSYNC_PRIVATE_WINDOWS_PIPE:'bad'},connected:true,channel:{},send(){}}),/ambiguous/);
 await assert.rejects(selectPrivateParentChannel({env}),/ipc-required/);
});
test('transport label alone is not an owned pipe',()=>{
 const fake={connected:true,transport:'owned-windows-pipe-v1',send(){},on(){}};
 assert.equal(isOwnedWindowsPrivateChannel(fake),false);
 assert.throws(()=>createPinnedPrivateCommandHost({channel:fake}),/ipc-required/);
});
test('actual adapter feeds host and disconnect closes admission and revokes active round',async()=>{
 const socket=new EventEmitter(),sent=[];let closed=0,stops=0,cancelled=0;
 Object.assign(socket,{writableLength:0,pause(){},resume(){},destroy(){},write(data,done){sent.push(JSON.parse(data));done?.();return true;}});
 const channel=createPrivateLineChannel(socket);
 const before={channel:process.channel,send:process.send};
 const host=createPinnedPrivateCommandHost({channel,randomToken:()=> 'H'.repeat(43),
  pageFence:{controlDocument(){return {document:'D'.repeat(43),user:'alice',session:'s',bootId:'b'};},closeAdmission(){closed++;}},
  command:{begin(){return {result:new Promise(()=>{}),accepts(){return false;},cancel(){cancelled++;}};}},
  server:{async stopAndDrain(){stops++;}}});
 channel.start();
 host.register({user:{profile:{handle:'alice'}},session:{stsyncDocumentSession:'s'}},'<meta name="stsync-page-ticket" content="'+'D'.repeat(43)+'">');
 socket.emit('data',Buffer.from(JSON.stringify({kind:'begin-scoped',page:'H'.repeat(43),job:'pipe',timeoutMs:1000})+'\n'));
 assert.equal(sent.at(-1).kind,'private-command-started');
 socket.emit('end');await new Promise(r=>setImmediate(r));
 assert.equal(cancelled,1);assert.equal(closed,1);assert.equal(stops,1);
 assert.equal(process.channel,before.channel);assert.equal(process.send,before.send);
 assert.equal(channel.connected,false);
});
