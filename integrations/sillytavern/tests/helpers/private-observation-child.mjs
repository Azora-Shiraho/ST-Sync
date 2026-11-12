// Real Node inherited IPC; explicit application participant doubles only.
import {pathToFileURL} from 'node:url';
import path from 'node:path';
const {createPinnedPrivateCommandHost}=await import(pathToFileURL(path.join(process.env.STSYNC_PATCHED_TREE,'src/stsync/pinned-scoped-command.mjs')));
let live=true;
const proof={};
const host=createPinnedPrivateCommandHost({
 channel:process,randomToken:()=> 'H'.repeat(43),
 pageFence:{closeAdmission(){live=false;},controlDocument(){return {user:'synthetic-user'};}},
 server:{async stopAndDrain(){live=false;}},
 command:{begin(){return {result:Promise.resolve(proof),accepts:r=>live&&r===proof,cancel(){live=false;}};}}
});
host.register({},'<meta name="stsync-page-ticket" content="'+'D'.repeat(43)+'">');
process.on('disconnect',()=>process.exit(0));
