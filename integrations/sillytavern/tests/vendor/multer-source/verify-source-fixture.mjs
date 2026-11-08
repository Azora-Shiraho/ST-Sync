// SPDX-License-Identifier: AGPL-3.0-only
// Read-only verification; does not install packages or execute their code.
import fs from 'node:fs';
import path from 'node:path';
import {createHash} from 'node:crypto';
import {createRequire,isBuiltin} from 'node:module';
import {fileURLToPath} from 'node:url';
const here=path.dirname(fileURLToPath(import.meta.url));
export function verifySourceFixture(root=path.join(here,'source-fixture'),manifest=JSON.parse(fs.readFileSync(path.join(here,'source-manifest.json')))) {
 root=path.resolve(root);
 if(fs.realpathSync(root)!==root||!fs.lstatSync(root).isDirectory())throw Error('Fixture root or ancestor is a symlink');
 function safeRelative(value){return typeof value==='string'&&value.startsWith('node_modules/')&&!value.includes('\\')&&value.split('/').every(part=>part!=='.'&&part!=='..'&&/^[A-Za-z0-9_.-]+$/.test(part));}
 const paths=new Set();
 for(const entry of manifest.files){if(!safeRelative(entry.path)||paths.has(entry.path))throw Error('Unsafe or duplicate manifest path: '+entry.path);paths.add(entry.path);}
 for(const rel of Object.keys(manifest.packages))if(!safeRelative(rel))throw Error('Unsafe package path: '+rel);
 const cache=createRequire(import.meta.url).cache;
 for(const key of Object.keys(cache))if(key.startsWith(root+path.sep))throw Error('Fixture dependency cache must be cold: '+key);
 const expected=new Map(manifest.files.map(f=>[f.path,f]));const edges=[];
 function walk(dir){for(const entry of fs.readdirSync(dir,{withFileTypes:true})){const p=path.join(dir,entry.name);if(entry.isSymbolicLink())throw Error('Symlink forbidden: '+p);if(entry.isDirectory())walk(p);else if(!entry.isFile()||!expected.has(path.relative(root,p).split(path.sep).join('/')))throw Error('Unlisted fixture file: '+p);}}
 walk(root);
 for(const [rel,item] of expected){const p=path.join(root,rel);if(!p.startsWith(root+path.sep)||!fs.lstatSync(p).isFile())throw Error('Invalid source file: '+rel);const data=fs.readFileSync(p);const sha=createHash('sha256').update(data).digest('hex');const blob=createHash('sha1').update(Buffer.from(`blob ${data.length}\0`)).update(data).digest('hex');if(sha!==item.sha256||blob!==item.gitBlob||data.length!==item.bytes)throw Error('Source identity mismatch: '+rel);}
 const packages=manifest.packages;
 for(const [rel,pkg] of Object.entries(packages)){
  const location=path.join(root,rel,'package.json');const actual=JSON.parse(fs.readFileSync(location));if(actual.name!==pkg.name||actual.version!==pkg.version||actual.version!==pkg.npmLock.version)throw Error('Package identity mismatch: '+rel);
  const req=createRequire(location);
  for(const name of Object.keys(actual.dependencies||{})){const resolved=req.resolve(name+'/package.json');const target=path.relative(root,path.dirname(resolved)).split(path.sep).join('/');if(!packages[target]||!expected.has(target+'/package.json'))throw Error('Untracked dependency: '+name);edges.push({from:rel,request:name,to:target,version:packages[target].version});}
 }
 const requires=[];
 for(const rel of expected.keys())if(rel.endsWith('.js')){
  const filename=path.join(root,rel),source=fs.readFileSync(filename,'utf8'),req=createRequire(filename);
  // This source-specific audit uses reviewed literal CommonJS imports, not a general JS parser.
  for(const match of source.matchAll(/\brequire\s*\(([^)]*)\)/g)){
   const literal=/^\s*(['"])([^'"\n]+)\1\s*$/.exec(match[1]);if(!literal)throw Error('Nonliteral require needs review: '+rel);
   const request=literal[2];if(isBuiltin(request)){requires.push({from:rel,request,builtin:true});continue;}
   const resolved=req.resolve(request);const target=path.relative(root,resolved).split(path.sep).join('/');if(!expected.has(target)||fs.realpathSync(resolved)!==resolved)throw Error('Require escaped verified fixture: '+rel+' -> '+request);requires.push({from:rel,request,to:target});
  }
 }
 return {kind:manifest.kind,npmArchiveIntegrityVerified:false,productionEligible:false,node:process.version,files:expected.size,packages:Object.keys(packages).length,dependencyEdges:edges,requireEdges:requires};
}
if(process.argv[1]&&path.resolve(process.argv[1])===fileURLToPath(import.meta.url))console.log(JSON.stringify(verifySourceFixture(),null,2));
