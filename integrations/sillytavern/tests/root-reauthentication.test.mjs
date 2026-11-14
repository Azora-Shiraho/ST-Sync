import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
const root=process.env.STSYNC_PATCHED_TREE;
const auth=fs.readFileSync(path.join(root,'src/stsync/pinned-authorization.mjs'),'utf8');
const main=fs.readFileSync(path.join(root,'src/server-main.js'),'utf8');
const classifier=auth.slice(auth.indexOf('function needsPasswordLogin('),auth.indexOf('function observeRequest('));
function context(){const c={enabled:true,state:'ready',sessions:new Map(),Date,request:{user:{profile:{handle:'alice'}},session:{stsyncAuthorization:'old-boot'}}};vm.createContext(c);vm.runInContext(classifier,c);return c;}
test('missing prior-boot grant needs password without mutating ordinary session',()=>{const c=context();const before=JSON.stringify(c.request);assert.equal(c.needsPasswordLogin(c.request),true);assert.equal(JSON.stringify(c.request),before);});
test('only expired ordinary sessions request login; live session and terminal host do not',()=>{const c=context();c.sessions.set('old-boot',{sessionExpires:Date.now()+10000});assert.equal(c.needsPasswordLogin(c.request),false);c.sessions.set('old-boot',{sessionExpires:0});assert.equal(c.needsPasswordLogin(c.request),true);c.state='terminal';assert.equal(c.needsPasswordLogin(c.request),false);});
test('ordinary session expiry revokes grant without terminating host',()=>{const c=context();let revoked;Object.assign(c,{revoke:r=>{revoked=r;c.sessions.delete('old-boot');},record(){assert.fail('expired grant must not reach record');}});const record={sessionExpires:0};c.sessions.set('old-boot',record);vm.runInContext(auth.slice(auth.indexOf('function observeRequest('),auth.indexOf('function bindDocument(')),c);assert.equal(c.observeRequest(c.request),false);assert.equal(revoked,record);assert.equal(c.state,'ready');});
const start=main.indexOf('    // A normal login cookie');const end=main.indexOf('    if (stsyncPageReplacement?.gate',start);const guard=main.slice(start,end);
for(const [name,documents,allowed,needs,expected] of [['new-boot',0,true,true,true],['live-grant',0,true,false,false],['existing-document',1,true,true,false],['retired-history',2,true,true,false],['capture',0,false,true,false]])test('root recovery classification '+name,()=>{let redirect;const c={request:{},stsyncPrivateHost:{replacementAllowed:()=>allowed},stsyncPageFence:{diagnostic:{documents}},pinnedAuthorization:{needsPasswordLogin:()=>needs},response:{set(){return this;},redirect(value){redirect=value;}}};vm.runInNewContext('(function(){'+guard+'})()',c);assert.equal(redirect,expected?'/login':undefined);});

test('beforeunload warning emits only fixed codes and preserves blocking',()=>{
 const source=fs.readFileSync(path.join(root,'public/scripts/stsync-page-replacement.js'),'utf8');const code=source.slice(source.indexOf(' const guardCodes='),source.indexOf(" addEventListener('pagehide'"));
 for(const message of ['replacement-save-busy','private-user-content']){let listener,warning;vm.runInNewContext(code,{Set,addEventListener:(name,fn)=>{listener=fn;},assertOfflinePageReplacementIdle(){throw Error(message);},console:{warn:value=>{warning=value;}}});let prevented=false;const event={preventDefault(){prevented=true;}};listener(event);assert.equal(prevented,true);assert.equal(warning,message==='replacement-save-busy'?'ST-Sync: replacement-save-busy':'ST-Sync: replacement-scope-blocked');}
});
