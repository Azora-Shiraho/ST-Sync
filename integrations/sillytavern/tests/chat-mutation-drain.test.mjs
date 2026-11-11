import {test} from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import {chatBackupFixture as fixture} from './helpers/chat-backup-fixture.mjs';
function response() {return {code:200,status(n){this.code=n;return this;},send(v){this.body=v;return v;},sendStatus(n){this.code=n;return n;}};}
function request(f,body){return {body,user:{directories:{chats:f.root,groupChats:f.root}}};}
for (const route of ['/get','/rename','/delete','/group/delete']) {
    test(`stopped actual ${route} cannot mutate files`,async t=>{
        const f=await fixture(t);fs.mkdirSync(path.join(f.root,'card'));fs.writeFileSync(path.join(f.root,'card','old.jsonl'),'old');fs.writeFileSync(path.join(f.root,'group.jsonl'),'group');
        const body={avatar_url:route==='/get'?'new.png':'card.png',original_file:'old.jsonl',renamed_file:'new.jsonl',chatfile:'old.jsonl',id:'group'};
        f.control.stop();await f.routes.get(route)(request(f,body),response());
        assert.equal(fs.existsSync(path.join(f.root,'new')),false);
        assert.equal(fs.readFileSync(path.join(f.root,'card','old.jsonl'),'utf8'),'old');
        assert.equal(fs.existsSync(path.join(f.root,'card','new.jsonl')),false);
        assert.equal(fs.readFileSync(path.join(f.root,'group.jsonl'),'utf8'),'group');
        await f.control.drain();
    });
}
for(const enabled of [false,true]) {
    test(`actual mutation success and response shapes, candidate=${enabled}`,async t=>{
        const f=await fixture(t,{enabled});let r=response();
        await f.routes.get('/get')(request(f,{avatar_url:'card.png'}),r);assert.deepEqual({...r.body},{});
        const dir=path.join(f.root,'card');assert.equal(fs.statSync(dir).isDirectory(),true);
        fs.writeFileSync(path.join(dir,'old.jsonl'),'payload');r=response();
        await f.routes.get('/rename')(request(f,{avatar_url:'card.png',original_file:'old.jsonl',renamed_file:'new.jsonl'}),r);
        assert.equal(r.body.ok,true);assert.equal(r.body.sanitizedFileName,'new');assert.equal(fs.readFileSync(path.join(dir,'new.jsonl'),'utf8'),'payload');
        r=response();await f.routes.get('/delete')(request(f,{avatar_url:'card.png',chatfile:'new'}),r);assert.equal(r.body.ok,true);assert.equal(fs.existsSync(path.join(dir,'new.jsonl')),false);
        fs.writeFileSync(path.join(f.root,'old.jsonl'),'group');r=response();
        await f.routes.get('/rename')(request(f,{is_group:true,original_file:'old.jsonl',renamed_file:'group.jsonl'}),r);assert.equal(r.body.ok,true);
        r=response();await f.routes.get('/group/delete')(request(f,{id:'group'}),r);assert.equal(r.body.ok,true);assert.equal(fs.existsSync(path.join(f.root,'group.jsonl')),false);
        if(enabled){f.control.stop();const receipt=await f.control.drain();assert.equal(receipt.productionEligible,false);assert.match(receipt.scope,/four-non-multipart/);}
        else assert.throws(()=>f.ns.enableChatBackupLifecycle(),/before chat saves/);
    });
}
for(const route of ['/delete','/group/delete']) {
    test(`${route} false deletion result remains failed at drain`,async t=>{
        const f=await fixture(t,{deleteFile:()=>false});const r=response();
        await f.routes.get(route)(request(f,{avatar_url:'card.png',chatfile:'missing',id:'missing'}),r);assert.equal(r.code,400);
        f.control.stop();await assert.rejects(f.control.drain(),/drain failed/);await assert.rejects(f.control.drain(),/drain failed/);
        assert.throws(()=>f.control.resume({}),/Invalid/);
    });
}
test('rename missing source business rejection poisons drain',async t=>{
    const f=await fixture(t);const r=response();await f.routes.get('/rename')(request(f,{is_group:true,original_file:'missing',renamed_file:'new'}),r);
    assert.equal(r.code,400);f.control.stop();await assert.rejects(f.control.drain(),/drain failed/);
});
test('get mkdir error remains failed despite legacy HTTP 200 empty response',async t=>{
    const f=await fixture(t,{fsOverrides:{mkdirSync(){throw new Error('disk unavailable');}}});const r=response();
    await f.routes.get('/get')(request(f,{avatar_url:'card.png'}),r);assert.equal(r.code,200);assert.deepEqual({...r.body},{});
    f.control.stop();await assert.rejects(f.control.drain(),/drain failed/);
});
test('synchronous stop reentry before mkdir prevents new write and poisons drain',async t=>{
    let f,draining;
    f=await fixture(t,{fsOverrides:{existsSync(file){if(file===path.join(f.root,'card')){f.control.stop();draining=f.control.drain();}return fs.existsSync(file);}}});
    await f.routes.get('/get')(request(f,{avatar_url:'card.png'}),response());
    await assert.rejects(draining,/drain failed/);assert.equal(fs.existsSync(path.join(f.root,'card')),false);
});
test('rename close after copy prevents unlink and retains partial-operation failure',async t=>{
    let f,draining;
    f=await fixture(t,{fsOverrides:{copyFileSync(a,b){fs.copyFileSync(a,b);f.control.stop();draining=f.control.drain();}}});
    fs.writeFileSync(path.join(f.root,'old.jsonl'),'preserved');const r=response();
    await f.routes.get('/rename')(request(f,{is_group:true,original_file:'old.jsonl',renamed_file:'new.jsonl'}),r);
    assert.equal(r.code,500);await assert.rejects(draining,/drain failed/);
    assert.equal(fs.readFileSync(path.join(f.root,'old.jsonl'),'utf8'),'preserved');assert.equal(fs.readFileSync(path.join(f.root,'new.jsonl'),'utf8'),'preserved');
});
test('HTTP send is not completion: drain observes late handler rejection',async t=>{
    const f=await fixture(t);fs.writeFileSync(path.join(f.root,'old.jsonl'),'payload');const r=response();let draining;
    r.send=function(v){this.body=v;f.control.stop();draining=f.control.drain();throw new Error('late response failure');};
    await f.routes.get('/rename')(request(f,{is_group:true,original_file:'old.jsonl',renamed_file:'new.jsonl'}),r);
    await assert.rejects(draining,/drain failed/);assert.throws(()=>f.control.resume({}),/Invalid/);
});
for(const route of ['/delete','/group/delete']) {
    test(`${route} real missing-file exception is retained after HTTP 500`,async t=>{
        const f=await fixture(t);const r=response();await f.routes.get(route)(request(f,{avatar_url:'card.png',chatfile:'absent',id:'absent'}),r);
        assert.equal(r.code,500);f.control.stop();await assert.rejects(f.control.drain(),/drain failed/);
    });
}
test('successful response reentrant drain waits handler settlement',async t=>{
    const f=await fixture(t);const r=response();let draining,settled=false;
    r.send=function(v){this.body=v;f.control.stop();draining=f.control.drain().then(x=>{settled=true;return x;});assert.equal(settled,false);return v;};
    const operation=f.routes.get('/get')(request(f,{avatar_url:'card.png'}),r);
    assert.equal(settled,false);await operation;await draining;assert.equal(settled,true);
});
for(const state of ['headersSent','writableEnded']) {
    test(`candidate never sends again after ${state}`,async t=>{
        const f=await fixture(t);const r=response();let sends=0;
        r.send=function(){sends++;this[state]=true;throw new Error('transport late failure');};
        r.sendStatus=function(){sends++;throw new Error('unexpected second response');};
        await f.routes.get('/get')(request(f,{avatar_url:'card.png'}),r);
        assert.equal(sends,1);f.control.stop();await assert.rejects(f.control.drain(),/drain failed/);
    });
}
test('candidate observes response failure even when fallback sending also throws',async t=>{
    const f=await fixture(t);const r=response();r.send=()=>{throw new Error('send unavailable');};r.sendStatus=()=>{throw new Error('fallback unavailable');};
    await f.routes.get('/get')(request(f,{avatar_url:'card.png'}),r);
    f.control.stop();await assert.rejects(f.control.drain(),/drain failed/);
});
test('actual Node HTTP response ends once and late failure poisons drain',async t=>{
    const {createServer,get}=await import('node:http');const f=await fixture(t);let operation,sends=0;
    const server=createServer((req,res)=>{
        res.status=function(n){this.statusCode=n;return this;};
        res.send=function(body){sends++;this.end(JSON.stringify(body));assert.equal(this.headersSent,true);assert.equal(this.writableEnded,true);throw new Error('failure after actual end');};
        res.sendStatus=function(n){sends++;this.statusCode=n;this.end();};
        operation=f.routes.get('/get')(request(f,{avatar_url:'card.png'}),res);
    });
    await new Promise((resolve,reject)=>{server.once('error',reject);server.listen(0,'127.0.0.1',resolve);});
    t.after(()=>new Promise(resolve=>server.close(resolve)));
    const result=await new Promise((resolve,reject)=>{get(`http://127.0.0.1:${server.address().port}`,res=>{let body='';res.on('data',b=>body+=b);res.on('end',()=>resolve({status:res.statusCode,body}));}).on('error',reject);});
    await operation;assert.equal(result.status,200);assert.equal(result.body,'{}');assert.equal(sends,1);
    f.control.stop();await assert.rejects(f.control.drain(),/drain failed/);
});
test('actual server startup chat scope matches real chat receipt in nine-domain coordinator',async t=>{
    const {pathToFileURL}=await import('node:url');const tree=process.env.STSYNC_PATCHED_TREE;
    const source=fs.readFileSync(path.join(tree,'src/server-main.js'),'utf8');
    const match=source.match(/chats: \{ controller: stsyncBackupDrain\.chats, scope: '([^']+)' \}/);assert.ok(match);
    const {createScopedServerDrain}=await import(pathToFileURL(path.join(tree,'src/stsync/server-drain-coordinator.mjs')));
    const f=await fixture(t);const names=['settings','stats','characters','groups','worldInfo','uploads','heartbeat','accessLog'];
    const bindings=Object.fromEntries(names.map(name=>{const receipt={scope:name,productionEligible:false};return [name,{scope:name,controller:name==='settings'?{stopAndDrain:async()=>receipt}:{stop(){},drain:async()=>receipt}}];}));
    bindings.chats={scope:match[1],controller:f.control};
    const control=createScopedServerDrain({pageFence:{closeAdmission(){}},bindings});
    const result=await control.stopAndDrain();assert.equal(result.productionEligible,false);assert.equal(result.scopes.length,9);
});
