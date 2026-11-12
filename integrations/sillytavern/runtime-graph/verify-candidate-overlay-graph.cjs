#!/usr/bin/env node
'use strict';
// Source-only overlay analysis; never installs dependencies or executes target code.
// Usage: UPSTREAM_TREE PATCHED_TREE BASELINE_JSON SOURCE_MANIFEST_JSON [NEW_REPORT_JSON]
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const original = require('./verify-browser-source-graph.cjs');
const COMMIT = '06bde939fb1e9c4c8d8641d810f0a916b5bce127';
const ROOTS = ['lib/structured-clone/monkey-patch.js', 'lib/swiped-events.js',
    'lib/eventemitter.js', 'scripts/i18n.js', 'script.js'];
const ENTRY = 'public/scripts/stsync-offline-entry.js';
const digest = bytes => crypto.createHash('sha256').update(bytes).digest('hex');
const gitDigest = bytes => crypto.createHash('sha1').update(Buffer.from(`blob ${bytes.length}\0`)).update(bytes).digest('hex');

function canonical(name) {
    if (typeof name !== 'string' || !name || /[\\\x00-\x1f\x7f:?#%]/.test(name)
        || name.startsWith('/') || path.posix.normalize(name) !== name
        || name.split('/').some(part => !part || part === '.' || part === '..')) {
        throw new Error(`Unsafe overlay path: ${JSON.stringify(name)}`);
    }
    return name;
}

function transformHtml(bytes) {
    if (digest(bytes) !== '647c22a47feff92148c07a0f821bbd84feea7400e543085841a95a418679419f') {
        throw new Error('Pinned HTML digest mismatch');
    }
    let text = bytes.toString('utf8');
    const actual = text.match(/<script\b[^>]*type="module"[^>]*>/g);
    const expected = ROOTS.map(root => `<script type="module" src="${root}">`);
    if (JSON.stringify(actual) !== JSON.stringify(expected)) throw new Error('Unexpected pinned module roots');
    ROOTS.forEach((root, index) => {
        const old = `<script type="module" src="${root}"></script>`;
        if (text.split(old).length !== 2) throw new Error('Missing/duplicate pinned root');
        text = text.replace(old, index === 0
            ? '<script type="module" src="scripts/stsync-offline-entry.js"></script>' : '');
    });
    const base = '<base href="/">';
    if (text.split(base).length !== 2) throw new Error('Unexpected pinned base element');
    text = text.replace(base, base + '\n    <script src="scripts/stsync-input-fence-early.js"></script>');
    return Buffer.from(text);
}

function validateBaseline(baseline) {
    if (baseline?.schema !== 2 || baseline.repository !== 'SillyTavern/SillyTavern'
        || baseline.commit !== COMMIT || baseline.status !== 'offline-candidate-only'
        || !Array.isArray(baseline.files) || baseline.files.length !== 69) {
        throw new Error('Expected fixed-commit offline candidate baseline with 69 outputs');
    }
    const seen = new Set();
    let originals = 0;
    for (const row of baseline.files) {
        canonical(row.path);
        if (!/^(public|src)\/.+\.(js|mjs)$/.test(row.path)) throw new Error('Unexpected overlay output kind');
        if (seen.has(row.path)) throw new Error('Duplicate overlay output');
        seen.add(row.path);
        if (typeof row.output_sha256 !== 'string' || !/^[a-f0-9]{64}$/.test(row.output_sha256)) {
            throw new Error('Malformed output digest');
        }
        if (row.input_sha256 === null && row.input_git_blob === null) continue;
        if (typeof row.input_sha256 !== 'string' || !/^[a-f0-9]{64}$/.test(row.input_sha256)
            || typeof row.input_git_blob !== 'string' || !/^[a-f0-9]{40}$/.test(row.input_git_blob)) {
            throw new Error('Malformed input digest');
        }
        originals++;
    }
    if (originals !== 33 || !seen.has(ENTRY)) throw new Error('Expected 33 original inputs and offline entry');
}

function validateMarker(bytes) {
    const marker = JSON.parse(bytes);
    const keys = Object.keys(marker).sort();
    const expected = ['upstream_commit', 'production_enabled', 'partial_tree', 'full_application_consistency'].sort();
    if (JSON.stringify(keys) !== JSON.stringify(expected) || marker.upstream_commit !== COMMIT
        || marker.production_enabled !== false || marker.partial_tree !== true
        || marker.full_application_consistency !== false) {
        throw new Error('Unsafe candidate marker or production claim');
    }
    return marker;
}

function verifyOverlay(upstreamArg, patchedArg, baseline, manifest) {
    const upstreamReport = original.verify(upstreamArg, manifest);
    validateBaseline(baseline);
    const upstream = original.checkedRoot(upstreamArg);
    const patched = original.checkedRoot(patchedArg);
    if (upstream === patched) throw new Error('Candidate and upstream trees must be separate');
    const marker = validateMarker(original.readSource(patched, 'OFFLINE_FIXTURE_ONLY.json'));
    const contents = new Map();
    for (const row of manifest) contents.set(row.path, original.readSource(upstream, row.path));
    for (const row of baseline.files) {
        if (row.input_sha256 !== null) {
            const input = original.readSource(upstream, row.path);
            if (digest(input) !== row.input_sha256 || gitDigest(input) !== row.input_git_blob) {
                throw new Error(`Overlay input mismatch: ${row.path}`);
            }
        } else if (contents.has(row.path)
            || fs.lstatSync(path.join(upstream, row.path), { throwIfNoEntry: false })) {
            throw new Error(`New overlay output shadows verified input: ${row.path}`);
        }
        const output = original.readSource(patched, row.path);
        if (digest(output) !== row.output_sha256) throw new Error(`Overlay output mismatch: ${row.path}`);
        contents.set(row.path, output);
    }
    const originalHtmlSha256 = digest(contents.get('public/index.html'));
    const html = transformHtml(contents.get('public/index.html'));
    contents.set('public/index.html', html);
    const roots = [...html.toString('utf8').matchAll(/<script\b([^>]+)>/gi)]
        .map(match => ({ src: match[1].match(/\bsrc="([^"]+)"/)?.[1],
            type: match[1].match(/\btype="([^"]+)"/)?.[1] || 'classic' }))
        .filter(item => item.src).map(item => ({ path: 'public/' + item.src, type: item.type }));
    if (roots.length !== 16 || roots.filter(root => root.type === 'module').length !== 1
        || roots.find(root => root.type === 'module').path !== ENTRY) {
        throw new Error('Candidate root substitution guard failed');
    }
    const allowedBare = new Set(upstreamReport.bareImports.map(edge => `${edge.from}\0${edge.kind}\0${edge.specifier}`));
    const allowedDynamic = new Set(upstreamReport.computedDynamicImports.map(edge => `${edge.from}\0${edge.expression}`));
    const acorn = original.loadParser();
    function walk(seeds, excluded = new Set()) {
        const seen = new Set();
        const edges = [];
        const dynamic = [];
        const queue = [...seeds];
        while (queue.length) {
            const name = queue.shift();
            if (seen.has(name) || excluded.has(name)) continue;
            seen.add(name);
            if (!contents.has(name)) throw new Error(`Missing or unlisted candidate import: ${name}`);
            for (const record of original.astImports(acorn, contents.get(name).toString('utf8'), name)) {
                if (record.kind === 'dynamic-computed') {
                    if (!allowedDynamic.has(`${name}\0${record.expression}`)) {
                        throw new Error(`New unlisted computed import: ${name}: ${record.expression}`);
                    }
                    dynamic.push(record);
                    continue;
                }
                const spec = record.specifier;
                if (typeof spec !== 'string') throw new Error('Non-string import specifier');
                let resolved = null;
                if (spec.startsWith('.') || spec.startsWith('/')) {
                    if (/[\\\x00-\x1f\x7f:?#%]/.test(spec) || spec.startsWith('//')) {
                        throw new Error(`Unsafe candidate import: ${spec}`);
                    }
                    resolved = spec.startsWith('.')
                        ? path.posix.normalize(path.posix.join(path.posix.dirname(name), spec)) : 'public' + spec;
                    canonical(resolved);
                    if (!resolved.startsWith('public/')) throw new Error(`Candidate import escapes public tree: ${spec}`);
                    if (!contents.has(resolved)) throw new Error(`Missing or unlisted candidate import: ${resolved}`);
                    queue.push(resolved);
                } else if (!allowedBare.has(`${name}\0${record.kind}\0${spec}`)) {
                    throw new Error(`New unlisted bare import: ${name}: ${spec}`);
                }
                edges.push({ ...record, resolved });
            }
        }
        return {seen, edges, dynamic};
    }
    const {seen, edges, dynamic} = walk(roots.map(root => root.path));
    // These private local modules are not startup roots. Validate their own
    // dependencies separately without inflating the HTML-reachable graph.
    const dormantRoots = baseline.files.map(row => row.path)
        .filter(name => name.startsWith('public/') && !seen.has(name)).sort();
    const dormant = walk(dormantRoots, seen);
    const staticSet = new Set(roots.map(root => root.path));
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
    if (staticSet.size !== 20 || seen.size !== 181 || edges.length !== 1017
        || dynamic.length !== 2 || edges.filter(edge => !edge.resolved).length !== 27) {
        throw new Error(`Candidate fixed graph count guard failed: ${staticSet.size}/${seen.size}/${edges.length}/${dynamic.length}/${edges.filter(edge => !edge.resolved).length}`);
    }
    const macroModeEdges = edges.filter(edge => edge.from === 'public/scripts/stsync-core-event-profile.js' &&
        edge.resolved === 'public/scripts/power-user.js' && edge.kind === 'dynamic-literal');
    if (macroModeEdges.length !== 1) throw new Error('Candidate macro-mode fixed import edge mismatch');
    const outputs = [...baseline.files].sort((a, b) => a.path < b.path ? -1 : a.path > b.path ? 1 : 0);
    return {
        schemaVersion: 1,
        scope: 'candidate-overlay-source-graph-only',
        commit: COMMIT,
        upstreamSourceSetDigest: upstreamReport.sourceSetDigest,
        baselineOutputSetDigest: digest(Buffer.from(JSON.stringify(outputs))),
        outputFilesVerified: outputs.length,
        originalInputsVerified: baseline.files.filter(row => row.input_sha256 !== null).length,
        marker,
        htmlTransform: { originalSha256: originalHtmlSha256,
            transformedSha256: digest(html), method: 'Pinned five module roots replaced with one offline entry; native input fence inserted after base before original scripts',
            writtenToSource: false },
        roots,
        dormantCandidateDependencies: {
            scope: 'dormant-public-candidate-modules-source-only',
            roots: dormantRoots,
            reachable: [...dormant.seen].sort(),
            edges: dormant.edges,
            computedDynamicImports: dormant.dynamic,
            startupRegistered: false, runtimeExecuted: false,
        },
        staticReachableCount: staticSet.size,
        literalImportReachableCount: seen.size,
        staticReachable: [...staticSet].sort(),
        literalReachable: [...seen].sort(),
        lazyOnly: [...seen].filter(name => !staticSet.has(name)).sort(),
        bareImports: edges.filter(edge => !edge.resolved),
        computedDynamicImports: dynamic,
        edges,
        productionEnabled: false,
        runtimeExecuted: false,
        runtimeClosureComplete: false,
        outstanding: upstreamReport.outstanding,
    };
}

function writeReport(output, report, upstream, patched, baselinePath, manifestPath) {
    // Check both source roots and the baseline before the original exclusive writer.
    const target = path.join(fs.realpathSync(path.dirname(path.resolve(output))), path.basename(output));
    const candidateRoot = original.checkedRoot(patched);
    if (target === candidateRoot || target.startsWith(candidateRoot + path.sep)
        || target === fs.realpathSync(baselinePath)) throw new Error('Report must not overwrite candidate inputs');
    original.writeFreshReport(output, report, upstream, manifestPath);
}

function main(args) {
    if (args.length < 4 || args.length > 5) throw new Error('Usage: UPSTREAM PATCHED BASELINE MANIFEST [NEW_REPORT]');
    const [upstream, patched, baselinePath, manifestPath, output] = args;
    const report = verifyOverlay(upstream, patched, JSON.parse(fs.readFileSync(baselinePath)),
        JSON.parse(fs.readFileSync(manifestPath)));
    if (output) writeReport(output, report, upstream, patched, baselinePath, manifestPath);
    console.log(JSON.stringify({ outputFilesVerified: report.outputFilesVerified, roots: report.roots.length,
        staticReachableCount: report.staticReachableCount, literalImportReachableCount: report.literalImportReachableCount,
        edges: report.edges.length, dormantModules: report.dormantCandidateDependencies.reachable.length, bare: report.bareImports.length, computed: report.computedDynamicImports.length,
        productionEnabled: false, runtimeExecuted: false, runtimeClosureComplete: false }));
}
module.exports = { verifyOverlay, validateBaseline, validateMarker, transformHtml, writeReport };
if (require.main === module) {
    try { main(process.argv.slice(2)); }
    catch (error) { console.error(`Candidate source graph failed: ${error.message}`); process.exitCode = 1; }
}
