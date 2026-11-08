// Install actual staged message edit functions in the actual Generate VM.
// Only DOM rendering is doubled. HTTP/cache functions and shared event source are retained.
import fs from 'node:fs';
import vm from 'node:vm';
import assert from 'node:assert/strict';
const tree=process.env.STSYNC_PATCHED_TREE;
const read=name=>fs.readFileSync(`${tree}/${name}`,'utf8');
function fn(source,name) {
 const start=source.search(new RegExp('(?:export )?(?:async )?function '+name+'\\('));
 assert(start>=0,name);const tail=source.slice(start),end=tail.search(/^}/m);assert(end>=0,name);
 return tail.slice(0,end+1).replace(/^export /,'');
}
export function installJointEdit(h,{messageId=0}={}) {
 const c=h.c,nodes={};let text='edited actual message';
 const node=key=>nodes[key]??=({length:key==='.mes_reasoning_edit_done:visible'?0:1,0:{},closest:node,find:node,
  attr:()=>String(messageId),val:()=>text,text:()=>'',prop(){return this;},empty(){return this;},css(){return this;},append(){return this;}});
 Object.assign(c,{this_edit_mes_id:messageId,this_edit_mes_chname:'Character',div:node('root'),
  extractMessageBias:()=>'',removeMacros:value=>value,ensureSwipes:()=>{},system_message_types:{NARRATOR:'narrator'},
  messageFormatting:value=>value,appendMediaToMessage:()=>{},addCopyToCodeBlocks:()=>{},
  completeReasoningEdit:()=>{throw Error('No reasoning editor in this DOM fixture');}});
 const script=read('public/script.js');
 const code=[...(c.editCompletionGate ? [] : [read('public/scripts/sync-edit-completion.js').replace('export const','const')]),
  read('public/scripts/stsync-save-scheduler.js').replace('export const','const'),
  ...['createMessageEditCompletionCandidate','updateMessage','messageEditDoneImpl'].map(name=>fn(script,name)),
  'coreSaveScheduler.enable({epoch:1,currentEpoch:()=>1}); globalThis.scheduler=coreSaveScheduler; globalThis.editCandidate=createMessageEditCompletionCandidate(); globalThis.editGate=editCompletionGate;'].join('\n');
 vm.runInContext(code,c);
 return {candidate:c.editCandidate,scheduler:c.scheduler,gate:c.editGate,root:c.div,changeBuffer:value=>{text=value;}};
}
