// Unit fixtures import the real shared events module. Module bodies below are deliberate test doubles,
// not source certification or real callback integration evidence.
import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, cp, writeFile, mkdir, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
const candidate = process.env.STSYNC_PATCHED_TREE;
if (!candidate) throw new Error('Missing patched fixture');
const source = pathToFileURL(candidate.replace(/\/$/, '') + '/');
const modules = [
    ['macros.js', [['macros.lastGenerationType', 'generation_started']]],
    ['macros/definitions/state-macros.js', [['stateMacros.lastGenerationType', 'generation_started']]],
    ['PromptManager.js', [['promptManager.messageReceived', 'message_received'], ['promptManager.messageEdited', 'message_edited']]],
    ['reasoning.js', [['reasoning.messageReceived', 'message_received'], ['reasoning.messageUpdated', 'message_updated'], ['reasoning.generationEnded', 'generation_ended'], ['reasoning.generationStopped', 'generation_stopped']]],
    ['logprobs.js', [['logprobs.characterMessageRendered', 'character_message_rendered'], ['logprobs.messageEdited', 'message_edited']]],
];
async function fixture(t, { selected = true, omit, mismatch, reverse = false } = {}) {
    const dir = await mkdtemp(join(tmpdir(), 'stsync-shared-events-'));
    t.after(() => rm(dir, { recursive: true, force: true }));
    await cp(source, dir, { recursive: true });
    await writeFile(join(dir, 'package.json'), '{"type":"module"}');
    const load = p => import(pathToFileURL(join(dir, p)).href);
    await writeFile(join(dir, 'public/script.js'), `export let main_api='textgenerationwebui',settingsReady=true,this_chid=0,streamingProcessor=null; export const chat=[], chat_metadata={}; let id='chat-a'; export const getCurrentChatId=()=>id; export function changeApi(){main_api='openai'} export function changeChat(){id='chat-b'}`);
    await writeFile(join(dir, 'public/scripts/group-chats.js'), `export let selected_group=null;`);
    await writeFile(join(dir, 'public/scripts/power-user.js'), `export const power_user={experimental_macro_engine:false};`);
    for (const [path, entries] of modules) {
        await mkdir(join(dir, 'public/scripts', path, '..'), { recursive: true });
        const relative = path.includes('/') ? '../../events.js' : './events.js';
        await writeFile(join(dir, 'public/scripts', path), `import {registerCoreGenerationListener} from '${relative}';
            export const calls=[]; export const actions={}; const bindings={};
            ${entries.map(([slot, event]) => `{
                const callback=async(scope,...args)=>{scope.assert();calls.push('${slot}');if(actions['${slot}'])return actions['${slot}'](scope,...args);};
                bindings['${slot}']=callback;
                ${omit === slot ? '' : `registerCoreGenerationListener('${slot}','${event}',(...args)=>calls.push('legacy:${slot}'),${mismatch === slot ? '()=>{}' : 'callback'});`}
            }`).join('\n')}
            export const getStsyncCoreGenerationBindings=()=>Object.freeze({...bindings});
            ${path === 'macros.js' ? 'const macroProfile=Object.freeze({initialized:true,experimental:false}); export const getStsyncMacroEngineProfile=()=>macroProfile;' : ''}`);
    }
    const bootstrap = await load('public/scripts/stsync-core-event-bootstrap.js');
    if (selected) bootstrap.selectOfflineCoreEventProfile();
    const api = await load('public/scripts/events.js');
    const loaded = {};
    const list = reverse ? [...modules].reverse() : modules;
    for (const [path] of list) loaded[path] = await load('public/scripts/' + path);
    return { ...api, loaded, bootstrap, owned: await load('public/lib/st-sync-event-ownership.js'), app: await load('public/script.js') };
}
globalThis.localStorage = { getItem: () => null };
test('default shared source keeps legacy listeners and does not allow late upgrade', async t => {
    const f = await fixture(t, { selected: false });
    let custom = 0; f.eventSource.on('other', () => custom++);
    await f.eventSource.emit('other'); await f.eventSource.emit(f.event_types.GENERATION_STARTED);
    assert.equal(custom, 1); assert.deepEqual(f.loaded['macros.js'].calls, ['legacy:macros.lastGenerationType']);
    assert.throws(() => f.bootstrap.selectOfflineCoreEventProfile(), /fresh-page/);
    await assert.rejects(f.sealCoreGenerationProfile(), /not-selected/);
});
test('fixed exact module roster seals with explicit zero-listener events', async t => {
    const f = await fixture(t); const result = await f.sealCoreGenerationProfile();
    assert.equal(result.roster.length, 19); assert.equal(result.roster.find(r => r.event === 'message_sent').slots.length, 0);
    assert.equal(result.productionEligible, false);
    await f.eventSource.emit('message_sent'); await f.eventSource.emit('message_received', 1);
    assert.deepEqual(f.loaded['reasoning.js'].calls, ['reasoning.messageReceived']);
    assert.deepEqual(f.loaded['PromptManager.js'].calls, ['promptManager.messageReceived']);
    const receipt = await f.drainCoreGenerationEvents(); assert.equal(receipt.fullStateComplete, false);
    await assert.rejects(f.eventSource.emit('message_received'), /admission-closed/);
});
for (const operation of ['on', 'once', 'makeFirst', 'makeLast', 'removeListener', 'onOwned']) {
    test(`${operation} on selected event poisons even when caught`, async t => {
        const f = await fixture(t); await f.sealCoreGenerationProfile();
        assert.throws(() => f.eventSource[operation]('message_received', () => {}), /unclassified/);
        await assert.rejects(f.drainCoreGenerationEvents(), /unclassified/);
    });
}
for (const mutation of [e=>e.events.message_received.push(()=>{}), e=>e.events.message_received.sort(),e=>{e.events.message_received[0]=()=>{}},e=>{e.events.message_received=[]},e=>{e.events={}},e=>{delete e.events.message_received}]) {
    test('direct selected registry mutation is sticky', async t => {
        const f=await fixture(t); assert.throws(()=>mutation(f.eventSource), /core-profile/);
        await assert.rejects(f.sealCoreGenerationProfile(), /core-profile/);
    });
}
test('unrelated registration remains legacy but cannot bypass selected profile', async t => {
    const f=await fixture(t); let calls=0; f.eventSource.once('unrelated', ()=>calls++);
    await f.sealCoreGenerationProfile(); await f.eventSource.emit('unrelated'); await f.eventSource.emit('unrelated');
    assert.equal(calls,1); await f.drainCoreGenerationEvents();
});
for (const options of [{omit:'reasoning.messageReceived'}, {mismatch:'reasoning.messageReceived'}, {reverse:true}]) {
    test('missing, impersonated or reordered module identity rejects seal', async t => {
        const f=await fixture(t,options); await assert.rejects(f.sealCoreGenerationProfile(), /roster-mismatch/);
        await assert.rejects(f.drainCoreGenerationEvents(), /roster-mismatch/);
    });
}
test('fire-and-forget ended descendants are drained', async t => {
    const f=await fixture(t); let finished=false;
    f.loaded['reasoning.js'].actions['reasoning.generationEnded']=scope=>{scope.spawn(async child=>{await new Promise(r=>setTimeout(r,15));child.assert();finished=true});};
    await f.sealCoreGenerationProfile(); f.eventSource.emitAndWait('generation_ended');
    await f.drainCoreGenerationEvents(); assert.equal(finished,true);
});
test('descendant rejection including undefined remains latched', async t => {
    const f=await fixture(t);
    f.loaded['reasoning.js'].actions['reasoning.generationEnded']=scope=>{scope.spawn(()=>Promise.reject(undefined));};
    await f.sealCoreGenerationProfile(); f.eventSource.emit('generation_ended');
    let rejected=false; try {await f.drainCoreGenerationEvents()} catch(e){rejected=true;assert.equal(e,undefined)}
    assert.equal(rejected,true);
});
test('API change during delayed child rejects before mutation', async t => {
    const f=await fixture(t); let mutation=false;
    f.loaded['reasoning.js'].actions['reasoning.generationEnded']=scope=>scope.spawn(async child=>{await new Promise(r=>setTimeout(r,10));child.assertContext();mutation=true;});
    await f.sealCoreGenerationProfile(); f.eventSource.emitAndWait('generation_ended');
    await new Promise(r=>setTimeout(r,1)); f.app.changeApi();
    await assert.rejects(f.drainCoreGenerationEvents(), /unsupported-context/); assert.equal(mutation,false);
});
test('stale retained scope cannot create later work or reset profile', async t => {
    const f=await fixture(t); let stale;
    f.loaded['reasoning.js'].actions['reasoning.generationEnded']=scope=>{stale=scope};
    await f.sealCoreGenerationProfile(); await f.eventSource.emit('generation_ended');
    assert.throws(()=>stale.spawn(()=>{}), /expired-scope/);
    await assert.rejects(f.sealCoreGenerationProfile(), /expired-scope/);
    assert.throws(()=>f.bootstrap.selectOfflineCoreEventProfile(),/fresh-page/);
});
test('selected emission before seal permanently rejects', async t => {
    const f=await fixture(t); await assert.rejects(f.eventSource.emit('generation_ended'),/admission-closed/);
    await assert.rejects(f.sealCoreGenerationProfile(),/admission-closed/);
});
test('seal is single use', async t => {
    const f=await fixture(t); await f.sealCoreGenerationProfile(); await assert.rejects(f.sealCoreGenerationProfile(), /seal-once/);
    await assert.rejects(f.drainCoreGenerationEvents(), /seal-once/);
});
test('timeout stays failed after late task completion', async t => {
    const f=await fixture(t);
    f.loaded['reasoning.js'].actions['reasoning.generationEnded']=scope=>scope.spawn(async()=>{await new Promise(r=>setTimeout(r,30))});
    await f.sealCoreGenerationProfile();f.eventSource.emitAndWait('generation_ended');
    await assert.rejects(f.drainCoreGenerationEvents({timeoutMs:3}),/timeout/);
    await new Promise(r=>setTimeout(r,35));await assert.rejects(f.sealCoreGenerationProfile(),/timeout/);
});
test('context transition notification poisons even if current identity appears unchanged', async t => {
    const f=await fixture(t); await f.sealCoreGenerationProfile();
    await assert.rejects(f.eventSource.emit('main_api_changed'), /context-transition/);
    await assert.rejects(f.drainCoreGenerationEvents(), /context-transition/);
});
test('unselected descendant event rejects and poisons', async t => {
    const f=await fixture(t);
    f.loaded['reasoning.js'].actions['reasoning.generationEnded']=scope=>scope.emit('message_deleted',1);
    await f.sealCoreGenerationProfile();f.eventSource.emitAndWait('generation_ended');
    await assert.rejects(f.drainCoreGenerationEvents(),/unselected-descendant/);
});
test('duplicate registration is sticky', async t => {
    const f=await fixture(t);
    assert.throws(()=>f.registerCoreGenerationListener('reasoning.messageReceived','message_received',()=>{},()=>{}),/duplicate-slot/);
    await assert.rejects(f.sealCoreGenerationProfile(),/duplicate-slot/);
});
test('legacy selected registration before seal is sticky', async t => {
    const f=await fixture(t);
    assert.throws(()=>f.eventSource.once('itemized_prompts_saved',()=>{}),/unclassified/);
    await assert.rejects(f.sealCoreGenerationProfile(),/unclassified/);
});
test('reentrant drain from listener poisons profile', async t => {
    const f=await fixture(t);
    f.loaded['reasoning.js'].actions['reasoning.generationEnded']=()=>f.drainCoreGenerationEvents();
    await f.sealCoreGenerationProfile();
    await assert.rejects(f.eventSource.emit('generation_ended'),/reentrant/);
    await assert.rejects(f.drainCoreGenerationEvents(),/reentrant/);
});
test('stage5 readiness and owned emission explicitly delegate selected events only', async t => {
    const f=await fixture(t); await f.sealCoreGenerationProfile();
    const rows=f.owned.requireOwnedReady(f.eventSource,['generation_ended','itemized_prompts_saved']);
    assert.equal(rows.length,2);assert.equal(rows[1].listeners.length,0);
    assert.equal(f.owned.isAudited(f.eventSource),false);
    await f.owned.emitOwned(f.eventSource,'generation_ended',[]);
    assert.deepEqual(f.loaded['reasoning.js'].calls,['reasoning.generationEnded']);
    await f.drainCoreGenerationEvents();
});
test('stage5 interop cannot declare the whole shared emitter audited', async t => {
    const f=await fixture(t); await f.sealCoreGenerationProfile();
    assert.throws(()=>f.owned.requireOwnedReady(f.eventSource),/explicit-selected/);
    await assert.rejects(f.drainCoreGenerationEvents(),/explicit-selected/);
});
test('stage5 interop cannot emit unsupported event through owned helper', async t => {
    const f=await fixture(t); await f.sealCoreGenerationProfile();
    assert.throws(()=>f.owned.emitOwned(f.eventSource,'message_deleted',[]),/unselected-descendant/);
    await assert.rejects(f.drainCoreGenerationEvents(),/unselected-descendant/);
});
test('actual ignored async emit failure is observed and prevents successful drain', async t => {
    const f=await fixture(t);
    f.loaded['reasoning.js'].actions['reasoning.generationEnded']=async()=>{throw new Error('ended-failure')};
    await f.sealCoreGenerationProfile(); f.eventSource.emit('generation_ended');
    await new Promise(r=>setTimeout(r,5));
    await assert.rejects(f.drainCoreGenerationEvents(),/ended-failure/);
});
