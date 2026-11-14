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
    return { ...api, ...await load('public/scripts/stsync-core-event-profile.js'), loaded, bootstrap, owned: await load('public/lib/st-sync-event-ownership.js'), app: await load('public/script.js') };
}
globalThis.localStorage = { getItem: () => null };

test('startup topology seals before API/chat context exists; operation freeze validates later context',async t=>{
 const f=await fixture(t);f.app.changeApi();const receipt=await f.sealCoreGenerationStartupProfile();assert.equal(receipt.productionEligible,false);
 assert.throws(()=>f.freezeCoreGenerationContext(),/unsupported-context/);
});
test('startup seal permits pre-operation chat transition then freezes actual current context',async t=>{
 const f=await fixture(t);await f.sealCoreGenerationStartupProfile();f.app.changeChat();await f.eventSource.emit('chat_id_changed');
 f.freezeCoreGenerationContext();await f.eventSource.emit('message_sent');await f.drainCoreGenerationEvents();
});
test('startup topology ready is not generation admission',async t=>{
 const f=await fixture(t);await f.sealCoreGenerationStartupProfile();await assert.rejects(f.eventSource.emit('generation_started'),/admission-closed/);
 assert.throws(()=>f.freezeCoreGenerationContext(),/admission-closed/);
});
test('startup seal still rejects callback identity mismatch',async t=>{
 const f=await fixture(t,{mismatch:'reasoning.messageReceived'});await assert.rejects(f.sealCoreGenerationStartupProfile(),/roster-mismatch/);
});
test('operation context freezes only once',async t=>{
 const f=await fixture(t);await f.sealCoreGenerationStartupProfile();f.freezeCoreGenerationContext();assert.throws(()=>f.freezeCoreGenerationContext(),/freeze-once/);
});

test('capture binds the selected idle chat without a generated reply',async t=>{
 const f=await fixture(t);await f.sealCoreGenerationStartupProfile();f.app.changeChat();
 f.freezeCoreCaptureContext();f.requireCoreProfileReady(f.eventSource,['message_edited']);
 await f.drainCoreGenerationEvents();f.assertCoreGenerationEventsHeld();
});
test('capture rechecks an existing generation context without rebinding',async t=>{
 const f=await fixture(t);await f.sealCoreGenerationStartupProfile();f.freezeCoreGenerationContext();
 f.freezeCoreCaptureContext();f.app.changeChat();assert.throws(()=>f.freezeCoreCaptureContext(),/context-changed/);
});
test('capture refuses unsupported selected API before context admission',async t=>{
 const f=await fixture(t);await f.sealCoreGenerationStartupProfile();f.app.changeApi();
 assert.throws(()=>f.freezeCoreCaptureContext(),/unsupported-context/);
});
test('capture cannot reopen a drained context',async t=>{
 const f=await fixture(t);await f.sealCoreGenerationStartupProfile();f.freezeCoreCaptureContext();
 await f.drainCoreGenerationEvents();assert.throws(()=>f.freezeCoreCaptureContext(),/capture-admission-closed/);
});
