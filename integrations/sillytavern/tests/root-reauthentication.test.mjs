import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
const root=process.env.STSYNC_PATCHED_TREE;
const auth=fs.readFileSync(path.join(root,'src/stsync/pinned-authorization.mjs'),'utf8');
const main=fs.readFileSync(path.join(root,'src/server-main.js'),'utf8');

test('normal upstream login state needs no additional root password redirect',()=>{
 assert.equal(main.includes('needsPasswordLogin'),false);
 assert.equal(auth.includes('reauthenticateDocument'),false);
 assert.equal(auth.includes('expireCapture'),false);
 assert.ok(main.includes('if (stsyncPageReplacement?.gate(request,response)) return;'));
});
test('verified-session integration follows actual storage, enabled and version checks',()=>{
 const users=fs.readFileSync(path.join(root,'src/users.js'),'utf8');
 const start=users.indexOf('export async function setUserDataMiddleware(');
 const source=users.slice(start,users.indexOf('export function requireLoginMiddleware',start));
 const accept=source.indexOf('pinnedAuthorization.acceptVerifiedSession(request, user)');
 assert.ok(accept>source.indexOf('await storage.getItem(toKey(handle))'));
 assert.ok(accept>source.indexOf('if (!user.enabled)'));
 assert.ok(accept>source.indexOf('request.session.version !== getAccountVersion(user)'));
 assert.ok(accept>source.indexOf('profile: user'));
 const login=fs.readFileSync(path.join(root,'src/endpoints/users-public.js'),'utf8');
 assert.ok(login.indexOf('pinnedAuthorization.acceptVerifiedLogin(request, user)')>login.indexOf('user.password !== getPasswordHash(request.body.password, user.salt)'));
});
test('ordinary session expiry revokes its local document binding',()=>{
 const c={enabled:true,state:'ready',sessions:new Map(),Date,request:{session:{stsyncAuthorization:'expired'}},record(){assert.fail('expired session must not reach record');}};
 let revoked;Object.assign(c,{revoke:r=>{revoked=r;c.sessions.delete('expired');}});
 const record={sessionExpires:0};c.sessions.set('expired',record);
 vm.createContext(c);vm.runInContext(auth.slice(auth.indexOf('function observeRequest('),auth.indexOf('function bindDocument(')),c);
 assert.equal(c.observeRequest(c.request),false);assert.equal(revoked,record);
});

test('beforeunload warning emits only fixed codes and preserves blocking',()=>{
 const source=fs.readFileSync(path.join(root,'public/scripts/stsync-page-replacement.js'),'utf8');const code=source.slice(source.indexOf(' const guardCodes='),source.indexOf(" addEventListener('pagehide'"));
 for(const message of ['replacement-save-busy','private-user-content']){let listener,warning;vm.runInNewContext(code,{Set,addEventListener:(name,fn)=>{listener=fn;},assertOfflinePageReplacementIdle(){throw Error(message);},console:{warn:value=>{warning=value;}}});let prevented=false;const event={preventDefault(){prevented=true;}};listener(event);assert.equal(prevented,true);assert.equal(warning,message==='replacement-save-busy'?'ST-Sync: replacement-save-busy':'ST-Sync: replacement-scope-blocked');}
});
