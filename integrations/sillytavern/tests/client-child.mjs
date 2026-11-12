// Explicit DOM, browser-lifecycle and cookie/CSRF middleware doubles.
import path from 'node:path';
import {pathToFileURL} from 'node:url';
if (!process.env.STSYNC_PATCHED_TREE) throw Error('Missing actual patched tree');
const runtime=pathToFileURL(path.resolve(process.env.STSYNC_PATCHED_TREE)+'/');
const {createScopedBrowserParticipant}=await import(new URL('public/scripts/stsync-scoped-browser-participant.mjs',runtime));
const {createScopedCommandClient}=await import(new URL('public/scripts/stsync-scoped-command-client.js',runtime));
const {origin,identity,session,csrf}=JSON.parse(process.argv[2]);
globalThis.document={querySelectorAll(selector){return [{getAttribute(){return selector.includes('control-boot')?identity.bootId:identity.document;}}];}};
let frozen=false, revoked=false;
const receipt={};
const storage=scope=>{let proof;return {stop(){},abort(){revoked=true;},drain(){return proof={schema:1,scope,productionEligible:false,fullStateComplete:false,exportReady:false};},assertCompleted(r){if(revoked||r!==proof)throw Error('storage-revoked');}};};
let edited;
const browser=createScopedBrowserParticipant({
 inputFence:{freeze(){frozen=true;return receipt;},assertFrozen(){if(revoked)throw Error('input-revoked');return receipt;},accepts:r=>r===receipt&&!revoked,abort(){revoked=true;}},
 scheduler:{stop(){},async drain(){return {schema:1,status:'saved',scope:'server-save-only',unresolved:0};}},
 generation:{stop(){},async drain(){return {scope:'explicit-generation-children-only',productionEligible:false};}},
 edit:{freeze(){},async complete(){return edited={schema:1,status:'saved',scope:'message-edit-prerequisite',productionEligible:false,fullApplicationConsistency:false};},assertCompleted:r=>{if(r!==edited)throw Error('edit-receipt');},cancel(){}},editRoot:{},
 coreStorageParticipant:storage('fixed-core-storage-only'),browserCacheParticipant:storage('token-and-itemized-cache-only'),draftStorageParticipant:storage('composer-localStorage-only'),accountStorageParticipant:storage('account-storage-settings-only'),
 assertEventsReady(){},drainEvents:async()=>({schema:1,scope:'shared-core-events-only',productionEligible:false,fullStateComplete:false}),abortEvents(){},
 documentIdentity:document,currentDocument:()=>document,
});
const fetcher=(url,options={})=>fetch(origin+url,{...options,headers:{...options.headers,Origin:origin,'Sec-Fetch-Site':'same-origin','X-Fixture-Session':session}});
const client=createScopedCommandClient({browser,fetcher});
const cancellation=new AbortController();
try {const result=await client.run({signal:cancellation.signal});client.assertCurrent();process.send({ok:true,result,frozen});
 process.on('message',m=>{if(['revoke','cancel','expire'].includes(m)){if(m==='revoke')revoked=true;if(m==='cancel')cancellation.abort();if(m==='expire'){const end=performance.now()+5100;while(performance.now()<end){}}try{client.assertCurrent();process.send({revoked:false});}catch{process.send({revoked:true});}process.exit(0);}});
}catch(e){process.send({ok:false,error:e.message});process.exit(1);}
