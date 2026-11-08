#!/usr/bin/env node
'use strict';
/*
 * Read-only fixed upstream source verification, NOT runtime acceptance.
 * Usage: node verify-browser-source-graph.cjs SOURCE_ROOT MANIFEST_JSON [NEW_REPORT_JSON]
 * Optional comparator: node verify-browser-source-graph.cjs --compare REPORT_A REPORT_B
 *
 * Dependency preparation proposal only; not executed by this verifier:
 * In a disposable complete checkout at the pinned commit, using its unchanged lock:
 *   npm ci --ignore-scripts --no-audit --no-fund
 * Sources: registry.npmjs.org URLs and integrity entries from the fixed lockfile.
 * This installs all locked dependencies, not only the 113-package vendor subset.
 * A separate disposable build driver may set globalThis.DATA_ROOT to scratch data,
 * invoke the unchanged webpack.config.js and record compiler/config/output hashes.
 * Never run server.js against real data. No generated bundle is claimed here.
 */
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const vm = require('node:vm');

const COMMIT = '06bde939fb1e9c4c8d8641d810f0a916b5bce127';
const URL_PREFIX = `https://github.com/SillyTavern/SillyTavern/blob/${COMMIT}/`;
const EXPECTED = Object.freeze({ files: 204, roots: 19, static: 159, literal: 163, edges: 936, bare: 27, dynamic: 2 });
const SOURCE_SET_DIGEST = '2ed3e724e9be1a6575afb96bd29cd54fcf09046d3493c6f93e2ea87938e33947';

function fail(message) {
    throw new Error(message);
}

function inside(candidate, root) {
    return candidate === root || candidate.startsWith(root + path.sep);
}

