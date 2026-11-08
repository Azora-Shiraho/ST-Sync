// SPDX-License-Identifier: Apache-2.0
// Trusted local composition only. No network authority, source proof, or resume.
const gaps = Object.freeze(['complete-browser-editors-and-storage', 'all-generation-and-event-paths',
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
export function createScopedBrowserParticipant({ scheduler, generation, edit, editRoot,
    assertEventsReady, drainEvents, abortEvents, documentIdentity, currentDocument }) {
    const stopScheduler = method(scheduler, 'stop'), drainScheduler = method(scheduler, 'drain');
    const stopGeneration = method(generation, 'stop'), drainGeneration = method(generation, 'drain');
    const freezeEdit = method(edit, 'freeze'), completeEdit = method(edit, 'complete');
    const cancelEdit = method(edit, 'cancel'), assertCompleted = method(edit, 'assertCompleted');
    if (typeof assertEventsReady !== 'function' || typeof drainEvents !== 'function' || typeof abortEvents !== 'function' || typeof currentDocument !== 'function'
        || !documentIdentity || typeof documentIdentity !== 'object') throw new TypeError('Missing scoped browser capabilities');
    const identity = () => { if (currentDocument() !== documentIdentity) throw new Error('stale-browser-document'); };
    identity();
    let state = 'open', receipt, failure, failed = false, eventsFlight;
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
        for (const [name, close] of [['generation', stopGeneration], ['scheduler', stopScheduler],
            ['edit', () => freezeEdit(editRoot)]]) {
            try { sync(close, name); } catch (error) { errors.push(error); }
        }
        try { identity(); sync(assertEventsReady, 'events'); } catch (error) { errors.push(error); }
        if (errors.length) { abort(new AggregateError(errors, 'Browser freeze failed')); throw failure; }
    }
    function abort(error) {
        if (state === 'drained') return;
        state = 'failed';
        if (!failed) { failed = true; failure = error; }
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
        };
        try {
            assertPhase();
            const generated = await drainGeneration({timeoutMs});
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
            state = 'drained';
            receipt = Object.freeze({scope: 'local-browser-prerequisites', productionEligible: false});
            return receipt;
        } catch (error) { abort(error); throw failure; }
    }
    return Object.freeze({freeze, drain, abort, accepts: value => receipt !== undefined && value === receipt,
        get state() { return state; }});
}

/** Single local run, bound to one participant instance. Serialized receipts never authorize anything. */
export function createScopedContinuityController({ browser, server }) {
    const freeze = method(browser, 'freeze'), drain = method(browser, 'drain');
    const accepts = method(browser, 'accepts'), abort = method(browser, 'abort');
    const closeServer = method(server, 'stopAndDrain');
    let state = 'open', flight, result;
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
            if (serverReceipt?.kind !== 'scoped-server-drain-result' || serverReceipt.productionEligible !== false
                || serverReceipt.fullApplicationConsistency !== false || serverReceipt.scopes?.length !== 6) throw new Error('Invalid scoped server result');
            result = Object.freeze({schema: 1, kind: 'local-scoped-continuity-result', productionEligible: false,
                fullApplicationConsistency: false, exportReady: false, gaps,
                scopes: Object.freeze(['local-browser-prerequisites', ...serverReceipt.scopes.map(x => x.scope)])});
            assertActive();
            state = 'drained';
            return result;
        });
        flight = Promise.race([work, deadline]).catch(fail).finally(() => {
            clearTimeout(timer); if (listener) signal.removeEventListener('abort', listener);
        });
        try { sync(freeze, 'browser'); assertActive(); start.resolve({ok: true}); }
        catch (error) { start.resolve({ok: false, error}); }
        return flight;
    }
    return Object.freeze({run, accepts: value => result !== undefined && state === 'drained' && value === result,
        get state() { return state; }});
}
