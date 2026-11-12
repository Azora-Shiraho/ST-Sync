// SPDX-License-Identifier: AGPL-3.0-only
// Run with node --experimental-vm-modules, pinned full upstream tree and prepared candidate tree.
// This regression uses real static imports but replaces business bodies except the
// tokenizers/power_user and cache early-binding expressions. It is not a browser smoke test.
import fs from 'node:fs';import path from 'node:path';import vm from 'node:vm';import assert from 'node:assert/strict';
const [up,overlay]=process.argv.slice(2);
const roots=['public/lib/structured-clone/monkey-patch.js','public/lib/swiped-events.js','public/lib/eventemitter.js','public/scripts/i18n.js','public/script.js'];
function raw(name){const over=path.join(overlay,name),file=fs.existsSync(over)?over:path.join(up,name);if(fs.existsSync(file))return fs.readFileSync(file,'utf8');if(name.startsWith('public/'))throw new Error('Missing browser source: '+name);return '';}
const cache=new Map();
function get(name){if(cache.has(name))return cache.get(name);const deps=new vm.SourceTextModule(raw(name)).dependencySpecifiers;let text=deps.map((dep,i)=>`import * as d${i} from ${JSON.stringify(dep)};`).join('\n');text+='\nexport const initialized=true;';
if(name==='public/scripts/tokenizers.js')text+='\nexport const tokenizers={BEST_MATCH:99};export const tokenCacheLifecycle=Object.freeze({});';
if(name==='public/scripts/itemized-prompts.js')text+='\nexport const itemizedPromptsLifecycle=Object.freeze({});';
if(name==='public/scripts/power-user.js'){const i=deps.indexOf('./tokenizers.js');assert(i>=0);text+=`\nexport const power_user={tokenizer:d${i}.tokenizers.BEST_MATCH};`;}
if(name==='public/scripts/stsync-cache-participant.js'){const t=deps.indexOf('./tokenizers.js'),p=deps.indexOf('./itemized-prompts.js');assert(t>=0&&p>=0);text+=`\nconst writers=[d${t}.tokenCacheLifecycle,d${p}.itemizedPromptsLifecycle]; export const browserCacheParticipant=Object.freeze({writers});`;}
const mod=new vm.SourceTextModule(text,{identifier:name});cache.set(name,mod);return mod;}
for(const root of roots){const mod=get(root);if(mod.status==='unlinked')await mod.link((specifier,parent)=>get(specifier.startsWith('.')?path.posix.normalize(path.posix.join(path.posix.dirname(parent.identifier),specifier)):specifier.startsWith('/')?'public'+specifier:specifier));if(mod.status!=='evaluated')await mod.evaluate();}
console.log(JSON.stringify({pass:true,modules:cache.size,sourceModules:[...cache.keys()].filter(x=>x.startsWith('public/')).length,externalLibraryStubs:[...cache.keys()].filter(x=>!x.startsWith('public/')),scope:'Real static dependency order with two actual early-binding expressions; all other top-level business code replaced, not browser startup'}));
