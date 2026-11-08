// SPDX-License-Identifier: Apache-2.0
// DOM EVENT DOUBLE ONLY: no browser layout, default actions, shadow propagation,
// IME engine, inert implementation or actual library listeners execute here.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import path from 'node:path';
const tree = process.env.STSYNC_PATCHED_TREE;
if (!tree) throw new Error('STSYNC_PATCHED_TREE required');
const early = fs.readFileSync(path.join(tree, 'public/scripts/stsync-input-fence-early.js'), 'utf8');
const bridge = fs.readFileSync(path.join(tree, 'public/scripts/stsync-input-fence.js'), 'utf8');
async function fixture({inertSupported = true, setter, badInstall = false} = {}) {
    const listeners = new Map();
    let observe;
    let control;
    let inert = false;
    const root = {isConnected: true, contains: node => node === body};
    const body = {isConnected: true};
    const doc = {documentElement: root, body};
    const host = {document: doc, addEventListener(type, fn, opts) {
        if (badInstall) throw new Error('install-failure');
        assert.equal(opts.capture, true);
        const list = listeners.get(type) ?? []; list.push(fn); listeners.set(type, list);
    }};
    doc.defaultView = host; root.ownerDocument = doc; body.ownerDocument = doc;
    const emit = (type, {cancelable = true} = {}) => {
        const event = {cancelable, stopped: false, prevented: false,
            stopImmediatePropagation() { this.stopped = true; }, preventDefault() { this.prevented = true; }};
        for (const fn of listeners.get(type) ?? []) { fn(event); if (event.stopped) break; }
        return event;
    };
    if (inertSupported) Object.defineProperty(body, 'inert', {get: () => inert, set(value) { inert = value; setter?.({emit, control}); }});
    const context = vm.createContext({window: host, document: doc,
        MutationObserver: class { constructor(callback) { observe = callback; } observe() {} },
        bridge: {registerEarlyInputFence(value) { control = value; }} });
    // Exact module-loading seam only; the entire classic fence body is evaluated.
    const replaced = early.replace("import('./stsync-input-fence.js')", 'Promise.resolve(bridge)');
    assert.notEqual(replaced, early);
    vm.runInContext(replaced, context);
    await Promise.resolve(); await Promise.resolve();
    return {control, doc, host, body, root, emit, observe, listeners};
}
test('installation closes input before activation; freeze blocks every declared event', async () => {
    const f = await fixture();
    assert.equal(f.emit('click').stopped, true);
    f.control.activate(); assert.equal(f.emit('click').stopped, false);
    const result = f.control.freeze();
    assert.equal(result.productionEligible, false); assert.equal(result.exportReady, false);
    for (const kind of result.eventTypes) {
        let applicationRuns = 0; f.listeners.get(kind).push(() => applicationRuns++);
        const e = f.emit(kind); assert.equal(e.stopped, true, kind); assert.equal(e.prevented, true, kind);
        assert.equal(applicationRuns, 0, kind);
    }
    assert.equal(f.control.accepts(result), true);
    assert.equal(f.control.accepts({...result}), false);
});
test('inert-triggered focus and composition flows are suppressed synchronously', async () => {
    let seen = 0;
    const f = await fixture({setter({emit}) { for (const type of ['blur', 'focusout', 'compositionend', 'input', 'change']) { assert.equal(emit(type).stopped, true); seen++; } }});
    f.control.activate(); f.control.freeze(); assert.equal(seen, 5);
});
test('noncancelable events stop propagation but do not promise default cancellation', async () => {
    const f = await fixture(); f.control.activate(); f.control.freeze();
    const e = f.emit('input', {cancelable: false}); assert.equal(e.stopped, true); assert.equal(e.prevented, false);
});
test('freeze reentry is latched even when the invoking setter catches it', async () => {
    const f = await fixture({setter({control}) { assert.throws(() => control.freeze(), /freeze-once/); }});
    f.control.activate(); assert.throws(() => f.control.freeze(), /freeze-once/);
    assert.equal(f.control.state, 'failed'); assert.equal(f.emit('click').stopped, true);
});
test('falsy cancellation in inert setter remains latched and cannot resume', async () => {
    const f = await fixture({setter({control}) { control.abort(undefined); }}); f.control.activate();
    let threw = false; try { f.control.freeze(); } catch (e) { threw = true; assert.equal(e, undefined); }
    assert.equal(threw, true); assert.equal(f.control.state, 'failed');
    assert.throws(() => f.control.activate()); assert.equal(f.emit('keydown').stopped, true);
});
for (const kind of ['document', 'root', 'body', 'detached']) test(`rejects ${kind} identity changes before delayed observers`, async () => {
    const f = await fixture(); f.control.activate(); f.control.freeze();
    if (kind === 'document') f.host.document = {};
    if (kind === 'root') f.doc.documentElement = {};
    if (kind === 'body') f.doc.body = {};
    if (kind === 'detached') f.root.isConnected = false;
    assert.equal(f.emit('click').stopped, true); assert.equal(f.control.state, 'failed');
    assert.throws(() => f.control.assertFrozen(), /stale-document/);
});
test('observer revokes root detach and reattach in one turn', async () => {
    const f = await fixture(); f.control.activate(); f.control.freeze();
    f.observe([{removedNodes: [f.body]}]); assert.throws(() => f.control.assertFrozen(), /root-detached/);
});
test('removing inert invalidates receipt; late DOM callbacks do not reopen', async () => {
    const f = await fixture(); f.control.activate(); const result = f.control.freeze();
    f.body.inert = false; f.observe([]); f.body.inert = true;
    assert.throws(() => f.control.accepts(result), /inert-removed/);
    assert.equal(f.emit('input').stopped, true);
});
test('pagehide permanently fails, including persisted-page restore scenario', async () => {
    const f = await fixture(); f.control.activate(); f.emit('pagehide');
    assert.equal(f.control.state, 'failed'); assert.throws(() => f.control.freeze(), /page-hidden/);
});
test('missing inert and listener-installation failures fail closed before application startup', async () => {
    const f = await fixture({inertSupported: false}); assert.throws(() => f.control.activate(), /inert-unavailable/);
    const g = await fixture({badInstall: true}); assert.throws(() => g.control.activate(), /install-failure/);
});
test('bridge timeout rejects late registration and observes cancellation', async () => {
    const module = await import('data:text/javascript,' + encodeURIComponent(bridge) + '#timeout');
    await assert.rejects(module.claimEarlyInputFence({timeoutMs: 1}), /timeout/);
    let aborted = false;
    assert.throws(() => module.registerEarlyInputFence({abort() {aborted = true;}}), /duplicate/);
    assert.equal(aborted, true);
});
test('bridge allows one claim only and duplicate registration revokes owner', async () => {
    const module = await import('data:text/javascript,' + encodeURIComponent(bridge) + '#once');
    const f = await fixture(); module.registerEarlyInputFence(f.control);
    assert.equal(await module.claimEarlyInputFence(), f.control);
    await assert.rejects(module.claimEarlyInputFence(), /claimed/);
    assert.throws(() => module.registerEarlyInputFence(f.control), /duplicate/);
    assert.equal(f.control.state, 'failed');
});
test('actual offline entry waits for installation before application import; late startup failure cancels', async () => {
    const f = await fixture();
    const context = vm.createContext({setTimeout, clearTimeout});
    const gate = new vm.SourceTextModule(fs.readFileSync(path.join(tree, 'public/scripts/stsync-core-event-bootstrap.js'), 'utf8'), {context});
    const rendezvous = new vm.SourceTextModule(bridge, {context});
    const startup = new vm.SyntheticModule(['startOfflineGenerationStartup'], function() {
        this.setExport('startOfflineGenerationStartup', async () => {
            assert.equal(f.control.state, 'open');
            gate.namespace.selectOfflineGenerationStartup();
        });
    }, {context});
    const entry = new vm.SourceTextModule(fs.readFileSync(path.join(tree, 'public/scripts/stsync-offline-entry.js'), 'utf8'), {context});
    // Explicit unused transport boundary. Entry must not automatically poll or report.
    const controlReport = new vm.SyntheticModule(['reportUnsupportedControlRound'], function() {
        this.setExport('reportUnsupportedControlRound', () => { throw new Error('Unexpected automatic control probe'); });
    }, {context});
    await entry.link(specifier => specifier.includes('core-event-bootstrap') ? gate
        : specifier.includes('offline-startup') ? startup
        : specifier.includes('stsync-control-report') ? controlReport : rendezvous);
    const evaluation = entry.evaluate();
    await Promise.resolve();
    assert.equal(f.control.state, 'installed');
    rendezvous.namespace.registerEarlyInputFence(f.control);
    await evaluation;
    assert.equal(entry.namespace.inputFence, f.control);
    // Models the actual firstLoadInit catch invoking this unmodified export.
    gate.namespace.failOfflineGenerationStartup(null);
    assert.equal(f.control.state, 'failed');
    assert.equal(f.body.inert, true);
    assert.equal(f.emit('change').stopped, true);
    let threw = false; try { f.control.assertFrozen(); } catch (error) { threw = true; assert.equal(error, null); }
    assert.equal(threw, true);
    gate.namespace.failOfflineGenerationStartup(new Error('late'));
    try { f.control.freeze(); } catch (error) { assert.equal(error, null); }
});
test('fence does not assert ownership of programmatic state or jQuery direct callbacks', async () => {
    const f = await fixture(); f.control.activate(); const receipt = f.control.freeze();
    f.body.value = 'programmatic change'; assert.equal(f.body.value, 'programmatic change');
    let mutated = false; const jqueryDirectHandler = () => { mutated = true; }; jqueryDirectHandler();
    assert.equal(mutated, true);
    for (const gap of ['programmatic-mutation', 'jquery-trigger', 'unowned-timers', 'browser-storage']) assert.ok(receipt.gaps.includes(gap));
});
