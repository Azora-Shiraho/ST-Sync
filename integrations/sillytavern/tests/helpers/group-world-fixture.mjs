import vm from 'node:vm';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import assert from 'node:assert/strict';
export const deferred = () => { let resolve, reject; const promise = new Promise((a,b)=>{resolve=a;reject=b;});return {promise,resolve,reject}; };
export const tick = () => new Promise(resolve => setImmediate(resolve));
/** Complete real module with declared Express, atomic-write, sanitizer/util doubles. */
export async function groupWorldFixture(t, { name='groups', enabled=true, tree=process.env.STSYNC_PATCHED_TREE }={}) {
    if (!tree) throw new Error('STSYNC_PATCHED_TREE required');
    const root=fs.mkdtempSync(path.join(os.tmpdir(),'group-world-'));
    t.after(()=>fs.rmSync(root,{recursive:true,force:true}));
    const directories={root};
    for(const key of ['groups','groupChats','worlds','backups','uploads']) { directories[key]=path.join(root,key);fs.mkdirSync(directories[key]); }
    const routes=new Map(), writes=[]; let atomicHook=async()=>{}, unlinkHook=()=>{}, syncHook=()=>{}, copyHook=async()=>{}, mkdirHook=async()=>{};
    // Facade doubles preserve real fs except explicit fault/delay hooks; global fs is untouched.
    const promises={...fs.promises,copyFile:async(...args)=>{await copyHook(...args);return fs.promises.copyFile(...args);},mkdir:async(...args)=>{await mkdirHook(...args);return fs.promises.mkdir(...args);}};
    const filesystem={...fs,promises,unlinkSync(file){unlinkHook(file);fs.unlinkSync(file);}};
    const context=vm.createContext({console:{log(){},info(){},warn(){},error(){}}});
    const deps={
        'node:fs':{default:filesystem,promises}, 'node:path':{default:path},
        express:{default:{Router:()=>({post:(route,...handlers)=>routes.set(route,handlers.at(-1))})}},
        'sanitize-filename':{default:value=>String(value).replace(/[\\/]/g,'')},
        'write-file-atomic':{sync:(file,data)=>{syncHook(file,data);fs.writeFileSync(file,data);writes.push(file);},default:async(file,data)=>{await atomicHook(file,data);await fs.promises.writeFile(file,data);writes.push(file);}},
        '../util.js':{color:{yellow:String,red:String,green:String,cyan:String},tryParse:value=>{try{return JSON.parse(value);}catch{return null;}}},
        '../middleware/validateFileName.js':{getFileNameValidationFunction:()=>()=>{}},
        lodash:{default:{isObjectLike:value=>value!==null && typeof value==='object'}},
    };
    const module=new vm.SourceTextModule(fs.readFileSync(path.join(tree,'src/endpoints',name+'.js'),'utf8'),{context});
    let helper;
    await module.link(async spec=>{
        if(spec==='../stsync/group-world-drain.js') {
            helper=new vm.SourceTextModule(fs.readFileSync(path.join(tree,'src/stsync/group-world-drain.js'),'utf8'),{context});
            await helper.link(()=>{throw new Error('Unexpected helper dependency');});return helper;
        }
        const values=deps[spec];assert.ok(values,spec);
        return new vm.SyntheticModule(Object.keys(values),function(){for(const [k,v] of Object.entries(values))this.setExport(k,v);},{context});
    });
    await module.evaluate();
    const ns=module.namespace, enable=name==='groups'?ns.enableGroupWriteLifecycle:ns.enableWorldInfoWriteLifecycle;
    const control=enabled?enable():null;
    const request=(body={},extra={})=>({body,user:{directories},...extra});
    const response=()=>({statusCode:200,body:undefined,sent:false,status(code){this.statusCode=code;return this;},send(data){this.body=data;this.sent=true;return this;},sendStatus(code){this.statusCode=code;this.sent=true;return this;}});
    const invoke=async(route,body={},extra={})=>{const res=response();await routes.get(route)(request(body,extra),res);return res;};
    const seed=()=>{fs.writeFileSync(path.join(directories.groups,'g.json'),JSON.stringify({id:'g',chat_id:'c',chats:['c','d'],chat_metadata:{x:1}}));for(const id of ['c','d'])fs.writeFileSync(path.join(directories.groupChats,id+'.jsonl'),'{"mes":"hello"}');};
    return {root,directories,routes,writes,ns,enable,control,request,response,invoke,seed,helper:helper.namespace,
        atomicHook:fn=>atomicHook=fn,unlinkHook:fn=>unlinkHook=fn,syncHook:fn=>syncHook=fn,copyHook:fn=>copyHook=fn,mkdirHook:fn=>mkdirHook=fn};
}
