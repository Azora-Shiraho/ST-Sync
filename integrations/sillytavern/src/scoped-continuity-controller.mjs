// SPDX-License-Identifier: Apache-2.0
// Trusted local composition only. No network authority, source proof, or resume.
const gaps = Object.freeze(['non-native-input-and-unsupported-browser-storage', 'all-generation-and-event-paths',
    'all-server-writers-and-uploads', 'authenticated-browser-control-channel',
    'external-writer-exclusion-and-native-seal', 'cross-device-recovery']);
const thenable = value => value != null && typeof value.then === 'function';
function method(object, name) {
    if (typeof object?.[name] !== 'function') throw new TypeError(`Missing local binding: ${name}`);
    return object[name].bind(object);
}
function sync(call, name) {
    const result = call();
    if (thenable(result)) { Promise.resolve(result).catch(() => {}); throw new Error(`Async closure: ${name}`); }
    return result;
}
function deferred() { let resolve; const promise = new Promise(r => { resolve = r; }); return {promise, resolve}; }
function saved(result, scope) {
    if (result?.schema !== 1 || result.status !== 'saved' || result.scope !== scope) throw new Error(`Unconfirmed save: ${scope}`);
}

/**
 * Fixed local composition only. The staged actual application edit candidate is
 * supplied by the private loader; no arbitrary completion callback or serialized
 * receipt can authorize its completion. This is not source identity proof.
 */
