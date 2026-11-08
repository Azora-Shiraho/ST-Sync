'use strict';
// Run with node --experimental-vm-modules --test THIS.
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { linkModules, resolve } = require('./verify-candidate-esm-linkage.cjs');
const { checkFixedBinding } = require('./check-fixed-binding-scope.cjs');
const sources = entries => new Map(Object.entries(entries).map(([name, source]) => ['public/' + name, source]));
const link = (entries, contracts = [], classic = []) => linkModules(sources(entries), ['public/a.js'], contracts, classic);

test('actual V8 links default, named and reexport dependencies without evaluating any body', async () => {
    const result = await link({
        'a.js': "import value, { name } from './b.js'; export { name }; throw new Error('MUST NOT EXECUTE');",
        'b.js': "export { default, name } from './c.js';",
        'c.js': "export default 1; export const name = globalThis.MISSING();",
    });
    assert.equal(result.linkedModuleCount, 3);
    assert.equal(result.runtimeExecuted, false);
    assert.equal(result.bindingValuesInitialized, false);
});
test('missing named export is rejected', async () => {
    await assert.rejects(link({ 'a.js': "import { missing } from './b.js';", 'b.js': 'export const present=1;' }), /does not provide an export named 'missing'/);
});
test('missing default export is rejected', async () => {
    await assert.rejects(link({ 'a.js': "import missing from './b.js';", 'b.js': 'export const present=1;' }), /does not provide an export named 'default'/);
});
test('missing transitive reexport is rejected', async () => {
    await assert.rejects(link({ 'a.js': "export { missing } from './b.js';", 'b.js': 'export const present=1;' }), /does not provide an export named 'missing'/);
});
test('ambiguous star export fails when imported', async () => {
    await assert.rejects(link({
        'a.js': "import { shared } from './b.js';",
        'b.js': "export * from './c.js'; export * from './d.js';",
        'c.js': 'export const shared=1;', 'd.js': 'export const shared=2;',
    }), /conflicting star exports/);
});
test('cyclic link succeeds but deliberately does not prove initialization safety', async () => {
    const r = await link({ 'a.js': "import { b } from './b.js'; export const a=b;", 'b.js': "import { a } from './a.js'; export const b=a;" });
    assert.deepEqual(r.cycles, [['public/a.js', 'public/b.js']]);
    assert.equal(r.bindingValuesInitialized, false);
});
test('literal dynamic targets also link even if unreachable at runtime', async () => {
    await assert.rejects(link({
        'a.js': "if(false) import('./b.js');",
        'b.js': "import { missing } from './c.js';", 'c.js': 'export const present=1;',
    }), /does not provide an export named 'missing'/);
});
test('unlisted dynamic target and unsafe paths fail closed', async () => {
    await assert.rejects(link({ 'a.js': "import('./missing.js');" }), /Unlisted module/);
    assert.throws(() => resolve('public/a.js', '../private.js'), /escapes/);
    assert.throws(() => resolve('public/a.js', './x.js?escape'), /Unsafe/);
});
test('synthetic packages are explicit, scoped and never evaluated', async () => {
    const contracts = [{ from: 'public/a.js', specifier: 'pkg', kind: 'static', exports: ['default'] }];
    const r = await link({ 'a.js': "import p from 'pkg'; p();" }, contracts);
    assert.equal(r.syntheticPackageBoundaries.length, 1);
    await assert.rejects(link({ 'a.js': "import { surprise } from 'pkg';" }, contracts), /does not provide an export named 'surprise'/);
    await assert.rejects(link({ 'a.js': "import p from 'other';" }, contracts), /Unapproved package boundary/);
    await assert.rejects(link({ 'a.js': 'export const x=1;' }, contracts), /unused contract/);
    await assert.rejects(link({ 'a.js': "import './b.js';", 'b.js': "import p from 'pkg';" }, contracts), /Unapproved package boundary/);
});
test('classic scripts are parsed as scripts, never turned into modules or evaluated', async () => {
    const r = await link({ 'a.js': 'export const x=1;', 'classic.js': "throw Error('MUST NOT EXECUTE');" }, [], ['public/classic.js']);
    assert.equal(r.classicScripts[0].executed, false);
    await assert.rejects(link({ 'a.js': "import './classic.js';", 'classic.js': '' }, [], ['public/classic.js']), /Classic script used as ESM/);
    await assert.rejects(link({ 'a.js': '', 'classic.js': 'export const bad=1;' }, [], ['public/classic.js']), /Unexpected token/);
});
test('computed imports stay explicitly unproven', async () => {
    const r = await link({ 'a.js': 'const target="x"; import(target);' });
    assert.equal(r.computedDynamicImports.length, 1);
    assert.equal(r.runtimeClosureComplete, false);
});
test('fixed binding check rejects a missing lexical import without accepting test globals', () => {
    const source = "import { accountStorageParticipant } from './account.js'; export function createOfflineBrowserBindings({inputFence}) { const captured=document; return Object.freeze({inputFence, accountStorageParticipant, currentDocument:()=>captured}); }";
    assert.equal(checkFixedBinding(source).moduleBindingsReferenced.includes('accountStorageParticipant'), true);
    assert.throws(() => checkFixedBinding(source.replace("import { accountStorageParticipant } from './account.js';", '')), /Undeclared.*accountStorageParticipant/);
});
test('fixed binding scope respects block and nested arrow boundaries, rejects unknown syntax', () => {
    assert.throws(() => checkFixedBinding('export function createOfflineBrowserBindings(){ if(true){ const hidden=1; } return hidden; }'), /Undeclared.*hidden/);
    assert.throws(() => checkFixedBinding('export function createOfflineBrowserBindings(){ const f=(hidden)=>hidden; return hidden; }'), /Undeclared.*hidden/);
    assert.throws(() => checkFixedBinding('export function createOfflineBrowserBindings(){ while(true){} }'), /Unsupported/);
});
test('actual candidate fixed binding and missing-import mutation', { skip: !process.env.STSYNC_PATCHED_TREE }, () => {
    const source = fs.readFileSync(path.join(process.env.STSYNC_PATCHED_TREE, 'public/script.js'), 'utf8');
    checkFixedBinding(source);
    const { loadParser } = require('./verify-browser-source-graph.cjs');
    const ast = loadParser().parse(source, { ecmaVersion: 'latest', sourceType: 'module' });
    const declaration = ast.body.find(n => n.type === 'ImportDeclaration' && n.specifiers.some(s => s.local.name === 'accountStorageParticipant'));
    assert.ok(declaration, 'actual candidate must import accountStorageParticipant');
    const replacement = declaration.specifiers.filter(s => s.local.name !== 'accountStorageParticipant').map(s => s.imported.name).join(', ');
    const mutated = source.slice(0, declaration.start) + `import { ${replacement} } from ${JSON.stringify(declaration.source.value)};` + source.slice(declaration.end);
    assert.throws(() => checkFixedBinding(mutated), /Undeclared.*accountStorageParticipant/);
});
