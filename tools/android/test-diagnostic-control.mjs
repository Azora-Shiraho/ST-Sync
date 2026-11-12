// DOM doubles only: does not claim a real browser or save operation.
import test from 'node:test';import assert from 'node:assert/strict';import fs from 'node:fs';import vm from 'node:vm';
const file=process.env.STSYNC_DIAGNOSTIC_CONTROL || new URL('../../apps/android/app/src/main/assets/diagnostic-control.js',import.meta.url);
const code=fs.readFileSync(file,'utf8').split('\n').filter(x=>!x.startsWith('import ')).join('\n');
function fixture({ready=true,result,fail=false}={}){
 const elements=[];let calls=0;
 const document={getElementById:()=>null,createElement(tag){const e={tag,style:{},children:[],setAttribute(){},append(...items){this.children.push(...items);},addEventListener(name,fn){this[name]=fn;}};elements.push(e);return e;},body:{append(){}}};
 const context=vm.createContext({document,Error,assertOfflineGenerationStartupScope(){if(!ready)throw Error('not ready');},runOfflineScopedCommand:async()=>{calls++;if(fail)throw Error('failed');return result||{assertCurrent:()=>true,result:{productionEligible:false,fullStateComplete:false,exportReady:false}};}});
 vm.runInContext(code,context);return{context,elements,button:elements.find(x=>x.tag==='button'),status:elements.at(-1),calls:()=>calls,setReady:()=>{ready=true;}};
}
test('load never initiates a round; synthetic click ignored',async()=>{const f=fixture();assert.equal(f.calls(),0);await f.button.click({isTrusted:false});assert.equal(f.calls(),0);});
test('startup wait allows later real gesture, once only',async()=>{const f=fixture({ready:false});await f.button.click({isTrusted:true});assert.equal(f.calls(),0);f.setReady();await f.button.click({isTrusted:true});await f.button.click({isTrusted:true});assert.equal(f.calls(),1);assert.equal(f.button.disabled,true);assert.match(f.status.textContent,/不代表正式同步/);});
test('changed document cannot trigger a command',async()=>{const f=fixture();f.context.document={};await f.button.click({isTrusted:true});assert.equal(f.calls(),0);});
test('failure remains visibly failed with no retry or resume',async()=>{const f=fixture({fail:true});await f.button.click({isTrusted:true});await f.button.click({isTrusted:true});assert.equal(f.calls(),1);assert.match(f.status.textContent,/验证未完成/);});
test('qualification upgrade is rejected',async()=>{const f=fixture({result:{assertCurrent:()=>true,result:{productionEligible:true,fullStateComplete:false,exportReady:false}}});await f.button.click({isTrusted:true});assert.match(f.status.textContent,/验证未完成/);});
test('revoked local observation is not reported as success',async()=>{const f=fixture({result:{assertCurrent:()=>false,result:{productionEligible:false,fullStateComplete:false,exportReady:false}}});await f.button.click({isTrusted:true});assert.match(f.status.textContent,/验证未完成/);});
