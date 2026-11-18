import test from 'node:test';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {fileURLToPath} from 'node:url';
import fs from 'node:fs';
import path from 'node:path';

for(const mode of ['single-user','single-user-mutation','success','same-document-reauth','unsupported']) {
    test('fixed actual user middleware and pinned storage: '+mode,()=>{
        const result=spawnSync(process.execPath,[fileURLToPath(new URL('./auth-worker.mjs',import.meta.url)),mode],{
            env:{...process.env,STSYNC_OFFLINE_SCOPED_COMMAND:'1'},encoding:'utf8',timeout:15000,
        });
        assert.equal(result.status,0,result.stdout+'\n'+result.stderr);
        assert.match(result.stdout,new RegExp('PASS '+mode));
    });
}
test('server-selected single-user mode removes only the redundant password UI',()=>{
    const root=process.env.STSYNC_PATCHED_TREE;
    const page=fs.readFileSync(path.join(root,'src/stsync/page-fence.mjs'),'utf8');
    const browser=fs.readFileSync(path.join(root,'public/scripts/stsync-page-replacement.js'),'utf8');
    assert.ok(page.includes('content="${pinnedAuthorization.accountMode}"'));
    assert.ok(browser.includes("if(document.querySelector('meta[name=\"stsync-account-mode\"]')?.content!=='single'){"));
    assert.ok(browser.indexOf("if(document.querySelector('meta[name=\"stsync-account-mode\"]')")<browser.indexOf("const renewButton="));
    assert.ok(browser.includes("credentials:'same-origin'"));
    assert.ok(browser.includes('body:JSON.stringify({page,password})'));
    assert.ok(browser.includes("addEventListener('beforeunload'"));
});
