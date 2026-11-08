import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import vm from 'node:vm';
const base = process.env.STSYNC_PATCHED_TREE;
if (!base) throw new Error('STSYNC_PATCHED_TREE required');
const main = await fs.readFile(base+'/public/script.js','utf8');
const extract=(s,a,b='\n/**')=>{let i=s.indexOf(a),j=s.indexOf(b,i);assert(i>=0&&j>i,a);return s.slice(i,j).replace(/^export /gm,'');};
const ownership=await fs.readFile(base+'/public/scripts/stsync-generation-ownership.js','utf8');
const ownCode=extract(ownership,'export function createGenerationOwnership()', '// Only the offline');
const code=[ownCode, extract(main,'const normalGenerationContexts', '\n/**'),extract(main,'export async function Generate(','//MARK: Generate() ends'),extract(main,'export async function sendMessageAsUser('),extract(main,'export async function saveReply(','\nexport async function saveGenerationStatisticsForSync'),extract(main,'export async function saveGenerationStatisticsForSync(','\nexport function ensureSwipes'),extract(main,'function showStopButton(','\nclass StreamingProcessor'),extract(main,'function unblockGeneration(','\nexport function getNextMessageId'),extract(main,'export function activateSendButtons(')].join('\n');
const noop=()=>{};const identity=x=>x;
function setup(overrides={}) {
 const calls=[]; let input='hello', display='none';
 const c={console:{log:noop,debug:noop,trace:noop,error:noop},setTimeout,clearTimeout,structuredClone,AbortController,Date,
 // Explicit composer-clear double for isolated generation tests; joint fixture replaces it with actual Ross binding.
 clearComposerForAcceptedGeneration(){c.$('#send_textarea').val('');},
 isOfflineGenerationStartup:()=>true,requireSupportedNormalGeneration:noop,freezeCoreGenerationContext:noop,
 event_types:Object.fromEntries(['GENERATION_STARTED','GENERATION_AFTER_COMMANDS','MESSAGE_SENT','USER_MESSAGE_RENDERED','MESSAGE_RECEIVED','CHARACTER_MESSAGE_RENDERED','GENERATE_BEFORE_COMBINE_PROMPTS','GENERATE_AFTER_COMBINE_PROMPTS','GENERATE_AFTER_DATA','GENERATION_ENDED','ITEMIZED_PROMPTS_SAVED'].map(x=>[x,x])),
 eventSource:{emit:async(event,...args)=>{calls.push(['event',event,...args]);}},requireOwnedReady:noop,emitOwned:(bus,event,args)=>bus.emit(event,...args),
 world_info:{},selected_world_info:[],metadata_keys:{interval:"note_interval"},chat:[],chat_metadata:{},characters:[{avatar:'char.png'}],this_chid:0,selected_group:null,is_group_generating:false,streamingProcessor:null,is_send_press:false,online_status:'online',main_api:'textgenerationwebui',textgen_settings:{streaming:false},
 power_user:{auto_continue:{enabled:false},instruct:{enabled:false},sysprompt:{enabled:false},context:{},personas:{},trim_spaces:true},
 name1:'User',name2:'Character',user_avatar:'user.png',generation_started:null,abortController:null,
 getCurrentChatId:()=> 'chat',hasPendingFileAttachment:()=>false,ToolManager:{isToolCallingSupported:()=>false,canPerformToolCalls:()=>false,RECURSE_LIMIT:10},
 $:()=>({val(value){if(value===undefined)return input;input=value;return this;},0:{dispatchEvent:noop},css(value){if(typeof value==='object')display=value.display;return display;}}),Event:class{},document:{body:{dataset:{}}},
 setGenerationProgress:noop,unshallowCharacter:async()=>{},isHordeGenerationNotAllowed:()=>false,pingServer:async()=>true,hideSwipeButtons:noop,deactivateSendButtons:noop,
 getBiasStrings:()=>({messageBias:'',promptBias:'',isUserPromptBias:false}),getRegexedString:identity,regex_placement:{USER_INPUT:1,REASONING:2,AI_OUTPUT:3},getMessageTimeStamp:()=>1,substituteParams:identity,populateFileAttachment:async()=>{},
 statMesProcess:async(message,type,chars,id,old,options)=>{calls.push(['stats',type,options]);},saveChatConditional:async(options)=>{calls.push(['save',options]);return{schema:1,scope:'server-save-only',status:'saved'};},saveChatConditionalImpl:async(options)=>{calls.push(['save',options]);return{schema:1,scope:'server-save-only',status:'saved'};},addOneMessage:noop,
 getCharacterCardFields:()=>({description:'description',personality:'',persona:'',scenario:'',mesExamples:'',system:'',jailbreak:'',charDepthPrompt:'',creatorNotes:''}),removeDepthPrompts:noop,getGroupDepthPrompts:()=>[],getExtensionPromptRoleByName:()=>0,setExtensionPrompt:noop,inject_ids:{DEPTH_PROMPT:'depth',QUIET_PROMPT:'quiet',STORY_STRING:'story'},extension_prompt_types:{IN_CHAT:1,IN_PROMPT:2,BEFORE_PROMPT:0,NONE:3},extension_settings:{note:{allowWIScan:false}},depth_prompt_depth_default:0,depth_prompt_role_default:0,
 appendFileContent:async(m,text)=>text,PromptReasoning:class{addToMessage(m){return m}isLimitReached(){return false}},getMaxPromptTokens:()=>2048,getGuidanceScale:()=>null,parseMesExamples:()=>[],setFloatingPrompt:noop,
 world_info_include_names:false,GENERATION_TYPE_TRIGGERS:['normal'],getWorldInfoPrompt:async()=>({worldInfoString:'',worldInfoBefore:'',worldInfoAfter:'',worldInfoExamples:[],worldInfoDepth:[],outletEntries:{}}),flushWIInjections:noop,addPersonaDescriptionExtensionPrompt:noop,getExtensionPrompt:async()=>'',persona_description_positions:{IN_PROMPT:0},renderStoryString:()=>'',doChatInject:async()=>[],formatMessageHistoryItem:m=>m.mes+'\n',force_output_sequence:{},addChatsPreamble:identity,addChatsSeparator:identity,getTokenCountAsync:async()=>1,setInContextMessages:n=>{c.chat_metadata.lastInContextMessageId=Math.max(0,c.chat.length-n)},nai_settings:{preamble:''},amount_gen:20,
 getTextGenGenerationData:async prompt=>({prompt}),getNextMessageId:()=>c.chat.length,getAllExtensionPrompts:async()=>'',extension_prompts:{},getFriendlyTokenizerName:()=>({tokenizerName:'mock-tokenizer'}),getPresetManager:()=>null,itemizedPrompts:[],isStreamingEnabled:()=>false,
 sendGenerationRequest:async()=>({choices:[{text:'reply'}]}),extractMessageFromData:d=>d.choices[0].text,extractTitleFromData:()=>'',extractReasoningFromData:()=>'',extractImagesFromData:()=>[],extractReasoningSignatureFromData:()=>null,extractMultiSwipes:()=>[],cleanUpMessage:({getMessage})=>getMessage,getGeneratingApi:()=> 'textgenerationwebui',getGeneratingModel:()=> 'mock-model',processImageAttachment:async()=>{},parseAndSaveLogprobs:noop,playMessageSound:noop,showSwipeButtons:noop,flushEphemeralStoppingStrings:noop,
 saveTokenCache:async options=>{calls.push(['tokens',options]);},saveItemizedPrompts:async(id,options)=>{calls.push(['prompts',id,options]);},...overrides};
 vm.createContext(c);vm.runInContext(code+'\nvar authority=createGenerationOwnership(); var generationOwnership=authority.access; var runSupportedNormalGeneration=operation=>authority.controller.run(operation);',c);
 return {c,calls,run:()=>c.generateNormalForSync()};
}
const stats=await fs.readFile(base+'/public/scripts/stats.js','utf8');
const tokens=await fs.readFile(base+'/public/scripts/tokenizers.js','utf8');
const prompts=await fs.readFile(base+'/public/scripts/itemized-prompts.js','utf8');
const strictCode=[extract(main,'export async function saveCoreEventChat('),extract(main,'export async function sendGenerationRequest('),extract(main,'export function getGenerateUrl('),extract(main,'export function extractMessageFromData('),extract(main,'function extractImagesFromData('),extract(main,'export async function saveChat('),extract(main,'export function coreSaveContext()'),extract(main,'export async function saveChatConditional('),extract(stats,'async function getStats('),extract(stats,'function calculateGenTime('),extract(stats,'async function updateStats('),extract(stats,'function countWords('),extract(stats,'async function statMesProcess(','\nexport function initStats'),extract(tokens,'export async function saveTokenCache(','\nasync function resetTokenCache'),extract(prompts,'export async function saveItemizedPrompts('),'var charStats={};'].join('\n');
function strictSetup(options={}) {
 const requests=[],stores=[];
 const h=setup();const c=h.c;c.characters[0].chat='chat';
 Object.assign(c,{getRequestHeaders:()=>({}),compressRequest:async x=>x,neutralCharacterName:'Neutral',coreSaveScheduler:{active:false,ordinary:noop},cancelDebouncedChatSave:noop,isChatSaving:false,DEFAULT_SAVE_EDIT_TIMEOUT:1,waitUntilCondition:async pred=>{if(!pred())throw Error('busy');},syncSaveResult:(strict,status,reason)=>({schema:1,scope:'server-save-only',status,reason}),isCoreProfileEmitter:()=>true,requireCoreProfileReady:noop,isAudited:()=>false,
 tokenCache:{},objectStore:{setItem:async(...args)=>{stores.push(['tokens',...args]);await options.tokenStore?.();return args[1];}},promptStorage:{setItem:async(...args)=>{stores.push(['prompts',...args]);await options.promptStore?.();return args[1];}},
 fetch:async(url,req)=>{requests.push([url,req]);await options.request?.(url,req,c);if(url==='/api/backends/text-completions/generate')return{ok:options.generationHttp??true,json:async()=>options.generationBody??{choices:[{text:'reply'}]}};if(url==='/api/stats/get')return {ok:true,json:async()=>({'char.png':{total_gen_time:0,user_word_count:0,non_user_word_count:0,non_user_msg_count:0,user_msg_count:0,total_swipe_count:0,date_first_chat:1}})};if(url==='/api/stats/update')return{status:options.statsStatus??200};if(url==='/api/settings/save')return{ok:true,json:async()=>({result:'ok'})};if(url==='/api/chats/save')return{ok:options.chatHttp??true,json:async()=>options.chatBody??{ok:true}};throw Error('unexpected request '+url);},
 });
 // Explicit pass-through writer doubles for legacy isolated persistence tests.
 // The joint fixture replaces these with the real private storage module.
 c.tokenCacheWriter={setItem:(...args)=>c.objectStore.setItem(...args)};c.tokenCacheLifecycle={closed:false};
 c.promptWriter={setItem:(...args)=>c.promptStorage.setItem(...args)};c.itemizedPromptsLifecycle={closed:false};
 vm.runInContext(strictCode,c);return {...h,requests,stores};
}

export { setup, strictSetup, code, strictCode };
