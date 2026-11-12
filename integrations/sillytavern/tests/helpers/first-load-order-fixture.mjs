// Executes complete pinned firstLoadInit -> getSettings -> changeMainAPI ->
// setupChatCompletionPromptManager bodies. HTTP, DOM and unrelated initializers
// are explicit boundary doubles; this is not real-browser startup acceptance.
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
export async function runFirstLoadOrder({manager, reasoning, candidate, upstream, initMacros = ()=>{}, initLogprobs = ()=>{}}) {
 const script=fs.readFileSync(path.join(candidate,'public/script.js'),'utf8');
 const openai=fs.readFileSync(path.join(upstream,'public/scripts/openai.js'),'utf8');
 assert.equal(createHash('sha256').update(openai).digest('hex'),'0b77c30282825540265d5a09e681e5ccacf6760b05111ec880ffe237a9250604','fixed upstream openai source');
 const reason=fs.readFileSync(path.join(candidate,'public/scripts/reasoning.js'),'utf8');
 const cut=(text,start,end)=>{const a=text.indexOf(start),b=text.indexOf(end,a);assert.ok(a>=0&&b>a,`${start} exact source region`);return text.slice(a,b).replace(/^export /gm,'');};
 const version=cut(script,'async function getClientVersion() {','\nexport function reloadMarkdownProcessor()');
 const first=cut(script,'async function firstLoadInit() {','\nasync function fixViewport()');
 const settings=cut(script,'export async function getSettings(', '\n//MARK: saveSettings()');
 const change=cut(script,'export function changeMainAPI(', '\nexport function setUserName(');
 const setup=cut(openai,'function setupChatCompletionPromptManager(', '\n/**\n * Parses the example messages');
 const initReasoning=cut(reason,'export function initReasoning() {','\n}').concat('\n}');
 const c=manager.c, trace=[];
 // Real startup executes the readiness assignment; no scheduler is owned by this UI-only adapter.
 c.coreSaveScheduler={active:false};
 vm.runInContext('let stsyncSettingsSaveInitialized=false;',c);
 // The source execution, rather than a hand-maintained call list, decides when
 // these genuine initializer boundaries run. Unrelated function calls are inert.
 for(const name of new Set([...`${first}\n${settings}\n${change}\n${setup}`.matchAll(/(?<![.\w])([A-Za-z_$][\w$]*)\s*\(/g)].map(m=>m[1]))) {
  if(!['if','for','while','switch','catch','function','return','new','Boolean','JSON','Object','Number','String','parseInt','Promise','Error','TypeError','RangeError','SyntaxError','Array','Map','Set','Date','RegExp'].includes(name) && !(name in c)) c[name]=()=>{};
 }
 const noop=()=>{};
 const element={classList:{add:noop},dataset:{},prepend:noop,appendChild:noop,addEventListener:noop};
 let api='textgenerationwebui';
 const jq=new Proxy({}, {get:(_,key)=>key==='val'?function(value){if(value===undefined)return api;api=value;return jq;}:()=>jq});
 Object.assign(c,{$:()=>jq,document:{createElement:()=>({...element,dataset:{}}),getElementById:()=>element},
  loader:{createOverlay:()=>({...element}),show:()=>({hide:async()=>{}}),ToastMode:{NONE:0}},
  fetch:async (url,options)=>{
   if(url==='/version'){assert.equal(options.headers['Content-Type'],undefined);assert.equal(options.headers['X-STSync-Page'],'fixture-page');return {ok:true,json:async()=>({agent:'fixture',pkgVersion:'fixture'})};}
   return {ok:true,json:async()=>url==='/csrf-token'?{token:'fixture-csrf'}:{settings:JSON.stringify({main_api:'textgenerationwebui',firstRun:false}),enable_extensions:false}};
  },
  t:strings=>strings.join(''),console:{debug:noop,log:noop},getRequestHeaders:({omitContentType=false}={})=>({'X-STSync-Page':'fixture-page',...(!omitContentType?{'Content-Type':'application/json'}:{})}),accountStorage:{init:noop},ToolManager:{initToolSlashCommands:noop},
  showdown:{},extension_settings:{},oai_settings:{},textgen_settings:{type:'fixture'},textgen_types:{OPENROUTER:'openrouter'},
  user_avatar:'fixture',max_context:4096,tokenHandler:{},default_main_prompt:'',default_nsfw_prompt:'',default_jailbreak_prompt:'',default_enhance_definitions_prompt:'',
  getSortableDelay:()=>0,promptManager:null,initMacros:()=>{trace.push('initMacros');initMacros();},initLogprobs:()=>{trace.push('initLogprobs');initLogprobs();},
  initReasoning:()=>{trace.push('initReasoning');
   Object.assign(reasoning.c,{loadReasoningSettings:noop,setReasoningEventHandlers:noop,registerReasoningSlashCommands:noop,registerReasoningMacros:noop});
   vm.runInContext(initReasoning+'\ninitReasoning();',reasoning.c);
  },completeOfflineGenerationStartup:()=>{trace.push('completeOfflineGenerationStartup');}});
 manager.load('PromptManager.js');
 vm.runInContext(`for(const key of ['sanitizeServiceSettings','hidePopup','clearEditForm','clearInspectForm','log','render','updateQuickEdit','getPromptById']) PromptManager.prototype[key]=()=>{};`,c);
 // Record entry into actual init without replacing its implementation.
 c.recordPromptInit=()=>trace.push('PromptManager.init');
 vm.runInContext('const actualPromptInit=PromptManager.prototype.init;PromptManager.prototype.init=function(...args){recordPromptInit();return actualPromptInit.apply(this,args);};',c);
 vm.runInContext([version,first,settings,change,setup].join('\n'),c);
 await vm.runInContext('firstLoadInit()',c);
 return trace;
}
