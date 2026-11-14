import test from 'node:test';
import assert from 'node:assert/strict';
import { setup } from './helpers/staged-edit-fixture.mjs';
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
test('freeze is synchronous and leaves scheduler open until deferred completion', async () => {
    const { c, message, log } = setup();
    assert.equal(c.candidate.freeze(c.div).frozen, true);
    assert.equal(message.mes, 'old'); assert.deepEqual(log, []);
    assert.throws(() => c.gate.enter(), /frozen/);
    // Accepted generation may append in the same chat before final edit.
    c.chat.push({mes:'accepted generation'});
    const saved = await c.scheduler.direct(null, () => null, async () => ({schema:1,status:'saved',scope:'server-save-only'}));
    assert.equal(saved.status,'saved');
    const receipt = await c.candidate.complete(); c.candidate.assertCompleted(receipt);
    assert.throws(() => c.candidate.assertCompleted({...receipt}), /receipt-invalid/);
    await assert.rejects(c.candidate.complete(), /not-frozen/);
    assert.equal(message.mes,'new message');
});
test('completion before freeze is rejected without poisoning fresh candidate', async () => {
    const { c } = setup(); await assert.rejects(c.candidate.complete(), /not-frozen/);
    c.candidate.freeze(c.div); await c.candidate.complete();
});
test('cancel between freeze and completion prevents all edit work', async () => {
    const { c, message, log } = setup(); c.candidate.freeze(c.div); c.candidate.cancel('cancelled');
    await assert.rejects(c.candidate.complete(), /cancelled/); assert.deepEqual(log,[]);assert.equal(message.mes,'old');
});
test('cancel during owned edit child blocks subsequent events and final save', async () => {
    const { c, log }=setup();c.candidate.freeze(c.div);const pending=c.candidate.complete();
    await sleep(2);c.candidate.cancel('timeout');await assert.rejects(pending,/owner-invalid|timeout/);
    await sleep(20);assert.equal(log.includes('server'),false);assert.equal(log.includes('reasoning-child'),false);
    assert.throws(()=>c.candidate.assertCompleted({}),/timeout/);
});
test('wall-clock guard blocks write after child even before abort callback', async () => {
    const { c, log }=setup();let valid=true;c.candidate.freeze(c.div);
    const pending=c.candidate.complete({assertActive(){if(!valid)throw Error('deadline');}});
    await sleep(2);valid=false;await assert.rejects(pending,/deadline/);assert.equal(log.includes('server'),false);
});
for (const kind of ['chat','message','editId','buffer']) test('freeze snapshot rejects changed '+kind, async () => {
    const { c, message }=setup();c.candidate.freeze(c.div);
    if(kind==='chat')c.chat=[message];
    if(kind==='message')c.chat[0]={...message};
    if(kind==='editId')c.this_edit_mes_id=1;
    if(kind==='buffer')c.div.find('.edit_textarea').val=()=> 'changed';
    await assert.rejects(c.candidate.complete(),/context-changed|buffer-changed/);assert.equal(message.mes,'old');
});
test('cancel after completion invalidates exact receipt and keeps admission closed',async()=>{
    const {c}=setup();c.candidate.freeze(c.div);const result=await c.candidate.complete();c.candidate.cancel('late-cancel');
    assert.throws(()=>c.candidate.assertCompleted(result),/late-cancel/);assert.throws(()=>c.gate.enter(),/frozen/);
});
test('changed DOM message id cannot redirect frozen edit',async()=>{
    const {c,message}=setup();c.candidate.freeze(c.div);c.div.attr=()=> '1';
    await assert.rejects(c.candidate.complete(),/dom-context-changed/);assert.equal(message.mes,'old');
});
test('reasoning buffer drift during edited descendants blocks reasoning mutation',async()=>{
    const {c,message,log}=setup();c.candidate.freeze(c.div);const pending=c.candidate.complete();
    await sleep(2);c.div.find('.reasoning_edit_textarea').val=()=> 'late mutation';
    await assert.rejects(pending,/reasoning-buffer-changed/);assert.equal(message.extra.reasoning,'old reasoning');assert.equal(log.includes('server'),false);
});
test('unsupported automatic reasoning parsing rejects at synchronous freeze',()=>{
    const {c,message}=setup();c.power_user.reasoning={auto_parse:true};
    assert.throws(()=>c.candidate.freeze(c.div),/auto-parse-unsupported/);assert.equal(message.mes,'old');assert.throws(()=>c.gate.enter(),/frozen/);
});
for (const mode of ['auto-parse','regex','macro','settings']) test('unsupported edit scope '+mode+' rejects before mutation',async()=>{
 const {c,message}=setup();
 if(mode==='macro')c.div.find('.edit_textarea').val=()=> '{{setvar::x::y}}';
 if(mode==='macro'){assert.throws(()=>c.candidate.freeze(c.div),/macros-unsupported/);}
 else {c.candidate.freeze(c.div);if(mode==='auto-parse')c.power_user.reasoning={auto_parse:true};if(mode==='regex')c.extension_settings.regex=[{}];if(mode==='settings')c.power_user.trim_spaces=true;await assert.rejects(c.candidate.complete(),/unsupported|settings-changed/);}
 assert.equal(message.mes,'old');
});

test('normal chat without an editor performs a real strict save through the edit gate', async () => {
    const {c,log,message}=setup(); c.this_edit_mes_id=undefined; c.$=()=>({length:0});
    c.candidate.freeze(null); const result=await c.candidate.complete();
    c.candidate.assertCompleted(result); assert.equal(result.mode,'no-active-editor');
    assert.equal(result.productionEligible,false); assert.equal(message.mes,'old');
    assert.equal(log.filter(x=>x==='server').length,1);
    assert.ok(log.includes('token')); assert.ok(log.includes('prompt'));
});
for(const failure of ['server','throw-server','token','prompt']) test('idle final save propagates '+failure,async()=>{
    const {c}=setup({failure}); c.this_edit_mes_id=undefined;c.$=()=>({length:0});c.candidate.freeze(null);
    await assert.rejects(c.candidate.complete());
});
for(const kind of ['new-editor','chat-replaced','dom-editor']) test('idle final save rejects '+kind,async()=>{
    const {c,log}=setup();c.this_edit_mes_id=undefined;c.$=()=>({length:0});c.candidate.freeze(null);
    if(kind==='new-editor') c.this_edit_mes_id=0;
    if(kind==='chat-replaced') c.chat=[...c.chat];
    if(kind==='dom-editor') c.$=()=>({length:1});
    await assert.rejects(c.candidate.complete(),/context-changed/);assert.equal(log.includes('server'),false);
});
test('idle final save cannot be fabricated for missing chat or an active editor',()=>{
    const {c}=setup(); c.$=()=>({length:0});assert.throws(()=>c.candidate.freeze(null),/context-missing/);
});

for(const value of [-1,null,'0',NaN])test('idle capture refuses a non-upstream editor sentinel '+String(value),()=>{const {c}=setup();c.this_edit_mes_id=value;c.$=()=>({length:0});assert.throws(()=>c.candidate.freeze(null),/context-missing/);});
