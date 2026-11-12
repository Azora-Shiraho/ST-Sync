import test from 'node:test';
import assert from 'node:assert/strict';
import {fork} from 'node:child_process';
import {once} from 'node:events';
import {randomBytes} from 'node:crypto';
import {fileURLToPath} from 'node:url';

// The transport is a real child-process IPC pipe, not EventEmitter.send.
// Application drain remains explicitly synthetic; no VSS/source proof is issued.
test('real parent/child IPC correlates observations and closes on replay',{timeout:5000},async t=>{
 const child=fork(fileURLToPath(new URL('./helpers/private-observation-child.mjs',import.meta.url)),[],{stdio:['ignore','ignore','pipe','ipc'],env:process.env});
 t.after(()=>{if(child.connected)child.disconnect();if(child.exitCode===null)child.kill();});
 let tail='',queue=[],waiter;
 child.stderr.on('data',b=>{tail=(tail+b).slice(-4096);});
 child.on('message',m=>{if(waiter){const resolve=waiter;waiter=undefined;resolve(m);}else queue.push(m);});
 const next=()=>queue.length?Promise.resolve(queue.shift()):new Promise(resolve=>{waiter=resolve;});
 const ready=await next();assert.equal(ready.kind,'private-page-ready',tail);
 child.send({kind:'begin-scoped',page:ready.page,job:'ipc-job',timeoutMs:3000});
 assert.equal((await next()).kind,'private-command-started');
 assert.equal((await next()).kind,'private-command-claimed');
 const challenge=randomBytes(32).toString('base64url');
 const request={kind:'observe-scoped-v1',job:'ipc-job',sequence:1,challenge};
 child.send(request);const observation=await next();
 assert.equal(observation.kind,'private-command-observation-v1');
 assert.equal(observation.challenge,challenge);assert.equal(observation.sequence,1);
 assert.equal(observation.current,true);assert.equal(observation.exportReady,false);
 assert.equal(observation.productionEligible,false);
 child.send(request);assert.equal((await next()).kind,'private-command-rejected');
 const exited=once(child,'exit');child.disconnect();const [code]=await exited;assert.equal(code,0);
});