function validateManifest(manifest) {
    if (!Array.isArray(manifest)) fail('Manifest must be an array');
    const seen = new Set();
    for (const row of manifest) {
        if (!row || typeof row !== 'object' || Array.isArray(row)) fail('Invalid manifest row');
        const name = row.path;
        if (typeof name !== 'string' || !name || /[\\\x00-\x1f\x7f:?#%]/.test(name)
            || name.startsWith('/') || path.posix.normalize(name) !== name
            || name.split('/').some(part => !part || part === '.' || part === '..')) {
            fail(`Noncanonical manifest path: ${JSON.stringify(name)}`);
        }
        if (seen.has(name)) fail(`Duplicate manifest path: ${name}`);
        seen.add(name);
        if (typeof row.git_blob_sha !== 'string' || typeof row.sha256 !== 'string'
            || !/^[a-f0-9]{40}$/.test(row.git_blob_sha)
            || !/^[a-f0-9]{64}$/.test(row.sha256 || '')
            || !Number.isSafeInteger(row.bytes) || row.bytes < 0) {
            fail(`Malformed digest or bytes: ${name}`);
        }
        if (row.sha !== undefined && row.sha !== row.git_blob_sha) fail(`Conflicting Git digest: ${name}`);
        if (row.url !== URL_PREFIX + name) fail(`Wrong fixed source provenance URL: ${name}`);
    }
}

function checkedRoot(rootArg) {
    const resolved = path.resolve(rootArg);
    if (fs.lstatSync(resolved).isSymbolicLink()) fail('Source root must not be a symlink');
    if (!fs.statSync(resolved).isDirectory()) fail('Source root must be a directory');
    return fs.realpathSync(resolved);
}

function readSource(root, name) {
    let current = root;
    const parts = name.split('/');
    for (let i = 0; i < parts.length; i++) {
        current = path.join(current, parts[i]);
        const stat = fs.lstatSync(current);
        if (stat.isSymbolicLink()) fail(`Symlink source component: ${name}`);
        if (i < parts.length - 1 && !stat.isDirectory()) fail(`Non-directory source ancestor: ${name}`);
        if (i === parts.length - 1 && !stat.isFile()) fail(`Non-regular source: ${name}`);
    }
    if (!inside(fs.realpathSync(current), root)) fail(`Source escaped root: ${name}`);
    // Fixtures must remain quiescent during verification; this is not an adversarial-FS sandbox.
    const fd = fs.openSync(current, fs.constants.O_RDONLY | (fs.constants.O_NOFOLLOW || 0));
    try {
        if (!fs.fstatSync(fd).isFile()) fail(`Non-regular source: ${name}`);
        return fs.readFileSync(fd);
    } finally {
        fs.closeSync(fd);
    }
}

function loadParser(natives = process.binding('natives'), nodeVersion = process.version) {
    const source = natives['internal/deps/acorn/acorn/dist/acorn'];
    if (typeof source !== 'string') {
        fail(`Node ${nodeVersion} does not expose its bundled Acorn parser; use a supported Node with Acorn 8.x (verified: Node v24.22.1, Acorn 8.18.0). No parser was installed.`);
    }
    const exports = {};
    vm.runInNewContext(source, { exports, module: { exports } });
    if (!/^8\./.test(exports.version || '') || typeof exports.parse !== 'function') {
        fail(`Unsupported bundled Acorn ${exports.version || 'unknown'} on Node ${nodeVersion}; expected Acorn 8.x. No fallback parser was installed.`);
    }
    return exports;
}

function astImports(acorn, source, name) {
    const records = [];
    const ast = acorn.parse(source, { ecmaVersion: 'latest', sourceType: 'module', locations: true });
    function walk(node) {
        if (!node || typeof node !== 'object') return;
        let kind;
        let specifier;
        if (['ImportDeclaration', 'ExportAllDeclaration', 'ExportNamedDeclaration'].includes(node.type) && node.source) {
            kind = 'static';
            specifier = node.source.value;
        } else if (node.type === 'ImportExpression') {
            kind = node.source.type === 'Literal' ? 'dynamic-literal' : 'dynamic-computed';
            specifier = node.source.type === 'Literal' ? node.source.value : null;
        }
        if (kind) {
            const item = { from: name, line: node.loc.start.line, kind, specifier };
            if (kind === 'dynamic-computed') item.expression = source.slice(node.source.start, node.source.end);
            records.push(item);
        }
        for (const [key, value] of Object.entries(node)) {
            if (key === 'loc') continue;
            if (Array.isArray(value)) value.forEach(walk);
            else if (value && typeof value === 'object') walk(value);
        }
    }
    walk(ast);
    return records;
}

function stableEvidence(report) {
    return {
        schemaVersion: report.schemaVersion,
        commit: report.commit,
        sourceSetDigest: report.sourceSetDigest,
        sourceBytesVerified: report.sourceBytesVerified,
        verifiedFiles: report.verifiedFiles,
        roots: report.roots,
        staticReachableCount: report.staticReachableCount,
        literalImportReachableCount: report.literalImportReachableCount,
        lazyOnly: report.lazyOnly,
        missing: report.missing,
        edges: report.edges,
        bareImports: report.bareImports,
        computedDynamicImports: report.computedDynamicImports,
        runtimeExecuted: report.runtimeExecuted,
        runtimeClosureComplete: report.runtimeClosureComplete,
    };
}

function enforceCounts(report) {
    if (!report || report.schemaVersion !== 1 || report.commit !== COMMIT
        || report.sourceSetDigest !== SOURCE_SET_DIGEST || report.sourceBytesVerified !== true
        || report.verifiedFiles !== EXPECTED.files
        || report.roots.length !== EXPECTED.roots || report.staticReachableCount !== EXPECTED.static
        || report.literalImportReachableCount !== EXPECTED.literal || report.missing.length
        || report.edges.length !== EXPECTED.edges || report.bareImports.length !== EXPECTED.bare
        || report.computedDynamicImports.length !== EXPECTED.dynamic || report.lazyOnly.length !== 4
        || report.roots.filter(item => item.type === 'module').length !== 5
        || report.runtimeExecuted !== false || report.runtimeClosureComplete !== false) {
        fail('Fixed graph count/state guard failed');
    }
}

function compareReports(a, b) {
    enforceCounts(a);
    enforceCounts(b);
    if (JSON.stringify(stableEvidence(a)) !== JSON.stringify(stableEvidence(b))) {
        fail('Source graph reports differ');
    }
    return true;
}

function verify(rootArg, manifest) {
    validateManifest(manifest);
    const root = checkedRoot(rootArg);
    const lookup = new Map();
    for (const row of [...manifest].sort((a, b) => a.path.localeCompare(b.path, 'en'))) {
        const bytes = readSource(root, row.path);
        const sha256 = crypto.createHash('sha256').update(bytes).digest('hex');
        const git = crypto.createHash('sha1').update(Buffer.from(`blob ${bytes.length}\0`)).update(bytes).digest('hex');
        if (sha256 !== row.sha256 || git !== row.git_blob_sha || bytes.length !== row.bytes) {
            fail(`Source mismatch: ${row.path}`);
        }
        lookup.set(row.path, bytes.toString('utf8'));
    }
    const acorn = loadParser();
    const html = lookup.get('public/index.html');
    if (typeof html !== 'string') fail('Missing public/index.html manifest entry');
    // The pinned HTML digest fixes this lexical root extraction input.
    const roots = [...html.matchAll(/<script\b([^>]+)>/gi)]
        .map(match => ({
            src: match[1].match(/\bsrc="([^"]+)"/)?.[1],
            type: match[1].match(/\btype="([^"]+)"/)?.[1] || 'classic',
        }))
        .filter(item => item.src)
        .map(item => ({ path: 'public/' + item.src, type: item.type }));
    const queue = roots.map(item => item.path);
    const seen = new Set();
    const edges = [];
    const dynamic = [];
    const missing = [];
    while (queue.length) {
        const name = queue.shift();
        if (seen.has(name)) continue;
        seen.add(name);
        const source = lookup.get(name);
        if (source === undefined) {
            missing.push(name);
            continue;
        }
        for (const record of astImports(acorn, source, name)) {
            if (record.kind === 'dynamic-computed') {
                dynamic.push(record);
                continue;
            }
            const spec = record.specifier;
            const resolved = spec.startsWith('.')
                ? path.posix.normalize(path.posix.join(path.posix.dirname(name), spec))
                : spec.startsWith('/') ? 'public' + spec : null;
            edges.push({ ...record, resolved });
            if (resolved) queue.push(resolved);
        }
    }
    const staticSet = new Set(roots.map(item => item.path));
    let changed = true;
    while (changed) {
        changed = false;
        for (const edge of edges) {
            if (edge.kind === 'static' && edge.resolved && staticSet.has(edge.from) && !staticSet.has(edge.resolved)) {
                staticSet.add(edge.resolved);
                changed = true;
            }
        }
    }
    const canonicalManifest = [...manifest]
        .map(({ path, git_blob_sha, sha256, bytes, url }) => ({ path, git_blob_sha, sha256, bytes, url }))
        .sort((a, b) => a.path < b.path ? -1 : a.path > b.path ? 1 : 0);
    const report = {
        schemaVersion: 1,
        upstream: 'SillyTavern/SillyTavern',
        commit: COMMIT,
        sourceSetDigest: crypto.createHash('sha256').update(JSON.stringify(canonicalManifest)).digest('hex'),
        sourceBytesVerified: true,
        verifiedFiles: lookup.size,
        parser: { node: process.version, acorn: acorn.version },
        roots,
        staticReachableCount: staticSet.size,
        literalImportReachableCount: seen.size,
        lazyOnly: [...seen].filter(name => !staticSet.has(name)).sort(),
        missing: missing.sort(),
        bareImports: edges.filter(edge => !edge.resolved),
        computedDynamicImports: dynamic,
        edges,
        runtimeExecuted: false,
        runtimeClosureComplete: false,
        outstanding: [
            'Build and hash the official webpack-served lib.js using fixed lockfile/config; raw source has 23 bare imports.',
            'Materialize HTML/CSS/fonts/images/locales/templates and API-selected extension assets for a declared synthetic scenario.',
            'Declare synthetic API responses/userdata; they do not prove real backend behavior.',
            'Execute sandboxed browser startup in a permitted environment. This verifier never launches a browser.',
        ],
    };
    enforceCounts(report);
    return report;
}