export function createScopedBrowserParticipant({ scheduler, generation, edit, editRoot, inputFence, browserCacheParticipant, draftStorageParticipant, accountStorageParticipant, coreStorageParticipant,
    assertEventsReady, assertEventsHeld, drainEvents, abortEvents, documentIdentity, currentDocument }) {
    const freezeInput = method(inputFence, 'freeze'), assertInput = method(inputFence, 'assertFrozen');
    const acceptsInput = method(inputFence, 'accepts'), abortInput = method(inputFence, 'abort');
    const stopCache = method(browserCacheParticipant, 'stop'), drainCache = method(browserCacheParticipant, 'drain');
    const abortCache = method(browserCacheParticipant, 'abort'), assertCache = method(browserCacheParticipant, 'assertCompleted');
    const stopDraft = method(draftStorageParticipant, 'stop'), drainDraft = method(draftStorageParticipant, 'drain');
    const abortDraft = method(draftStorageParticipant, 'abort'), assertDraft = method(draftStorageParticipant, 'assertCompleted');
    const stopAccount = method(accountStorageParticipant, 'stop'), drainAccount = method(accountStorageParticipant, 'drain');
    const abortAccount = method(accountStorageParticipant, 'abort'), assertAccount = method(accountStorageParticipant, 'assertCompleted');
    const stopCore = method(coreStorageParticipant, 'stop'), drainCore = method(coreStorageParticipant, 'drain');
    const abortCore = method(coreStorageParticipant, 'abort'), assertCore = method(coreStorageParticipant, 'assertCompleted');
    let coreReceipt, editReceipt;
    let inputReceipt;
    const inputIdentity = () => {
        const current = sync(assertInput, 'input-state');
        if (current !== inputReceipt || !sync(() => acceptsInput(inputReceipt), 'input-receipt')) throw new Error('Foreign input receipt');
    };
    const stopScheduler = method(scheduler, 'stop'), drainScheduler = method(scheduler, 'drain');
    const stopGeneration = method(generation, 'stop'), drainGeneration = method(generation, 'drain');
    const freezeEdit = method(edit, 'freeze'), completeEdit = method(edit, 'complete');
    const cancelEdit = method(edit, 'cancel'), assertCompleted = method(edit, 'assertCompleted');
    if (typeof assertEventsReady !== 'function' || typeof drainEvents !== 'function' || typeof abortEvents !== 'function' || typeof currentDocument !== 'function'
        || !documentIdentity || typeof documentIdentity !== 'object') throw new TypeError('Missing scoped browser capabilities');
    const identity = () => { if (currentDocument() !== documentIdentity) throw new Error('stale-browser-document'); };
    identity();
    let state = 'open', receipt, cacheReceipt, draftReceipt, accountReceipt, failure, failed = false, eventsFlight;
    function closeEvents(timeoutMs) {
        if (!eventsFlight) {
            try { eventsFlight = Promise.resolve(drainEvents({timeoutMs})); }
            catch (error) { eventsFlight = Promise.reject(error); }
            eventsFlight.catch(() => {});
        }
        return eventsFlight;
    }
    function freeze() {
        if (state !== 'open') throw new Error('Browser participant already frozen');
        state = 'frozen';
        const errors = [];
        // Always attempt every mutation admission, including on partial closure.
        for (const [name, close] of [['input', () => { inputReceipt = freezeInput(); if (thenable(inputReceipt)) return inputReceipt; inputIdentity(); }],
            ['generation', stopGeneration], ['core-storage', stopCore], ['account', stopAccount], ['scheduler', stopScheduler],
            ['edit', () => freezeEdit(editRoot)], ['cache', stopCache], ['draft', stopDraft]]) {
            try { sync(close, name); } catch (error) { errors.push(error); }
        }
        try { identity(); sync(assertEventsReady, 'events'); } catch (error) { errors.push(error); }
        if (errors.length) { abort(new AggregateError(errors, 'Browser freeze failed')); throw failure; }
    }
    function abort(error) {
        state = 'failed';
        if (!failed) { failed = true; failure = error; }
        try { sync(() => abortInput(failure), 'input-abort'); } catch { /* Original failure wins. */ }
        try { sync(() => abortCache(failure), 'cache-abort'); } catch { /* Original failure wins. */ }
        try { sync(() => abortDraft(failure), 'draft-abort'); } catch { /* Original failure wins. */ }
        try { sync(() => abortAccount(failure), 'account-abort'); } catch { /* Original failure wins. */ }
        try { sync(() => abortCore(failure), 'core-storage-abort'); } catch { /* Original failure wins. */ }
        // Revoke the real edit owner even while its HTTP/cache await is pending.
        try { sync(() => cancelEdit(failure), 'edit-cancel'); } catch { /* Original failure wins. */ }
        try { sync(() => abortEvents(failure), 'event-abort'); } catch { /* Still preserve original failure. */ }
        // Accepted I/O may settle later; revocation does not roll it back.
        closeEvents(1);
    }
    async function drain({timeoutMs, assertActive = () => {}}) {
        if (failed) throw failure;
        if (state !== 'frozen') throw new Error('Browser freeze required');
        if (!Number.isSafeInteger(timeoutMs) || timeoutMs < 1 || typeof assertActive !== 'function') throw new TypeError('Invalid browser drain budget');
        const end = Date.now() + timeoutMs;
        const assertPhase = () => {
            if (failed) throw failure;
            if (state !== 'frozen') throw new Error('Browser no longer owns completion');
            assertActive();
            if (Date.now() >= end) throw new Error('Browser deadline exceeded');
            identity();
            inputIdentity();
        };
        try {
            assertPhase();
            const generated = await drainGeneration({timeoutMs: end - Date.now()});
            assertPhase();
            if (generated?.scope !== 'explicit-generation-children-only' || generated.productionEligible !== false) throw new Error('Invalid generation receipt');
            const scheduled = await drainScheduler();
            assertPhase(); saved(scheduled, 'server-save-only');
            if (scheduled.unresolved !== 0) throw new Error('Unresolved scheduled saves');
            const edited = await completeEdit({assertActive: assertPhase});
            assertPhase();
            sync(() => assertCompleted(edited), 'edit-receipt');
            saved(edited, 'message-edit-prerequisite');
            if (edited.productionEligible !== false || edited.fullApplicationConsistency !== false) throw new Error('Invalid edit scope');
            const events = await closeEvents(Math.max(1, end - Date.now()));
            assertPhase();
            if (events?.schema !== 1 || events.scope !== 'shared-core-events-only' || events.productionEligible !== false
                || events.fullStateComplete !== false) throw new Error('Invalid scoped event result');
            const cached = await drainCache({timeoutMs: end - Date.now()});
            assertPhase();
            sync(() => assertCache(cached), 'cache-receipt');
            if (cached?.schema !== 1 || cached.scope !== 'token-and-itemized-cache-only'
                || cached.productionEligible !== false || cached.fullStateComplete !== false) throw new Error('Invalid cache scope');
            assertPhase();
            const drafted = await drainDraft({timeoutMs: end - Date.now()});
            assertPhase();
            sync(() => assertDraft(drafted), 'draft-receipt');
            if (drafted?.schema !== 1 || drafted.scope !== 'composer-localStorage-only'
                || drafted.productionEligible !== false || drafted.fullStateComplete !== false || drafted.exportReady !== false) throw new Error('Invalid draft scope');
            assertPhase();
            const accounted = await drainAccount();
            assertPhase();
            sync(() => assertAccount(accounted), 'account-receipt');
            if (accounted?.schema !== 1 || accounted.scope !== 'account-storage-settings-only'
                || accounted.productionEligible !== false || accounted.fullStateComplete !== false || accounted.exportReady !== false) throw new Error('Invalid account scope');
            const cored = sync(drainCore, 'core-storage-drain');
            assertPhase();
            sync(() => assertCore(cored), 'core-storage-receipt');
            if (cored?.schema !== 1 || cored.scope !== 'fixed-core-storage-only' || cored.productionEligible !== false
                || cored.fullStateComplete !== false || cored.exportReady !== false) throw new Error('Invalid core storage scope');
            editReceipt = edited;
            coreReceipt = cored;
            accountReceipt = accounted;
            cacheReceipt = cached;
            draftReceipt = drafted;
            state = 'drained';
            receipt = Object.freeze({scope: 'local-browser-prerequisites', productionEligible: false});
            return receipt;
        } catch (error) { abort(error); throw failure; }
    }
    function accepts(value) {
        if (failed || state !== 'drained' || receipt === undefined || value !== receipt) return false;
        try {
            identity();
            inputIdentity();
            if(assertEventsHeld)sync(assertEventsHeld, 'held-events');
            sync(() => assertCompleted(editReceipt), 'edit-receipt');
            sync(() => assertCache(cacheReceipt), 'cache-receipt');
            sync(() => assertDraft(draftReceipt), 'draft-receipt');
            sync(() => assertAccount(accountReceipt), 'account-receipt');
            sync(() => assertCore(coreReceipt), 'core-storage-receipt');
            return !failed && state === 'drained';
        } catch (error) { abort(error); return false; }
    }
    let held;
    function acquireHold(value, {timeoutMs = 5000, signal} = {}) {
        if (held || !accepts(value)) throw new Error('Browser hold unavailable');
        if (!Number.isSafeInteger(timeoutMs) || timeoutMs < 1 || timeoutMs > 120000) throw new TypeError('Invalid browser hold timeout');
        if (signal !== undefined && !(signal instanceof AbortSignal)) throw new TypeError('Invalid cancellation signal');
        held = createLocalCustody({check: () => accepts(value), abort, timeoutMs, signal});
        return held;
    }
    return Object.freeze({freeze, drain, abort, accepts, acquireHold,
        get state() { return state; }});
}

