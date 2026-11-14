import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import vm from 'node:vm';
import { strictSetup } from './helpers/normal-generation-fixture.mjs';
const upstream = process.env.STSYNC_UPSTREAM_TREE;
if (!upstream) throw Error('STSYNC_UPSTREAM_TREE required');
const defaults=JSON.parse(await fs.readFile(upstream+'/default/content/settings.json','utf8'));
const main=await fs.readFile(process.env.STSYNC_PATCHED_TREE+'/public/script.js','utf8');
const baseReplace=main.slice(main.indexOf('export function baseChatReplace('),main.indexOf('\n/**',main.indexOf('export function baseChatReplace('))).replace('export ','');
function fresh() {
 const h=strictSetup();
 vm.runInContext(baseReplace,h.c);
 Object.assign(h.c.power_user,structuredClone(defaults.power_user));
 Object.assign(h.c.extension_settings,structuredClone(defaults.extension_settings));
 h.c.power_user.context=structuredClone(defaults.power_user.context);
 h.c.power_user.sysprompt=structuredClone(defaults.power_user.sysprompt);
 for(const key of ['memory','sd','objective']) if(defaults.extension_settings[key]) h.c.extension_settings[key]=structuredClone(defaults.extension_settings[key]);
 Object.assign(h.c.chat_metadata,{note_interval:1,note_prompt:'',note_position:1,note_depth:4,note_role:0});
 return h;
}
test('fresh upstream default templates and empty author note admit normal generation',async()=>{const h=fresh(); assert.equal(String(await h.run()),'reply'); assert(h.requests.some(x=>x[0]==='/api/backends/text-completions/generate'));});
for(const [name,mutate] of [
 ['active note',c=>c.chat_metadata.note_prompt='active'],
 ['stateful system macro',c=>c.power_user.sysprompt.content='{{setvar::x::y}}'],
 ['stateful story macro',c=>c.power_user.context.story_string='{{setvar::x::y}}'],
 ['story lookup helper',c=>c.power_user.context.story_string='{{lookup this "system"}}'],
 ['story unknown property',c=>c.power_user.context.story_string='{{__proto__}}'],
 ['story unclosed conditional',c=>c.power_user.context.story_string='{{#if system}}{{system}}'],
 ['nested username macro',c=>c.name1='{{setvar::x::y}}'],
 ['active extension prompt',c=>c.extension_prompts.test={value:'injected'}],
 ['world info',c=>c.selected_world_info=['lore']],
]) test('default-path fix keeps '+name+' closed before writes',async()=>{const h=fresh();mutate(h.c);await assert.rejects(h.run(),/unsupported/);assert.equal(h.requests.length,0);});
test('excluded extension template macros cannot admit a changed context mid-generation',async()=>{const h=fresh();h.c.sendGenerationRequest=async()=>{h.c.extension_settings.memory={prompt:'changed'};return {choices:[{text:'reply'}]}};await assert.rejects(h.run(),/context-changed/);});

for (const key of ['caption', 'expressions']) {
 test('persisted excluded '+key+' templates admit normal generation',async()=>{const h=fresh();h.c.extension_settings[key]={template:'[{{user}} sends {{char}} a picture: {{caption}}]',llmPrompt:'Choose {{labels}}'};assert.equal(String(await h.run()),'reply');});
 test('excluded '+key+' settings drift still revokes generation',async()=>{const h=fresh();h.c.extension_settings[key]={template:'{{caption}}'};h.c.sendGenerationRequest=async()=>{h.c.extension_settings[key].template='changed';return {choices:[{text:'reply'}]}};await assert.rejects(h.run(),/context-changed/);});
}
