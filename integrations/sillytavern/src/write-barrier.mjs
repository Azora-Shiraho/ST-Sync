import { randomUUID } from 'node:crypto';

export class BarrierError extends Error {
    constructor(code) { super(code); this.name = 'BarrierError'; this.code = code; }
}

const fail = code => { throw new BarrierError(code); };
const saved = result => result?.status === 'saved';
const identity = value => JSON.stringify([value.id, value.kind, value.revision, value.scope]);

/**
 * Offline candidate, not a production source-proof issuer or HTTP API.
 * All calls are trusted in-process integration calls. Descriptors must come from
 * a verified loader, not plugin self-report or a browser request body.
 */
export class WriteBarrier {
    #instance;
    #boot = randomUUID();
    #epoch = 0n;
    #state = 'open';
    #expected;
    #participants = new Map();
    #pages = new Set();
    #permits = new Map();
    #handles = new Map();
    #active = new Set();
    #fault = null;
    #cycle = null;
    #seal = null;

    constructor({ instanceId, supportedParticipants }) {
        if (typeof instanceId !== 'string' || !instanceId || !Array.isArray(supportedParticipants)) fail('invalid-configuration');
        this.#instance = instanceId;
        this.#expected = new Map();
        for (const descriptor of supportedParticipants) {
            if (!descriptor || !['core', 'frontend-extension', 'server-plugin', 'database'].includes(descriptor.kind)
                || !['id', 'revision', 'scope'].every(key => typeof descriptor[key] === 'string' && descriptor[key])
                || this.#expected.has(descriptor.id)) fail('invalid-participant');
            this.#expected.set(descriptor.id, identity(descriptor));
        }
        if (!this.#expected.size) fail('empty-inventory');
    }

    get status() {
        return Object.freeze({ state: this.#state, epoch: this.#epoch.toString(), active: this.#active.size,
            pendingDocuments: this.#permits.size, fault: this.#fault });
    }

    #block(code) {
        this.#fault ??= code;
        this.#state = 'failed';
        this.#seal = null;
    }

    registerParticipant(descriptor, adapter) {
        if (this.#state !== 'open' || this.#cycle) fail('registration-closed');
        if (this.#expected.get(descriptor?.id) !== identity(descriptor ?? {}) || this.#participants.has(descriptor.id)) {
            this.#block('unsupported-inventory');
            fail('unsupported-inventory');
        }
        const handle = this.#register(adapter, 'participant');
        this.#participants.set(descriptor.id, handle);
        return handle;
    }

    #register(adapter, kind) {
        if (!adapter || typeof adapter.suspend !== 'function' || typeof adapter.prepare !== 'function' || typeof adapter.flush !== 'function') fail('missing-adapter-hooks');
        const handle = Object.freeze({});
        // Copy methods now so mutating the caller's object cannot change a sealed roster.
        this.#handles.set(handle, { kind, epoch: this.#epoch, suspend: adapter.suspend.bind(adapter), prepare: adapter.prepare.bind(adapter), flush: adapter.flush.bind(adapter) });
        return handle;
    }

    /** Must be called by the document loader before any state-bearing page is served. */
    issueDocumentPermit({ scope } = {}) {
        if (this.#state !== 'open' || this.#cycle) fail('registration-closed');
        if (typeof scope !== 'string' || !scope) fail('invalid-page-scope');
        const permit = Object.freeze({});
        this.#permits.set(permit, { epoch: this.#epoch, scope });
        return permit;
    }

    registerPage(permit, adapter) {
        if (this.#state !== 'open' || this.#cycle || !this.#permits.has(permit)
            || this.#permits.get(permit).epoch !== this.#epoch) fail('stale-document');
        const handle = this.#register(adapter, 'page');
        this.#handles.get(handle).scope = this.#permits.get(permit).scope;
        this.#permits.delete(permit);
        this.#pages.add(handle);
        return handle;
    }

    #check(handle, permit) {
        const record = this.#handles.get(handle);
        if (!record || record.epoch !== this.#epoch) fail('stale-writer');
        if (this.#state === 'open' && !this.#cycle && permit === undefined) return;
        if (this.#state === 'closing' && permit === this.#cycle && permit !== null) return;
        fail('admission-closed');
    }

    /** Track the complete business operation, not the response's finish/close event. */
    run(handle, operation) { return this.#run(handle, operation, undefined); }

    #run(handle, operation, permit) {
        this.#check(handle, permit);
        if (typeof operation !== 'function') fail('invalid-operation');
        const job = Promise.resolve().then(() => this.#structured(operation));
        this.#active.add(job);
        job.then(() => this.#active.delete(job), () => {
            this.#active.delete(job);
            this.#block('write-failed');
        });
        return job;
    }

    async #structured(operation) {
        let accepting = true;
        const children = [];
        const context = Object.freeze({
            child: task => {
                if (!accepting) fail('operation-already-returned');
                const promise = this.#structured(task);
                children.push(promise);
                // The owner propagates failure even when the caller omits await.
                promise.catch(() => {});
                return promise;
            },
        });
        let value;
        let error;
        let didThrow = false;
        try { value = await operation(context); } catch (caught) { didThrow = true; error = caught; }
        accepting = false;
        const results = await Promise.allSettled(children);
        const rejected = results.find(result => result.status === 'rejected');
        if (didThrow) throw error;
        if (rejected) throw rejected.reason;
        return value;
    }

    async quiesce({ timeoutMs = 5000 } = {}) {
        if (this.#state !== 'open' || this.#cycle) fail('quiesce-already-started');
        if (!Number.isSafeInteger(timeoutMs) || timeoutMs < 1) fail('invalid-timeout');
        // Close admission synchronously, before the first await.
        this.#state = 'closing';
        this.#cycle = Object.freeze({});
        const cycle = this.#cycle;
        if (this.#participants.size !== this.#expected.size || this.#permits.size) {
            this.#block(this.#permits.size ? 'unregistered-document' : 'incomplete-inventory');
            fail(this.#fault);
        }
        const roster = [...this.#participants.values(), ...this.#pages];
        const scopes = [...this.#pages].map(handle => this.#handles.get(handle).scope);
        if (new Set(scopes).size !== scopes.length) {
            this.#block('overlapping-page-scope');
            fail('overlapping-page-scope');
        }
        try {
            for (const handle of roster) {
                // Suspension must be synchronous: no writes may slip past an await.
                const stopped = this.#handles.get(handle).suspend();
                if (stopped && typeof stopped.then === 'function') {
                    // Reject asynchronous suspension without leaking its rejection.
                    Promise.resolve(stopped).catch(() => {});
                    fail('suspend-not-stopped');
                }
                if (stopped?.status !== 'stopped') fail('suspend-not-stopped');
            }
        } catch (error) {
            this.#block(error?.code ?? 'suspend-failed');
            throw error;
        }
        let timer;
        const deadline = new Promise((_, reject) => {
            timer = setTimeout(() => { this.#block('quiesce-timeout'); reject(new BarrierError('quiesce-timeout')); }, timeoutMs);
        });
        const execute = async () => {
            const invoke = async (handle, stage) => {
                const record = this.#handles.get(handle);
                // The preparation callback must freeze UI/schedulers before final saves.
                const result = await this.#run(handle, () => record[stage](Object.freeze({
                    run: operation => this.#run(handle, operation, cycle),
                })), cycle);
                if (!saved(result)) fail(`${stage}-not-saved`);
            };
            // Drain prior writes before final saves so an older write cannot finish last.
            await this.#drain();
            const preparation = await Promise.allSettled(roster.map(handle => invoke(handle, 'prepare')));
            const preparationFailure = preparation.find(result => result.status === 'rejected');
            if (preparationFailure) throw preparationFailure.reason;
            await this.#drain();
            const flushing = await Promise.allSettled(roster.map(handle => invoke(handle, 'flush')));
            const flushFailure = flushing.find(result => result.status === 'rejected');
            if (flushFailure) throw flushFailure.reason;
            await this.#drain();
            if (this.#state !== 'closing' || this.#fault || this.#cycle !== cycle) fail('quiesce-invalidated');
            this.#state = 'frozen';
            this.#seal = Object.freeze({ kind: 'app-quiescence-candidate', instanceId: this.#instance,
                bootId: this.#boot, epoch: this.#epoch.toString(), participants: this.#participants.size,
                pages: this.#pages.size, productionEligible: false });
            return this.#seal;
        };
        try { return await Promise.race([execute(), deadline]); }
        catch (error) { this.#block(error?.code ?? 'quiesce-failed'); throw error; }
        finally { clearTimeout(timer); }
    }

    async #drain() {
        while (this.#active.size) await Promise.allSettled([...this.#active]);
        if (this.#fault) fail(this.#fault);
    }

    /** Old handles remain revoked. All pages reload and all adapters re-register. */
    resume(seal) {
        if (this.#state !== 'frozen' || seal !== this.#seal || this.#active.size) fail('invalid-resume');
        this.#epoch += 1n;
        this.#handles.clear();
        this.#participants.clear();
        this.#pages.clear();
        this.#permits.clear();
        this.#seal = null;
        this.#cycle = null;
        this.#state = 'open';
    }
}