/** Single local run, bound to one participant instance. Serialized receipts never authorize anything. */
export function createScopedContinuityController({ browser, server }) {
    const freeze = method(browser, 'freeze'), drain = method(browser, 'drain');
    const accepts = method(browser, 'accepts'), abort = method(browser, 'abort');
    const closeServer = method(server, 'stopAndDrain');
    let state = 'open', flight, result, completedBrowserReceipt, held;
    function run({timeoutMs = 5000, signal} = {}) {
        if (flight) return flight;
        if (state !== 'open') throw new Error('Continuity run already closing');
        if (!Number.isSafeInteger(timeoutMs) || timeoutMs < 1 || timeoutMs > 120000) throw new TypeError('Invalid continuity timeout');
        if (signal !== undefined && !(signal instanceof AbortSignal)) throw new TypeError('Invalid cancellation signal');
        state = 'closing';
        const end = Date.now() + timeoutMs;
        const remaining = () => Math.max(1, end - Date.now());
        const assertActive = () => {
            if (state !== 'closing') throw new Error('Continuity run no longer owns completion');
            if (signal?.aborted) throw new Error('Continuity cancelled');
            if (Date.now() >= end) throw new Error('Continuity deadline exceeded');
        };
        let timer, listener, serverFlight;
        const close = () => {
            // Failure also closes server admission, without claiming final save succeeded.
            if (!serverFlight) { serverFlight = Promise.resolve().then(() => closeServer({timeoutMs: remaining()})); serverFlight.catch(() => {}); }
            return serverFlight;
        };
        const fail = error => {
            state = 'failed';
            try { abort(error); } catch { /* Still close the server. */ }
            close();
            throw error;
        };
        // Create the public flight before invoking any participant to fence reentry.
        const start = deferred();
        const deadline = new Promise((_, reject) => {
            timer = setTimeout(() => reject(new Error('Continuity deadline exceeded')), timeoutMs);
            if (signal) {
                listener = () => reject(new Error('Continuity cancelled'));
                signal.addEventListener('abort', listener, {once: true});
                if (signal.aborted) listener();
            }
        });
        const work = start.promise.then(async outcome => {
            if (!outcome.ok) throw outcome.error;
            assertActive();
            const browserReceipt = await drain({timeoutMs: remaining(), assertActive});
            assertActive();
            if (!accepts(browserReceipt)) throw new Error('Foreign browser receipt');
            assertActive();
            const serverReceipt = await close();
            assertActive();
            if (!accepts(browserReceipt)) throw new Error('Revoked browser receipt');
            assertActive();
            if (serverReceipt?.kind !== 'scoped-server-drain-result' || serverReceipt.productionEligible !== false
                || serverReceipt.fullApplicationConsistency !== false || serverReceipt.scopes?.length !== 9) throw new Error('Invalid scoped server result');
            result = Object.freeze({schema: 1, kind: 'local-scoped-continuity-result', productionEligible: false,
                fullApplicationConsistency: false, exportReady: false, gaps,
                scopes: Object.freeze(['local-browser-prerequisites', ...serverReceipt.scopes.map(x => x.scope)])});
            assertActive();
            completedBrowserReceipt = browserReceipt;
            state = 'drained';
            return result;
        });
        flight = Promise.race([work, deadline]).catch(fail).finally(() => {
            clearTimeout(timer); if (listener) signal?.removeEventListener('abort', listener);
        });
        try { sync(freeze, 'browser'); assertActive(); start.resolve({ok: true}); }
        catch (error) { start.resolve({ok: false, error}); }
        return flight;
    }
    function acceptsResult(value) {
        if (result === undefined || state !== 'drained' || value !== result) return false;
        try {
            if (!sync(() => accepts(completedBrowserReceipt), 'browser-receipt')) throw new Error('Revoked browser receipt');
            return state === 'drained';
        } catch (error) {
            state = 'failed';
            try { abort(error); } catch { /* Revocation stays terminal. */ }
            return false;
        }
    }
    // In-process custody only. Never serialize this object or treat its existence
    // as a browser/network/native source proof. One nonrenewable hold per run.
    function acquireHold(value, {timeoutMs = 5000, signal} = {}) {
        if (held || !acceptsResult(value)) throw new Error('Continuity hold unavailable');
        if (!Number.isSafeInteger(timeoutMs) || timeoutMs < 1 || timeoutMs > 120000)
            throw new TypeError('Invalid continuity hold timeout');
        if (signal !== undefined && !(signal instanceof AbortSignal)) throw new TypeError('Invalid cancellation signal');
        held = createLocalCustody({check: () => acceptsResult(value),
            abort(error) { state = 'failed'; abort(error); }, timeoutMs, signal});
        return held;
    }
    function acceptsHold(value) {
        if (!held || value !== held) return false;
        try { value.assertCurrent(); return true; } catch { return false; }
    }
    return Object.freeze({run, accepts: acceptsResult, acquireHold, acceptsHold,
        get state() { return state; }});
}

// Local only: never turn this closure into a serializable authority.
function createLocalCustody({check, abort, timeoutMs, signal}) {
    const clock = () => performance.now();
        const started = clock(), expires = started + timeoutMs;
        let last = started, active = true, timer, listener;
        const revoke = error => {
            if (!active) return;
            active = false;
            clearTimeout(timer);
            if (listener) signal?.removeEventListener('abort', listener);
            try { abort(error); } catch { /* Custody is already revoked. */ }
        };
        function assertCurrent() {
            const now = clock();
            if (!active || !Number.isFinite(now) || now < last || now >= expires || signal?.aborted || !check()) {
                revoke(new Error('Continuity hold revoked'));
                throw new Error('Continuity hold revoked');
            }
            last = now;
            return true;
        }
        const held = Object.freeze({
            productionEligible: false, exportReady: false,
            scope: 'local-scoped-continuity-custody-only',
            assertCurrent,
            release() { revoke(new Error('Continuity hold released')); },
        });
        listener = () => revoke(new Error('Continuity hold cancelled'));
        signal?.addEventListener('abort', listener, {once: true});
        timer = setTimeout(() => revoke(new Error('Continuity hold expired')), timeoutMs);
        assertCurrent();
        return held;
}
