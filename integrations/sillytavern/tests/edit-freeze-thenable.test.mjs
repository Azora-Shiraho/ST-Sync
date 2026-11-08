import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import vm from 'node:vm';
test('invalid asynchronous preparation observes rejection and remains fail-closed',async()=>{
 const source=await fs.readFile(process.env.STSYNC_PATCHED_TREE+'/public/scripts/sync-edit-completion.js','utf8');
 const c=vm.createContext({});vm.runInContext(source.replace('export const','const')+'\nglobalThis.gate=editCompletionGate;',c);
 const candidate=c.gate.create(()=>42,()=>Promise.reject(Error('async-prepare')));
 assert.throws(()=>candidate.freeze({}),/must-be-synchronous/);await new Promise(r=>setImmediate(r));
 await assert.rejects(candidate.complete(),/must-be-synchronous/);assert.throws(()=>c.gate.enter(),/frozen/);
});
