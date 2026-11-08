import test from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import fs from 'node:fs/promises';
import { pathToFileURL } from 'node:url';
if (!process.env.STSYNC_PATCHED_TREE) throw new Error('Missing actual patched tree');
const root = new URL('public/scripts/', pathToFileURL(process.env.STSYNC_PATCHED_TREE + '/'));
async function fixture(active = true) {
    const context = vm.createContext({setTimeout, clearTimeout, structuredClone, console});
    const loaded = new Map();
    async function load(name) {
        if (loaded.has(name)) return loaded.get(name);
        const source = name === './stsync-offline-startup.js' ? 'export function assertOfflineGenerationStartupScope() {}'
            : await fs.readFile(new URL(name, root), 'utf8');
        const module = new vm.SourceTextModule(source, {context}); loaded.set(name, module);
        await module.link(load); return module;
    }
    const bootstrap = await load('./stsync-core-event-bootstrap.js'); await bootstrap.evaluate();
    if (active) bootstrap.namespace.selectOfflineGenerationStartup();
    const module = await load('./stsync-browser-storage.js'); await module.evaluate();
    const gen = loaded.get('./stsync-generation-ownership.js').namespace;
    const edit = loaded.get('./sync-edit-completion.js').namespace.editCompletionGate;
    let current = 'chat';
    const calls = [];
    const store = {async setItem(key, value) {calls.push([key,value]); return value;}, async removeItem(){}, async clear(){}};
    const writer = module.namespace.createCacheWriter(store, () => current);
    return {writer, store, calls, gen, edit, context, createWriter: module.namespace.createCacheWriter, change(){current='other';}};
}
const deferred = () => {let resolve, reject; const promise = new Promise((a,b)=>{resolve=a;reject=b;}); return {promise,resolve,reject};};
test('real writer snapshots and authentic receipt, rejects clone and late writes', async()=>{
    const {writer,calls}=await fixture(); const value={n:1}; await writer.setItem('x',value);
    assert.notEqual(calls[0][1],value); writer.lifecycle.stop(); const receipt=await writer.lifecycle.drain();
    writer.lifecycle.assertCompleted(receipt); assert.throws(()=>writer.lifecycle.assertCompleted({...receipt}));
    await assert.rejects(writer.setItem('x',value));
});
test('accepted ordinary driver write settles after stop, drain waits', async()=>{
    const {writer,store}=await fixture(); const d=deferred(); store.setItem=()=>d.promise;
    const write=writer.setItem('x',{n:1});writer.lifecycle.stop();let done=false;
    const drain=writer.lifecycle.drain().then(()=>done=true);await Promise.resolve();assert.equal(done,false);
    d.resolve({n:1});await write;await drain;
});
for (const reason of [false, null, undefined, 0]) test(`falsy rejection ${reason} permanently fails`,async()=>{
    const {writer,store}=await fixture();store.setItem=()=>Promise.reject(reason);
    await assert.rejects(writer.setItem('x',{}),e=>e===reason); await assert.rejects(writer.lifecycle.drain(),e=>e===reason);
});
test('falsy success response is not an object-cache commit',async()=>{
    const {writer,store}=await fixture();store.setItem=async()=>false;await assert.rejects(writer.setItem('x',{}));
});
test('real generation owner permits final write after stop, stale/forged owner rejects',async()=>{
    const {writer,gen}=await fixture();let stale;
    await gen.runSupportedNormalGeneration(async owner=>{stale=owner;writer.lifecycle.stop();await writer.setItem('x',{}, {generationOwner:owner});});
    await assert.rejects(writer.setItem('x',{}, {generationOwner:stale}));await assert.rejects(writer.setItem('x',{}, {generationOwner:{}}));
});
test('real edit owner revocation during driver await fails late completion',async()=>{
    const {writer,store,edit}=await fixture();const d=deferred();store.setItem=()=>d.promise;
    const candidate=edit.create(owner=>writer.setItem('x',{}, {editOwner:owner}));candidate.freeze();writer.lifecycle.stop();
    const completion=candidate.complete();await Promise.resolve();candidate.cancel('cancelled');d.resolve({});await assert.rejects(completion);
    await assert.rejects(writer.lifecycle.drain());
});
for (const change of ['context','value']) test(`rejects changed ${change}`,async()=>{
    const f=await fixture(); const d=deferred(); f.store.setItem=()=>d.promise; const value={n:1}; const pending=f.writer.setItem('x',value);
    await Promise.resolve();if(change==='context')f.change();else value.n=2;d.resolve({n:1});await assert.rejects(pending);
});
test('timeout latches even after late success',async()=>{
    const {writer,store}=await fixture();const d=deferred();store.setItem=()=>d.promise;const pending=writer.setItem('x',{});
    writer.lifecycle.stop();await assert.rejects(writer.lifecycle.drain({timeoutMs:5}));d.resolve({});await assert.rejects(pending);await assert.rejects(writer.lifecycle.drain());
});
test('genuine token cache save implementation uses owned driver and propagates failure',async()=>{
    const f=await fixture();const source=await fs.readFile(new URL('tokenizers.js',root),'utf8');
    const block=source.slice(source.indexOf('const objectStore ='),source.indexOf('/**\n * @typedef {object} Tokenizer'));
    Object.assign(f.context,{localforage:{createInstance:()=>f.store}, getCurrentChatId:()=> 'chat', createCacheWriter:()=>f.writer, toastr:{success(){}}});
    vm.runInContext(block.replaceAll('export ',''),f.context);
    await vm.runInContext('saveTokenCache({strict:true})',f.context);assert.equal(f.calls[0][0],'tokenCache');
    f.store.setItem=async()=>false;await assert.rejects(vm.runInContext('saveTokenCache({strict:true})',f.context));
});
test('genuine itemized save implementation rejects context mismatch before driver',async()=>{
    const f=await fixture();const source=await fs.readFile(new URL('itemized-prompts.js',root),'utf8');
    const block=source.slice(source.indexOf('const promptStorage ='),source.indexOf('/**\n * Replaces the itemized'));
    Object.assign(f.context,{localforage:{createInstance:()=>f.store},getCurrentChatId:()=> 'chat',createCacheWriter:()=>f.writer,
        isCoreProfileEmitter:()=>false,isAudited:()=>false,eventSource:{emitStrict:async()=>{},emit:async()=>{}},event_types:{ITEMIZED_PROMPTS_SAVED:'saved'}});
    vm.runInContext(block.replaceAll('export ',''),f.context);
    await assert.rejects(vm.runInContext("saveItemizedPrompts('other',{strict:true})",f.context));assert.equal(f.calls.length,0);
    await vm.runInContext("saveItemizedPrompts('chat',{strict:true})",f.context);assert.equal(f.calls.length,1);
});

