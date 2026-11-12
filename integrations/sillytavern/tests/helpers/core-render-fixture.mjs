import vm from 'node:vm';
import fs from 'node:fs';
import path from 'node:path';

function source(file, root) { return fs.readFileSync(path.join(root, 'public/scripts', file), 'utf8').replace(/^import\s+[\s\S]*?from\s+['"][^'"]+['"];\s*/gm, '').replace(/^export\s*\{[^}]+\};?/gm, '').replace(/\bexport (?=(?:function|class|const|let)\b)/g, ''); }
export function harness(enabledOrOptions = true, options = {}) {
 if (typeof enabledOrOptions === 'object') { options = enabledOrOptions; enabledOrOptions = options.enabled ?? true; }
 const enabled = enabledOrOptions;
 const root = options.sourceRoot || process.env.STSYNC_PATCHED_TREE || process.env.STSYNC_PATCHED_ROOT || path.resolve(import.meta.dirname, '../../fullfiles');
 const counters = { scheduled: 0, cleared: 0, fired: 0, uiVisibilityChecks: 0 };
 const macros = new Map();
 const timers = []; const rows = []; const legacy = []; let currentChat = 'chat-a';
 const node = new Proxy({}, { get: (_, key) => key === 'is' ? () => { counters.uiVisibilityChecks++; return false; } : () => node });
 const c = vm.createContext({ console, Promise, Object, Map, Set, WeakMap, String, RegExp,
 setTimeout: f => { counters.scheduled++; const timer = {f}; timers.push(timer); return timer; }, clearTimeout: t => { if(t) { counters.cleared++; t.cancelled=true; } },
 debounce: (f) => (...args) => { timers.push({f:()=>f(...args)}); }, debounce_timeout: {standard:100,relaxed:200},
 main_api:'textgenerationwebui', getCurrentChatId:()=>currentChat, is_send_press:false,
 $:()=>node, document:{getElementById:()=>node}, TokenHandler:class {},
 event_types:new Proxy({}, {get:(_,k)=>k}), eventSource:{on:(e,f)=>legacy.push({e,f})},
 isCoreGenerationProfileEnabled:options.isCoreGenerationProfileEnabled || (()=>enabled),
 registerCoreGenerationListener:(slot,event,old,owned)=>{if(enabled) rows.push({slot,event,owned}); else legacy.push({e:event,f:old}); return options.registerCoreGenerationListener?.(slot,event,old,owned);},
 Handlebars:{registerHelper(){}}, power_user:{experimental_macro_engine:false}, isMobile:()=>false,
 initRegisterMacros(){}, MacroRegistry:{registerMacro:(name,value)=>macros.set(name,value.handler)}, MacroCategory:{STATE:'state'},
 ...options.globals,
 });
 if (options.event_types) c.event_types = options.event_types;
 if (options.eventSource) c.eventSource = options.eventSource;
 // Model ESM live imports rather than snapshotting primitive app state.
 if (options.appState) for (const key of Object.keys(options.appState)) {
   Object.defineProperty(c, key, { configurable: true, get: () => options.appState[key], set: value => { options.appState[key] = value; } });
 }
 vm.runInContext(source('stsync-core-render-timer.js', root),c);
 const scope={assertContext(){if(c.main_api!=='textgenerationwebui'||currentChat!=='chat-a')throw Error('profile context changed');},spawn:f=>Promise.resolve().then(()=>f(scope))};
 return {c,scope,rows,legacy,timers,macros,counters,sourceRoot:root,getStsyncCoreGenerationBindings:()=>vm.runInContext('getStsyncCoreGenerationBindings()',c),getStsyncMacroEngineProfile:()=>vm.runInContext('getStsyncMacroEngineProfile()',c),setChat:x=>currentChat=x,load:(file)=>vm.runInContext(source(file,root),c),tick:async()=>{await Promise.resolve();for(const t of timers.splice(0))if(!t.cancelled){counters.fired++;t.f();}await Promise.resolve();}};
}

export function prompt(h){h.load('PromptManager.js');vm.runInContext("globalThis.manager=new PromptManager();manager.sanitizeServiceSettings=()=>{};manager.hidePopup=()=>{};manager.clearEditForm=()=>{};manager.clearInspectForm=()=>{};manager.log=()=>{};manager.init({promptOrder:{strategy:'character'}},{});",h.c);return h.rows.find(x=>x.slot==='promptManager.messageReceived')?.owned;}

export function initializeCoreRenderModules(options = {}) {
 const result = {};
 for (const [key, file, initializer] of [
  ['macros', 'macros.js', 'initMacros()'],
  ['stateMacros', 'macros/definitions/state-macros.js', 'registerStateMacros()'],
  ['promptManager', 'PromptManager.js', null],
  ['logprobs', 'logprobs.js', 'initLogprobs()'],
 ]) {
  const h = harness(options);
  if (initializer) { h.load(file); vm.runInContext(initializer, h.c); } else prompt(h);
  result[key] = h;
 }
 return result;
}