function writeFreshReport(filename, report, sourceRoot, manifestPath) {
    const absolute = path.resolve(filename);
    const parent = fs.realpathSync(path.dirname(absolute));
    const target = path.join(parent, path.basename(absolute));
    const root = checkedRoot(sourceRoot);
    if (inside(target, root)) fail('Report output must be outside source tree');
    if (target === fs.realpathSync(manifestPath)) fail('Report output must not overwrite manifest');
    // wx fails on existing files, directories, hardlinks and dangling symlinks.
    const fd = fs.openSync(target, 'wx', 0o600);
    try {
        fs.writeFileSync(fd, JSON.stringify(report, null, 2) + '\n');
    } finally {
        fs.closeSync(fd);
    }
}

function main(args) {
    if (args[0] === '--compare') {
        if (args.length !== 3) fail('Usage: --compare REPORT_A REPORT_B');
        compareReports(...args.slice(1).map(file => JSON.parse(fs.readFileSync(file, 'utf8'))));
        console.log('Source graph reports match; runtime remains unverified.');
        return;
    }
    if (args.length < 2 || args.length > 3) fail('Usage: SOURCE_ROOT MANIFEST_JSON [NEW_REPORT_JSON]');
    const [root, manifestPath, output] = args;
    const report = verify(root, JSON.parse(fs.readFileSync(manifestPath, 'utf8')));
    if (output) writeFreshReport(output, report, root, manifestPath);
    console.log(JSON.stringify({
        verifiedFiles: report.verifiedFiles,
        roots: report.roots.length,
        staticReachableCount: report.staticReachableCount,
        literalImportReachableCount: report.literalImportReachableCount,
        missing: report.missing,
        runtimeExecuted: false,
        runtimeClosureComplete: false,
    }));
}

module.exports = {
    validateManifest, verify, loadParser, writeFreshReport, compareReports, enforceCounts,
    checkedRoot, readSource, astImports,
};
if (require.main === module) {
    try {
        main(process.argv.slice(2));
    } catch (error) {
        console.error(`Source graph verification failed: ${error.message}`);
        process.exitCode = 1;
    }
}
