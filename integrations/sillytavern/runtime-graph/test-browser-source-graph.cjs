#!/usr/bin/env node
'use strict';
// Portable regression runner. Uses only STSYNC_UPSTREAM_TREE, sibling tools/manifests,
// and temporary copies. It never changes the supplied upstream tree or starts a browser.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const api = require('./verify-browser-source-graph.cjs');

const upstream = process.env.STSYNC_UPSTREAM_TREE;
if (!upstream) {
    console.error('STSYNC_UPSTREAM_TREE is required; point it at the verified fixed source tree.');
    process.exit(2);
}
const manifestPath = path.join(__dirname, 'source-manifest.json');
const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
const temp = fs.mkdtempSync(path.join(os.tmpdir(), 'stsync-source-graph-tests-'));
const tree = path.join(temp, 'source');
let passed = 0;
function test(name, callback) {
    callback();
    passed++;
    console.log(`PASS ${name}`);
}
function changedRow(key, value) {
    const rows = structuredClone(manifest);
    rows[0][key] = value;
    return rows;
}
try {
    // Validate the supplied tree before copyFile could follow any source symlink.
    const suppliedReport = api.verify(upstream, manifest);
    fs.mkdirSync(tree);
    for (const row of manifest) {
        const target = path.join(tree, row.path);
        fs.mkdirSync(path.dirname(target), { recursive: true });
        fs.copyFileSync(path.join(upstream, row.path), target);
    }
    let report;
    test('complete fixed source set and deterministic reversed-manifest report', () => {
        report = api.verify(tree, manifest);
        assert.equal(api.compareReports(suppliedReport, report), true);
        const second = api.verify(tree, [...manifest].reverse());
        assert.equal(api.compareReports(report, second), true);
        assert.equal(report.runtimeExecuted, false);
        assert.equal(report.runtimeClosureComplete, false);
    });
    test('manifest array and rows are validated', () => {
        for (const invalid of [null, {}, [null], [[]]]) {
            assert.throws(() => api.validateManifest(invalid));
        }
    });
    test('noncanonical relative paths are rejected', () => {
        for (const invalid of ['', '/tmp/file.js', '../file.js', 'a/../b', './a', 'a//b', 'a/',
            'a\\b', 'C:/file.js', 'a\0b', 'a\nb', 'a?b', 'a#b', 'a%2fb']) {
            assert.throws(() => api.validateManifest(changedRow('path', invalid)), /Noncanonical/);
        }
    });
    test('duplicate paths are rejected', () => {
        assert.throws(() => api.validateManifest([...manifest, manifest[0]]), /Duplicate/);
    });
    test('malformed SHA and byte counts are rejected', () => {
        for (const [key, values] of Object.entries({
            git_blob_sha: ['', 'g'.repeat(40), 'A'.repeat(40), 1, ['a'.repeat(40)]],
            sha256: ['', 'f'.repeat(63), 'A'.repeat(64), null, ['a'.repeat(64)]],
            bytes: [-1, 1.5, '10', null, Number.MAX_SAFE_INTEGER + 1],
        })) {
            for (const value of values) assert.throws(() => api.validateManifest(changedRow(key, value)), /Malformed/);
        }
    });
    test('provenance must match exact repository commit and path', () => {
        for (const url of [undefined, manifest[0].url.replace('/blob/', '/raw/'),
            manifest[0].url.replace('06bde939fb1e9c4c8d8641d810f0a916b5bce127', 'main'),
            manifest[0].url + '?raw=true']) {
            assert.throws(() => api.validateManifest(changedRow('url', url)), /provenance/);
        }
    });
    const victim = path.join(tree, 'public/lib.js');
    const original = fs.readFileSync(victim);
    test('changed source bytes are rejected', () => {
        fs.appendFileSync(victim, '\n');
        try { assert.throws(() => api.verify(tree, manifest), /Source mismatch/); }
        finally { fs.writeFileSync(victim, original); }
    });
    test('source file symlink escape is rejected', () => {
        const outside = path.join(temp, 'outside.js');
        fs.writeFileSync(outside, original);
        fs.unlinkSync(victim);
        fs.symlinkSync(outside, victim, 'file');
        try { assert.throws(() => api.verify(tree, manifest), /Symlink source/); }
        finally { fs.unlinkSync(victim); fs.writeFileSync(victim, original); }
    });
    test('source ancestor symlink escape is rejected', () => {
        const directory = path.join(tree, 'public/lib/structured-clone');
        const outside = path.join(temp, 'moved-clone');
        fs.renameSync(directory, outside);
        fs.symlinkSync(outside, directory, process.platform === 'win32' ? 'junction' : 'dir');
        try { assert.throws(() => api.verify(tree, manifest), /Symlink source/); }
        finally { fs.unlinkSync(directory); fs.renameSync(outside, directory); }
    });
    test('missing/unsupported bundled parser produces explicit diagnostics', () => {
        assert.throws(() => api.loadParser({}, 'test-node'), /does not expose.*Acorn/);
        assert.throws(() => api.loadParser({
            'internal/deps/acorn/acorn/dist/acorn': 'exports.version="9.0.0"; exports.parse=function(){};',
        }, 'test-node'), /Unsupported bundled Acorn/);
    });
    test('fresh report creation and existing report protection', () => {
        const output = path.join(temp, 'report.json');
        api.writeFreshReport(output, report, tree, manifestPath);
        const before = fs.readFileSync(output);
        assert.throws(() => api.writeFreshReport(output, report, tree, manifestPath), /EEXIST/);
        assert.deepEqual(fs.readFileSync(output), before);
    });
    test('report cannot overwrite source or create inside source', () => {
        for (const output of [victim, path.join(tree, 'new-report.json')]) {
            assert.throws(() => api.writeFreshReport(output, report, tree, manifestPath), /outside source/);
        }
        assert.deepEqual(fs.readFileSync(victim), original);
        assert.throws(() => api.writeFreshReport(manifestPath, report, tree, manifestPath), /overwrite manifest/);
    });
    test('report symlink ancestor and dangling symlink cannot bypass protection', () => {
        const alias = path.join(temp, 'tree-alias');
        fs.symlinkSync(tree, alias, process.platform === 'win32' ? 'junction' : 'dir');
        assert.throws(() => api.writeFreshReport(path.join(alias, 'new-report.json'), report, tree, manifestPath), /outside source/);
        const output = path.join(temp, 'dangling-report.json');
        fs.symlinkSync(path.join(temp, 'does-not-exist'), output, 'file');
        assert.throws(() => api.writeFreshReport(output, report, tree, manifestPath), /EEXIST/);
        assert.equal(fs.existsSync(path.join(temp, 'does-not-exist')), false);
    });
    test('report comparator rejects count, graph, and runtime assertion drift', () => {
        assert.throws(() => api.compareReports(report, { ...report, sourceSetDigest: '0'.repeat(64) }), /guard/);
        for (const key of ['verifiedFiles', 'staticReachableCount', 'literalImportReachableCount']) {
            assert.throws(() => api.compareReports(report, { ...report, [key]: report[key] + 1 }), /guard/);
        }
        assert.throws(() => api.compareReports(report, { ...report, runtimeExecuted: true }), /guard/);
        const altered = structuredClone(report);
        altered.edges[0].specifier += '-changed';
        assert.throws(() => api.compareReports(report, altered), /differ/);
    });
    console.log(`PASS ${passed} source-only regression groups; runtime remains unverified.`);
} finally {
    // Only this runner's own mkdtemp directory is removed.
    fs.rmSync(temp, { recursive: true, force: true });
}
