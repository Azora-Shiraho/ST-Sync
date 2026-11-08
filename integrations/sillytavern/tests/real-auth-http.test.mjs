import test from 'node:test';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
// Install this file in integrations/sillytavern/tests/, with the artifact below real-auth-http/.
test('verified real cookie-session/CSRF HTTP chain in isolated child processes',()=>{
 assert.ok(process.env.STSYNC_PATCHED_TREE,'Use the hash-verified prepared candidate');
 const env={...process.env,STSYNC_VENDOR:new URL('./vendor/node-persist/',import.meta.url).pathname};
 delete env.NODE_TEST_CONTEXT;
 const result=spawnSync(process.execPath,['--test',new URL('./real-auth-http/real-auth-http.test.mjs',import.meta.url).pathname],{
  env,encoding:'utf8',timeout:30000,
 });
 assert.equal(result.status,0,result.stdout+'\n'+result.stderr);
 assert.match(result.stdout,/tests 9/);assert.match(result.stdout,/fail 0/);
});
