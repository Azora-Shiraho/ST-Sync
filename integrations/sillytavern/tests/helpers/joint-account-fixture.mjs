// Real AccountStorage and settings functions, sharing the actual joint scheduler.
// Settings HTTP and startup globals are explicit test adapters, not browser boot proof.
import fs from 'node:fs';
import vm from 'node:vm';
import assert from 'node:assert/strict';
const tree=process.env.STSYNC_PATCHED_TREE;
export function installJointAccount(h) {
 const c=h.c, main=fs.readFileSync(tree+'/public/script.js','utf8');
 const extract=(start,end)=>{const i=main.indexOf(start),j=main.indexOf(end,i);assert(i>=0&&j>i);return main.slice(i,j).replace(/^export /gm,'');};
 for (const key of ['firstRun','currentVersion','name1','active_character','active_group','user_avatar','amount_gen','max_context','main_api','textgen_settings','swipes','horde_settings','power_user','extension_settings','tags','tag_map','nai_settings','kai_settings','oai_settings','background_settings','proxies','selected_proxy','settings'])if(!(key in c))c[key]={};
 Object.assign(c,{isOfflineGenerationStartup:()=>true,structuredClone,getWorldInfoSettings:()=>({}),DEFAULT_SAVE_EDIT_TIMEOUT:100000});
 c.TempResponseLength ??= {isCustomized:()=>false};
 const source=fs.readFileSync(tree+'/public/scripts/util/AccountStorage.js','utf8').replace(/^import .*;$/gm,'').replace(/^export /gm,'');
 vm.runInContext('const {accountStorage,accountStorageParticipant,bindAccountStorageSettingsOwner}=(()=>{'+source+';return {accountStorage,accountStorageParticipant,bindAccountStorageSettingsOwner};})();\n'+
  'const accountStorageSettingsOwner=bindAccountStorageSettingsOwner();\n'+
  extract('const ordinarySaveSettingsDebounced','\nexport const saveCharacterDebounced')+'\n'+
  extract('export async function saveSettings(','\n/**\n * Sets the generation')+'\n'+
  // The joint scenario starts after settings initialization.
  'stsyncSettingsSaveInitialized=true;accountStorage.init({__migrated:"1"});globalThis.jointAccount=accountStorageParticipant;',c);
 h.accountStorageParticipant=c.jointAccount;
 // Explicit session Storage double; actual core participant and lifecycle code.
 c.sessionStorage ??= {getItem:()=>null,setItem(){},removeItem(){}};
 const core=fs.readFileSync(tree+'/public/scripts/stsync-core-storage.js','utf8').replace(/^import .*;$/gm,'').replace(/^export /gm,'');
 vm.runInContext('globalThis.jointCore=(()=>{'+core+';return coreStorageParticipant;})();',c);
 h.coreStorageParticipant=c.jointCore;
 return c.jointAccount;
}
