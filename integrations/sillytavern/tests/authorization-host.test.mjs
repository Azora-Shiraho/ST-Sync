import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import {fileURLToPath} from 'node:url';
import {spawnSync} from 'node:child_process';
const modes=['same-document-session','session-version-changed','grant-budget','grant-release','document-budget','document-release','listener-budget','observation-budget','observation-long','observation-old-profile','observation-old-session','observation-logout','logout-writer-fence','existing-cookie-login','old-cookie-login','logout-after-revocation','ordinary','fenced-account-intent','reader-tamper','profile-mutation','actual-disable','actual-delete','actual-change-password','success','unsupported','wrong-password','old-boot','timeout','during-drain','after-ack','store-alias','storage-failure',
 ...['disable','enable','promote','demote','delete','create','change-password','change-avatar','change-name','reset-settings','reset-step2','recover-step2'].map(x=>'mutation-'+x)];
for(const mode of modes)test('fixed actual account source + pinned node-persist: '+mode,()=>{
 const result=spawnSync(process.execPath,[fileURLToPath(new URL('./auth-worker.mjs',import.meta.url)),mode],{env:{...process.env,STSYNC_OFFLINE_SCOPED_COMMAND:mode==='ordinary'?'0':'1'},encoding:'utf8',timeout:15000});
 assert.equal(result.status,0,result.stdout+'\n'+result.stderr);assert.match(result.stdout,/PASS/);
});


test('actual server-main wiring preserves guards and runs revocation before writer fencing',()=>{
 const root=process.env.STSYNC_PATCHED_TREE || new URL('../runtime/',import.meta.url).pathname;
 const source=fs.readFileSync(path.join(root,'src/server-main.js'),'utf8');
 assert.ok(source.indexOf('installScopedCommandBodyGuard(app, bodyParser)')<source.indexOf("app.use(bodyParser.json({ limit: '500mb'"));
 const start=source.indexOf("if (stsyncCommand) app.use('/api/users'");const end=source.indexOf('\n});',start)+4;
 assert.ok(start>source.indexOf('app.use(requireLoginMiddleware)'));
 assert.ok(end<source.indexOf('app.use((request, response, next) => stsyncPageFence'));
 const log=[];let handler;
 vm.runInNewContext(source.slice(start,end),{stsyncCommand:{},app:{use(p,h){assert.equal(p,'/api/users');handler=h;}},pinnedAuthorization:{beforeWriterFence(){log.push('revoke');}},stsyncUsersPrivateRouter(){log.push('actual-logout-router');}});
 handler({method:'POST',path:'/logout'},{},()=>log.push('writer-fence'));assert.deepEqual(log,['revoke','actual-logout-router']);log.length=0;
 handler({method:'POST',path:'/change-password'},{},()=>log.push('writer-fence'));assert.deepEqual(log,['revoke','writer-fence']);
 assert.ok(source.includes("process.env.STSYNC_OFFLINE_CONTROL_TRANSPORT === '1' || cliArgs.listen"));
 assert.equal(/app\.(post|use)\([^\n]*['"]\/begin/.test(source),false);
});