test('ordinary mode preserves driver behavior and rejects lifecycle activation',async()=>{
    const {writer,store}=await fixture(false);store.setItem=async()=>false;
    assert.equal(await writer.setItem('x',{}),false);assert.equal(writer.lifecycle.closed,false);
    assert.throws(()=>writer.lifecycle.stop());await assert.rejects(writer.lifecycle.drain());
});
test('synchronous driver reentrant drain fails closed with admitted task visible',async()=>{
    const {writer,store}=await fixture();let nested;
    store.setItem=(key,value)=>{writer.lifecycle.stop();nested=writer.lifecycle.drain();nested.catch(()=>{});return value;};
    await assert.rejects(writer.setItem('x',{}));await assert.rejects(nested);await assert.rejects(writer.lifecycle.drain());
});


for (const kind of ['cycle', 'clone', 'getter', 'context', 'current-value']) test(`pre-driver ${kind} failure remains latched after swallowed save`, async()=>{
    const f = await fixture();
    const original = new Error(kind);
    let value = {}, context = () => 'chat', currentValue;
    if (kind === 'cycle') value.self = value;
    if (kind === 'clone') value.callback = () => {};
    if (kind === 'getter') Object.defineProperty(value, 'broken', {enumerable: true, get() {throw original;}});
    if (kind === 'context') context = () => {throw original;};
    if (kind === 'current-value') currentValue = () => {throw original;};
    const writer = f.createWriter(f.store, context, currentValue);
    let observed, rejected = false;
    // Model an upstream nonstrict save that catches and absorbs its rejection.
    await writer.setItem('x', value).catch(error => {observed = error; rejected = true;});
    assert.equal(rejected, true);
    if (['getter','context','current-value'].includes(kind)) assert.equal(observed, original);
    assert.equal(f.calls.length, 0);
    writer.lifecycle.stop();
    await assert.rejects(writer.lifecycle.drain(), error => error === observed);
    assert.throws(() => writer.lifecycle.assertCompleted({}), error => error === observed);
});
for (const reason of [false, null, undefined, 0]) test(`preparation preserves falsy context failure ${reason}`,async()=>{
    const f = await fixture();
    const writer = f.createWriter(f.store, () => {throw reason;});
    await assert.rejects(writer.setItem('x',{}), error => error === reason);
    writer.lifecycle.stop();await assert.rejects(writer.lifecycle.drain(), error => error === reason);
    assert.equal(f.calls.length,0);
});
test('snapshot getter reentrant drain fails before driver',async()=>{
    const f=await fixture();let nested;
    const value={get entry(){f.writer.lifecycle.stop();nested=f.writer.lifecycle.drain();nested.catch(()=>{});return 1;}};
    await assert.rejects(f.writer.setItem('x',value));await assert.rejects(nested);
    await assert.rejects(f.writer.lifecycle.drain());assert.equal(f.calls.length,0);
});
test('ordinary passthrough does not snapshot a cyclic value',async()=>{
    const f=await fixture(false);const value={};value.self=value;
    assert.equal(await f.writer.setItem('x',value),value);assert.equal(f.calls.length,1);
});
