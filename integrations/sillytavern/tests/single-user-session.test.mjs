import test from 'node:test';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {fileURLToPath} from 'node:url';
import fs from 'node:fs';
import path from 'node:path';

for(const mode of ['single-user-first-start','single-user','single-user-mutation','passwordless-account','success','same-document-session','unsupported']) {
    test('fixed actual user middleware and pinned storage: '+mode,()=>{
        const result=spawnSync(process.execPath,[fileURLToPath(new URL('./auth-worker.mjs',import.meta.url)),mode],{
            env:{...process.env,STSYNC_OFFLINE_SCOPED_COMMAND:'1'},encoding:'utf8',timeout:15000,
        });
        assert.equal(result.status,0,result.stdout+'\n'+result.stderr);
        assert.match(result.stdout,new RegExp('PASS '+mode));
    });
}
test('ordinary sessions use no extra password UI, grant timer or reauthentication endpoint',()=>{
    const root=process.env.STSYNC_PATCHED_TREE;
    const auth=fs.readFileSync(path.join(root,'src/stsync/pinned-authorization.mjs'),'utf8');
    const browser=fs.readFileSync(path.join(root,'public/scripts/stsync-page-replacement.js'),'utf8');
    const server=fs.readFileSync(path.join(root,'src/stsync/page-replacement.mjs'),'utf8');
    assert.equal(auth.includes('expireCapture'),false);
    assert.equal(auth.includes('scryptSync'),false);
    assert.equal(browser.includes('renewButton'),false);
    assert.equal(browser.includes('type="password"'),false);
    assert.equal(server.includes('/reauthenticate'),false);
    assert.ok(browser.includes("addEventListener('beforeunload'"));
    assert.ok(server.includes("req.headers['x-csrf-token']!==req.session.csrfToken"));
});
