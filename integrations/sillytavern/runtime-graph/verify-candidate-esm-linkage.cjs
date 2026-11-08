#!/usr/bin/env node
'use strict';
// Real V8 ESM instantiation only. Never evaluate target code or load a package.
// Usage: node --experimental-vm-modules THIS UPSTREAM CANDIDATE BASELINE MANIFEST [NEW_REPORT]
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const vm = require('node:vm');
const sourceGraph = require('./verify-browser-source-graph.cjs');
const overlay = require('./verify-candidate-overlay-graph.cjs');
const boundaries = require('./esm-package-boundaries.json');
const { checkFixedBinding } = require('./check-fixed-binding-scope.cjs');
const sha256 = bytes => crypto.createHash('sha256').update(bytes).digest('hex');
const edgeKey = edge => JSON.stringify([edge.from, edge.kind, edge.specifier]);

function resolve(from, specifier) {
    if (typeof specifier !== 'string' || /[\\\x00-\x1f\x7f:?#%]/.test(specifier) || specifier.startsWith('//')) {
        throw new Error(`Unsafe module specifier: ${specifier}`);
    }
    if (!specifier.startsWith('.') && !specifier.startsWith('/')) return null;
    const name = specifier.startsWith('/') ? 'public' + specifier
        : path.posix.normalize(path.posix.join(path.posix.dirname(from), specifier));
    if (!name.startsWith('public/')) throw new Error(`Module escapes public tree: ${specifier}`);
    return name;
}

function cyclesOf(names, edges) {
    const adjacency = new Map(names.map(name => [name, []]));
    for (const edge of edges) if (edge.kind === 'static' && edge.resolved) adjacency.get(edge.from)?.push(edge.resolved);
    let next = 0;
    const indices = new Map(), low = new Map(), stack = [], active = new Set(), cycles = [];
    function visit(name) {
        indices.set(name, next); low.set(name, next++); stack.push(name); active.add(name);
        for (const child of adjacency.get(name) || []) {
            if (!indices.has(child)) { visit(child); low.set(name, Math.min(low.get(name), low.get(child))); }
            else if (active.has(child)) low.set(name, Math.min(low.get(name), indices.get(child)));
        }
        if (indices.get(name) === low.get(name)) {
            const group = [];
            let current;
            do { current = stack.pop(); active.delete(current); group.push(current); } while (current !== name);
            if (group.length > 1 || adjacency.get(name)?.includes(name)) cycles.push(group.sort());
        }
    }
    for (const name of names) if (!indices.has(name)) visit(name);
    return cycles.sort((a, b) => a[0].localeCompare(b[0], 'en'));
}

async function linkModules(sources, roots, contracts = [], classicRoots = []) {
    if (typeof vm.SourceTextModule !== 'function') throw new Error('Use Node with --experimental-vm-modules; no fallback or installation');
    const parser = sourceGraph.loadParser();
    const context = vm.createContext(Object.create(null), { codeGeneration: { strings: false, wasm: false } });
    const modules = new Map(), edges = [], computed = [], used = new Set();
    const contractsByKey = new Map();
    for (const row of contracts) {
        const key = edgeKey(row);
        if (contractsByKey.has(key)) throw new Error('Duplicate package boundary');
        if (!['static', 'dynamic-literal'].includes(row.kind)
            || (row.exports !== null && (!Array.isArray(row.exports) || new Set(row.exports).size !== row.exports.length))) {
            throw new Error('Invalid package boundary');
        }
        contractsByKey.set(key, row);
    }
    const queue = [...roots];
    while (queue.length) {
        const name = queue.shift();
        if (modules.has(name)) continue;
        if (classicRoots.includes(name)) throw new Error(`Classic script used as ESM: ${name}`);
        if (!sources.has(name)) throw new Error(`Unlisted module: ${name}`);
        const text = sources.get(name);
        modules.set(name, new vm.SourceTextModule(text, { context, identifier: name,
            importModuleDynamically() { throw new Error('Target evaluation forbidden'); } }));
        for (const record of sourceGraph.astImports(parser, text, name)) {
            if (record.kind === 'dynamic-computed') { computed.push(record); continue; }
            const resolved = resolve(name, record.specifier);
            edges.push({ ...record, resolved });
            if (resolved) queue.push(resolved);
            else {
                const key = edgeKey(record), contract = contractsByKey.get(key);
                if (!contract) throw new Error(`Unapproved package boundary: ${key}`);
                if (record.kind === 'static' && contract.exports === null) throw new Error('Static package boundary has no contract');
                used.add(key);
            }
        }
    }
    if (used.size !== contractsByKey.size) throw new Error('Package boundary set changed or unused contract');
    const synthetic = new Map();
    function linker(specifier, referencing) {
        const target = resolve(referencing.identifier, specifier);
        if (target) {
            if (!modules.has(target)) throw new Error(`Unlisted module: ${target}`);
            return modules.get(target);
        }
        const key = edgeKey({ from: referencing.identifier, kind: 'static', specifier });
        const contract = contractsByKey.get(key);
        if (!contract || contract.exports === null) throw new Error(`Unapproved static package: ${key}`);
        if (!synthetic.has(key)) synthetic.set(key, new vm.SyntheticModule(contract.exports,
            function () { throw new Error('Synthetic package evaluation forbidden'); }, { context, identifier: 'boundary:' + key }));
        return synthetic.get(key);
    }
    // Sequential roots avoid asynchronous recursive-link races; V8 handles cycles.
    for (const module of modules.values()) if (module.status === 'unlinked') await module.link(linker);
    if ([...modules.values(), ...synthetic.values()].some(module => module.status !== 'linked')) {
        throw new Error('Expected linked-only modules; target must never be evaluated');
    }
    const classic = classicRoots.map(name => {
        if (!sources.has(name)) throw new Error(`Missing classic script: ${name}`);
        new vm.Script(sources.get(name), { filename: name });
        return { path: name, syntaxParsed: true, executed: false };
    });
    return {
        linkedModules: [...modules.keys()].sort(), linkedModuleCount: modules.size,
        linkedStaticEdges: edges.filter(edge => edge.kind === 'static').length,
        literalDynamicTargets: [...new Set(edges.filter(edge => edge.kind === 'dynamic-literal' && edge.resolved).map(edge => edge.resolved))].sort(),
        cycles: cyclesOf([...modules.keys()], edges), classicScripts: classic,
        syntheticPackageBoundaries: contracts.filter(row => row.kind === 'static'),
        excludedDynamicPackageTargets: contracts.filter(row => row.kind === 'dynamic-literal'),
        computedDynamicImports: computed,
        moduleStatuses: { real: 'linked', synthetic: 'linked' },
        runtimeExecuted: false, bindingValuesInitialized: false, runtimeClosureComplete: false,
        productionEnabled: false,
    };
}

async function verify(upstream, candidate, baseline, manifest) {
    const before = overlay.verifyOverlay(upstream, candidate, baseline, manifest);
    const sourceRoot = sourceGraph.checkedRoot(upstream), candidateRoot = sourceGraph.checkedRoot(candidate);
    const sources = new Map(manifest.map(row => [row.path, sourceGraph.readSource(sourceRoot, row.path).toString('utf8')]));
    for (const row of baseline.files) sources.set(row.path, sourceGraph.readSource(candidateRoot, row.path).toString('utf8'));
    const fixedBindingScope = checkFixedBinding(sources.get('public/script.js'));
    const classic = before.roots.filter(root => root.type !== 'module').map(root => root.path);
    const roots = before.roots.filter(root => root.type === 'module').map(root => root.path)
        .concat(before.dormantCandidateDependencies.roots);
    const linked = await linkModules(sources, roots, boundaries, classic);
    // A second hash check rejects changes during the operation (not an adversarial FS sandbox).
    const after = overlay.verifyOverlay(upstream, candidate, baseline, manifest);
    if (JSON.stringify(before) !== JSON.stringify(after)) throw new Error('Source graph changed during linking');
    return { schemaVersion: 1, scope: 'candidate-v8-esm-link-only', node: process.version,
        upstreamSourceSetDigest: before.upstreamSourceSetDigest,
        baselineOutputSetDigest: before.baselineOutputSetDigest,
        outputFilesVerified: before.outputFilesVerified,
        linkRoots: roots,
        unlinkedPinnedPublicScripts: manifest.map(row => row.path)
            .filter(name => name.startsWith('public/') && /\.(m?js)$/.test(name)
                && !linked.linkedModules.includes(name) && !classic.includes(name)).sort(),
        packageBoundaryDigest: sha256(JSON.stringify(boundaries)),
        htmlTransform: before.htmlTransform, fixedBindingScope,
        moduleSourceDigests: linked.linkedModules.map(name => ({ path: name, sha256: sha256(sources.get(name)) })),
        ...linked };
}

async function main(args) {
    if (args.length < 4 || args.length > 5) throw new Error('Usage: UPSTREAM CANDIDATE BASELINE MANIFEST [NEW_REPORT]');
    const [upstream, candidate, baselinePath, manifestPath, output] = args;
    const report = await verify(upstream, candidate, JSON.parse(fs.readFileSync(baselinePath)), JSON.parse(fs.readFileSync(manifestPath)));
    if (output) overlay.writeReport(output, report, upstream, candidate, baselinePath, manifestPath);
    console.log(JSON.stringify({ linkedModuleCount: report.linkedModuleCount,
        linkedStaticEdges: report.linkedStaticEdges, classicScripts: report.classicScripts.length,
        cycles: report.cycles.map(group => group.length), runtimeExecuted: false, bindingValuesInitialized: false,
        runtimeClosureComplete: false, productionEnabled: false }));
}
module.exports = { resolve, cyclesOf, linkModules, verify };
if (require.main === module) main(process.argv.slice(2)).catch(error => {
    console.error(`Candidate ESM linking failed: ${error.stack}`); process.exitCode = 1;
});
