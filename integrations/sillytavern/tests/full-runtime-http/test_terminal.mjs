// Deterministic tests of the same terminal transition used after the real stop.
// Importing the harness never prepares a fixture or starts any process.
import assert from 'node:assert/strict';
import test from 'node:test';
import {finishAfterCleanup,markSuccess} from './run_http_checks.mjs';

test('success follows cleanup and verification',async()=>{
 const report={success:false},order=[];
 await finishAfterCleanup({report,isCancelled:()=>false,cleanup:async()=>{order.push('stop');},verify:()=>{order.push('verify');}});
 assert.deepEqual(order,['stop','verify']);assert.equal(report.success,true);
});

test('cancellation inside the final stop await cannot become success',async()=>{
 let cancelled=false,releaseStop;let verified=false;
 const report={success:false};
 const stopped=new Promise(resolve=>{releaseStop=resolve;});
 const completed=finishAfterCleanup({report,isCancelled:()=>cancelled,cleanup:()=>stopped,verify:()=>{verified=true;}});
 cancelled=true;releaseStop();
 await assert.rejects(completed,/cancelled during final cleanup/);
 assert.equal(verified,false);assert.equal(report.success,false);
});

test('cancellation at verification also cannot become success',async()=>{
 let cancelled=false;const report={success:false};
 await assert.rejects(finishAfterCleanup({report,isCancelled:()=>cancelled,cleanup:async()=>{},verify:()=>{cancelled=true;}}),/cancelled before success/);
 assert.equal(report.success,false);
});

test('failed HTTP stage still cleans up and cannot verify or succeed',async()=>{
 const report={success:false};let cleaned=false,verified=false;const failure=new Error('fixture HTTP failure');
 await assert.rejects(finishAfterCleanup({report,isCancelled:()=>false,cleanup:async()=>{cleaned=true;},verify:()=>{verified=true;},priorError:failure}),error=>error===failure);
 assert.equal(cleaned,true);assert.equal(verified,false);assert.equal(report.success,false);
});

test('cleanup failure remains unsuccessful',async()=>{
 const report={success:false};
 await assert.rejects(finishAfterCleanup({report,isCancelled:()=>false,cleanup:async()=>{throw Error('uncertain cleanup');},verify:()=>{}}),/uncertain cleanup/);
 assert.equal(report.success,false);
});

test('outer overall success has a separate cancellation checkpoint',()=>{
 const report={success:false};
 assert.throws(()=>markSuccess(report,()=>true),/cancelled before success/);
 assert.equal(report.success,false);
});
