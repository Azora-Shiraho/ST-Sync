import test from 'node:test';
import assert from 'node:assert/strict';
import {EventEmitter} from 'node:events';
import {pathToFileURL} from 'node:url';
import path from 'node:path';
const {createPinnedPrivateCommandHost}=await import(pathToFileURL(path.join(process.env.STSYNC_PATCHED_TREE,'src/stsync/pinned-scoped-command.mjs')));
const query={kind:'request-current-page-auto-v1',challenge:'Q'.repeat(43)};
function fixture(){
 const sent=[],pages=new Map();let count=0,closed=false;
 const channel=new EventEmitter();Object.assign(channel,{connected:true,channel:{},send(v,cb){sent.push(v);cb?.();return true;}});
 const pageFence={controlDocument(document,user,session){const b={document,user,session,bootId:'boot',live:true,capture:true};pages.set(document,b);return b;},
  isCurrent:b=>b.live&&b.capture,isCurrentSession:b=>b.live,closeAdmission(){closed=true;}};
 const command={state:'open',begin(){return {result:new Promise(()=>{}),cancel(){},accepts:()=>false};}};
 const host=createPinnedPrivateCommandHost({command,pageFence,server:{async stopAndDrain(){}},channel,randomToken:()=>String.fromCharCode(65+(count++)).repeat(43)});
 function register(user){const doc=String.fromCharCode(97+count).repeat(43);host.register({user:{profile:{handle:user}},session:{stsyncDocumentSession:'session'}},'<head><meta name="stsync-page-ticket" content="'+doc+'">');return pages.get(doc);}
 function ask(message=query){channel.emit('message',message);return sent.at(-1);}
 return {host,channel,command,register,ask,sent,get closed(){return closed;}};
}
function empty(reply){assert.equal(reply.user,null);assert.equal(reply.page,null);assert.equal(reply.challenge,query.challenge);}
test('one real registered page returns its bound identity, not any request account',()=>{
 const f=fixture();empty(f.ask());f.register('default-user');
 assert.deepEqual(f.ask(),{kind:'private-current-page-auto-v1',user:'default-user',page:'A'.repeat(43),challenge:query.challenge,productionEligible:false});
 f.ask({...query,user:'other'});assert.equal(f.closed,true);
});
test('another current page in any account prevents automatic selection',()=>{
 for(const other of ['alice','bob']){const f=fixture();f.register('alice');const second=f.register(other);empty(f.ask());second.live=false;assert.equal(f.ask().user,'alice');}
});
test('revoked page, non-open command and started capture cannot be selected',()=>{
 const f=fixture();const b=f.register('alice');b.live=false;empty(f.ask());b.live=true;f.command.state='closing';empty(f.ask());f.command.state='open';
 f.channel.emit('message',{kind:'begin-scoped',page:'A'.repeat(43),job:'fixture',timeoutMs:1000});empty(f.ask());f.channel.emit('disconnect');
});
test('malformed correlation fails closed without leaking account identity',()=>{
 const f=fixture();f.register('alice');const before=f.sent.length;f.ask({...query,challenge:'bad'});assert.equal(f.closed,true);assert.equal(f.sent.length,before);
});

test('a live page with expired capture authority still counts and cannot be silently pruned',()=>{
 const f=fixture();const first=f.register('alice');first.capture=false;empty(f.ask());
 f.register('bob');empty(f.ask());first.live=false;assert.equal(f.ask().user,'bob');
});
