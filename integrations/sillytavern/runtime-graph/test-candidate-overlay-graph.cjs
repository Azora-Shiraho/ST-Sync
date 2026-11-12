#!/usr/bin/env node
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const os = require('node:os');
const crypto = require('node:crypto');
const api = require('./verify-candidate-overlay-graph.cjs');
const original = require('./verify-browser-source-graph.cjs');
const upstream = process.env.STSYNC_UPSTREAM_TREE;
const prepared = process.env.STSYNC_PATCHED_TREE;
if (!upstream || !prepared) {
    console.error('STSYNC_UPSTREAM_TREE and STSYNC_PATCHED_TREE are required.');
    process.exit(2);
}
const baselinePath = process.argv[2] || path.join(__dirname, '..', 'baseline.json');
const manifestPath = path.join(__dirname, 'source-manifest.json');
const baseline = JSON.parse(fs.readFileSync(baselinePath));
const manifest = JSON.parse(fs.readFileSync(manifestPath));
const temp = fs.mkdtempSync(path.join(os.tmpdir(), 'stsync-overlay-graph-tests-'));
const candidate = path.join(temp, 'candidate');
let passed = 0;
function test(name, callback) {
    callback();
    passed++;
    console.log(`PASS ${name}`);
}
try {
    // Validate before copying; no source symlinks are followed by fixture materialization.
    const first = api.verifyOverlay(upstream, prepared, baseline, manifest);
    const source = original.checkedRoot(prepared);
    for (const name of [...baseline.files.map(row => row.path), 'OFFLINE_FIXTURE_ONLY.json']) {
        const output = path.join(candidate, name);
        fs.mkdirSync(path.dirname(output), { recursive: true });
        fs.writeFileSync(output, original.readSource(source, name));
    }
    let report;
    test('candidate closure and deterministic output ordering', () => {
        report = api.verifyOverlay(upstream, candidate, { ...baseline, files: [...baseline.files].reverse() }, manifest);
        assert.deepEqual(report, first);
        assert.equal(report.originalInputsVerified, baseline.files.filter(row => row.input_sha256 !== null).length);
        assert.equal(report.staticReachableCount, 20);
        assert.equal(report.literalImportReachableCount, 181);
        assert.equal(report.edges.length, 1017);
        assert.equal(report.edges.filter(edge => edge.from === 'public/scripts/stsync-core-event-profile.js' && edge.resolved === 'public/scripts/power-user.js' && edge.kind === 'dynamic-literal').length, 1);
        assert.equal(report.productionEnabled, false);
        assert.equal(report.runtimeExecuted, false);
        assert.equal(report.runtimeClosureComplete, false);
        assert.notEqual(report.htmlTransform.originalSha256, report.htmlTransform.transformedSha256);
        const dormant = 'public/scripts/stsync-scoped-command-entry.js';
        assert.ok(!report.literalReachable.includes(dormant));
        assert.deepEqual(report.dormantCandidateDependencies.roots, ['public/scripts/f-localStorage.js', 'public/scripts/stsync-scoped-browser-participant.mjs', 'public/scripts/stsync-scoped-command-client.js', dormant]);
        assert.deepEqual(report.dormantCandidateDependencies.reachable, report.dormantCandidateDependencies.roots);
        assert.equal(report.dormantCandidateDependencies.edges.length, 8);
        assert.equal(report.dormantCandidateDependencies.startupRegistered, false);
        assert.equal(report.dormantCandidateDependencies.runtimeExecuted, false);
    });
    test('unsafe output paths, duplicate entries and digest metadata rejected', () => {
        for (const name of ['../escape.js', '/absolute.js', 'public//x.js', 'public/a\\x.js']) {
            const changed = structuredClone(baseline);
            changed.files[0].path = name;
            assert.throws(() => api.validateBaseline(changed), /Unsafe/);
        }
        const duplicate = structuredClone(baseline);
        duplicate.files[1] = duplicate.files[0];
        assert.throws(() => api.validateBaseline(duplicate), /Duplicate/);
        const malformed = structuredClone(baseline);
        malformed.files[0].output_sha256 = ['a'.repeat(64)];
        assert.throws(() => api.validateBaseline(malformed), /Malformed/);
    });
    test('baseline and marker production claims rejected', () => {
        assert.throws(() => api.validateBaseline({ ...baseline, status: 'production-ready' }), /offline/);
        const marker = JSON.parse(fs.readFileSync(path.join(candidate, 'OFFLINE_FIXTURE_ONLY.json')));
        for (const changes of [{ production_enabled: true }, { full_application_consistency: true },
            { partial_tree: false }, { productionEligible: true }]) {
            assert.throws(() => api.validateMarker(JSON.stringify({ ...marker, ...changes })), /production claim/);
        }
    });
    test('HTML transform is fixed-source-only and replaces exact roots', () => {
        const html = original.readSource(original.checkedRoot(upstream), 'public/index.html');
        assert.throws(() => api.transformHtml(Buffer.concat([html, Buffer.from('\n')])), /digest/);
        const transformed = api.transformHtml(html).toString('utf8');
        assert.equal((transformed.match(/type="module"/g) || []).length, 1);
        assert.ok(transformed.includes('scripts/stsync-offline-entry.js'));
        assert.equal((transformed.match(/<script\b/g) || []).length, 17);
        assert.equal(transformed.indexOf('<script src="scripts/stsync-input-fence-early.js">'), transformed.indexOf('<script'));
        assert.equal(crypto.createHash('sha256').update(transformed).digest('hex'), '4ce87fc52e35f364e8dc0ee5cdb786fb8cb93d74497b177f718e8f9bf9ba611a');
    });
    const entry = 'public/scripts/stsync-offline-entry.js';
    const target = path.join(candidate, entry);
    const bytes = fs.readFileSync(target);
    test('output byte mutation and missing output rejected', () => {
        fs.appendFileSync(target, '\n');
        try { assert.throws(() => api.verifyOverlay(upstream, candidate, baseline, manifest), /output mismatch/); }
        finally { fs.writeFileSync(target, bytes); }
        fs.unlinkSync(target);
        try { assert.throws(() => api.verifyOverlay(upstream, candidate, baseline, manifest), /ENOENT/); }
        finally { fs.writeFileSync(target, bytes); }
    });
    test('candidate file symlink escape rejected', () => {
        const outside = path.join(temp, 'outside.js');
        fs.writeFileSync(outside, bytes);
        fs.unlinkSync(target);
        fs.symlinkSync(outside, target, 'file');
        try { assert.throws(() => api.verifyOverlay(upstream, candidate, baseline, manifest), /Symlink/); }
        finally { fs.unlinkSync(target); fs.writeFileSync(target, bytes); }
    });
    function addedImport(statement, pattern) {
        const changed = structuredClone(baseline);
        const patched = Buffer.concat([bytes, Buffer.from('\n' + statement + '\n')]);
        fs.writeFileSync(target, patched);
        changed.files.find(row => row.path === entry).output_sha256 = crypto.createHash('sha256').update(patched).digest('hex');
        try { assert.throws(() => api.verifyOverlay(upstream, candidate, changed, manifest), pattern); }
        finally { fs.writeFileSync(target, bytes); }
    }
    test('hash-consistent unlisted relative import rejected', () => {
        addedImport("import './not-listed.js';", /Missing or unlisted/);
    });
    test('hash-consistent new bare import rejected', () => {
        addedImport("import 'unlisted-package';", /New unlisted bare/);
    });
    test('hash-consistent computed dynamic import rejected', () => {
        addedImport('import(globalThis.unlistedModule);', /New unlisted computed/);
    });
    test('hash-consistent escaping import rejected', () => {
        addedImport("import '../../../outside.js';", /escapes public|Unsafe overlay path/);
    });
    for (const [name, statement, pattern] of [
        ['unlisted relative', "import './stsync-missing-review-probe.js';", /Missing or unlisted candidate import/],
        ['new bare', "import 'unlisted-package';", /New unlisted bare/],
        ['computed dynamic', 'import(globalThis.unlistedModule);', /New unlisted computed/],
        ['escaping', "import '../../../outside.js';", /escapes public|Unsafe overlay path/],
    ]) test(`hash-consistent dormant module ${name} import rejected`, () => {
        const dormant = 'public/scripts/stsync-scoped-command-entry.js';
        const file = path.join(candidate, dormant), before = fs.readFileSync(file);
        const after = Buffer.concat([before, Buffer.from('\n' + statement + '\n')]);
        const changed = structuredClone(baseline);
        changed.files.find(row => row.path === dormant).output_sha256 = crypto.createHash('sha256').update(after).digest('hex');
        fs.writeFileSync(file, after);
        try { assert.throws(() => api.verifyOverlay(upstream, candidate, changed, manifest), pattern); }
        finally { fs.writeFileSync(file, before); }
    });
    test('reports cannot overwrite either source tree, baseline, or existing output', () => {
        for (const output of [path.join(candidate, 'new-report.json'), target, baselinePath]) {
            assert.throws(() => api.writeReport(output, report, upstream, candidate, baselinePath, manifestPath), /candidate inputs/);
        }
        assert.throws(() => api.writeReport(path.join(upstream, 'new-report.json'), report,
            upstream, candidate, baselinePath, manifestPath), /outside source/);
        const output = path.join(temp, 'report.json');
        api.writeReport(output, report, upstream, candidate, baselinePath, manifestPath);
        assert.throws(() => api.writeReport(output, report, upstream, candidate, baselinePath, manifestPath), /EEXIST/);
    });
    console.log(`PASS ${passed} candidate source-only regression groups; runtime remains unverified.`);
} finally {
    fs.rmSync(temp, { recursive: true, force: true });
}
