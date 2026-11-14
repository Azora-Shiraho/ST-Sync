import test from 'node:test';
import {EventEmitter} from 'node:events';
import assert from 'node:assert/strict';
import vm from 'node:vm';
import { readFile, writeFile, mkdtemp, rm } from 'node:fs/promises';
import { join, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { tmpdir } from 'node:os';
import { createServer } from 'node:http';

if (!process.env.STSYNC_PATCHED_TREE) throw new Error('Missing actual patched tree');
const tree = resolve(process.env.STSYNC_PATCHED_TREE);
const { CandidatePageFence } = await import(pathToFileURL(join(tree, 'src/stsync/page-fence.mjs')));
const main = await readFile(join(tree, 'public/script.js'), 'utf8');
const serverMain = await readFile(join(tree, 'src/server-main.js'), 'utf8');
const helper = await readFile(join(tree, 'public/scripts/stsync-page-identity.js'), 'utf8');
const template = '<!doctype html><html><head><title>fixture</title></head><body></body></html>';
const requestFor = (handle = 'fixture-user', session = {}) => ({ user: { profile: { handle } }, session, headers: {}, method: 'GET', path: '/', url: '/' });
const extract = (text, start, end) => {
    const a = text.indexOf(start); assert.notEqual(a, -1, start);
    const b = text.indexOf(end, a); assert.notEqual(b, -1, end);
    return text.slice(a, b).replace(/export /g, '');
};
const getToken = html => html.match(/name="stsync-page-ticket" content="([A-Za-z0-9_-]{43})"/)[1];
const response = () => Object.assign(new EventEmitter(), { statusCode: 200, body: undefined, headers: {},
    status(value) { this.statusCode = value; return this; }, json(value) { this.body = value; return this; },
    set(name, value) { this.headers[name.toLowerCase()] = value; return this; },
    vary(value) { this.headers.vary = value; return this; }, type(value) { this.headers.type = value; return this; },
    send(value) { this.body = value; return this; }, redirect(value) { this.statusCode = 302; this.body = value; return this; },
    sendFile(value) { this.body = `sendFile:${value}`; return this; },
});
function browser(html) {
    let currentToken = html.includes('stsync-page-ticket') ? getToken(html) : null;
    let filter;
    const context = { document: { querySelectorAll: () => currentToken === null ? [] : [{ getAttribute: () => currentToken }] },
        token: 'existing-csrf', $: { ajaxPrefilter: fn => { filter = fn; } } };
    vm.createContext(context);
    vm.runInContext(helper.replace('export ', '') + '\n'
        + extract(main, 'const stsyncPageHeaders =', '\nexport function getSlideToggleOptions') + '\n'
        + extract(main, '$.ajaxPrefilter(', '\n/**\n * Pings the STserver'), context);
    return { context, filter, changeDOM: token => { currentToken = token; } };
}
function actualServerHooks(fence, shouldRedirectToLogin = () => false) {
    let route, paths, gate;
    const login = () => {};
    // Explicit report/control-disabled boundary: these tests cover the page/write gate only.
    const context = { process: { env: {} }, cliArgs: {},
        createPinnedScopedCommandControl() { assert.fail('Disabled command boundary must not construct a transport'); },
        stsyncPageReplacement:null, stsyncRestorePageSession:null, stsyncRestoreEnabled:false, stsyncControl: null, stsyncControlEnabled: false, stsyncPageFence: fence, cacheBuster: { middleware() {} }, shouldRedirectToLogin,
        fs: { promises: { readFile: async () => template } }, path: { join: (...parts) => parts.join('/') }, serverDirectory: '/offline',
        requireLoginMiddleware: login,
        app: { get: (registeredPaths, _, handler) => { paths = registeredPaths; route = handler; }, use: handler => { if (handler !== login) gate = handler; } },
    };
    vm.createContext(context);
    // Evaluate the actual flag/preconditions and disabled command initializer.
    vm.runInContext(extract(serverMain, 'const stsyncCommandEnabled =', 'const stsyncControlEnabled =') + '\n'
        + extract(serverMain, 'const stsyncCommand =', '// Select only after the isolated command profile') + '\n'
        + extract(serverMain, 'const stsyncPrivateHost =', '// Start only after host'), context);
    assert.equal(vm.runInContext('stsyncCommandEnabled', context), false);
    assert.equal(vm.runInContext('stsyncCommand', context), null);
    vm.runInContext(extract(serverMain, 'app.get((stsyncPageFence || stsyncRestorePageSession) ?', '\n// Callback endpoint') + '\n'
        + extract(serverMain, 'app.use(requireLoginMiddleware);', "app.post('/api/ping'"), context);
    return { route, gate, paths };
}

test('actual root loader injects one no-store document identity, including index.html alias', async () => {
    const fence = new CandidatePageFence(); const hooks = actualServerHooks(fence); const req = requestFor(); const res = response();
    await hooks.route(req, res);
    assert.equal(res.statusCode, 200); assert.equal(getToken(res.body).length, 43);
    assert.equal(res.headers['cache-control'], 'no-store, max-age=0'); assert.equal(res.headers.vary, 'Cookie');
    assert.equal(JSON.stringify(hooks.paths), '["/","/index.html"]');
    assert.equal(fence.diagnostic.documents, 1); assert.equal(fence.diagnostic.productionEligible, false);
});

test('disabled candidate preserves root sendFile and original headers', async () => {
    const hooks = actualServerHooks(null); const res = response(); await hooks.route(requestFor(), res);
    assert.equal(hooks.paths, '/'); assert.equal(res.body, 'sendFile:index.html');
    let next = false; hooks.gate({}, {}, () => { next = true; }); assert.equal(next, true);
    const page = browser(template); const headers = page.context.getRequestHeaders();
    assert.deepEqual(Object.keys(headers), ['Content-Type', 'X-CSRF-Token']);
});

test('login redirect cannot mint a document identity', async () => {
    const fence = new CandidatePageFence(); const hooks = actualServerHooks(fence, () => true); const res = response();
    await hooks.route({ url: '/?fixture=1' }, res); assert.equal(res.statusCode, 302); assert.equal(fence.diagnostic.documents, 0);
});

test('actual fetch headers and jQuery prefilter retain the original document token', () => {
    const fence = new CandidatePageFence(); const req = requestFor(); const html = fence.renderDocument(req, template);
    const page = browser(html); const original = getToken(html);
    page.changeDOM('Z'.repeat(43));
    assert.equal(page.context.getRequestHeaders()['X-STSync-Page'], original);
    const headers = page.context.getRequestHeaders({ omitContentType: true });
    assert.equal(headers['Content-Type'], undefined); assert.equal(headers['X-CSRF-Token'], 'existing-csrf');
    const ajax = {}; page.filter({}, {}, { setRequestHeader: (name, value) => { ajax[name] = value; } });
    assert.equal(ajax['X-STSync-Page'], original); assert.equal(ajax['X-CSRF-Token'], 'existing-csrf');
});

test('malformed or duplicate meta identities fail instead of creating a new token', () => {
    for (const nodes of [[{ getAttribute: () => 'bad' }], [{}, {}]]) {
        const context = { document: { querySelectorAll: () => nodes } };
        vm.createContext(context); vm.runInContext(helper.replace('export ', ''), context);
        assert.throws(() => context.captureCandidatePageHeaders(context.document), /identity/);
    }
});

test('middleware binds token to exact user and signed-session state', () => {
    const fence = new CandidatePageFence(); const req = requestFor(); const token = getToken(fence.renderDocument(req, template));
    req.headers['x-stsync-page'] = token;
    let accepted = 0; fence.middleware(req, response(), () => { accepted++; }); assert.equal(accepted, 1);
    for (const change of [
        { headers: {} }, { headers: { 'x-stsync-page': 'Z'.repeat(43) } }, { headers: { 'x-stsync-page': [token, token] } },
        { user: { profile: { handle: 'other-user' } } }, { session: {} },
    ]) {
        const res = response(); fence.middleware({ ...req, ...change }, res, () => { accepted++; });
        assert.equal(res.statusCode, 409); assert.equal(accepted, 1);
    }
});

test('document issuance requires authentication, rejects modified templates, and never silently evicts old pages', () => {
    const fence = new CandidatePageFence({ maxDocuments: 1 });
    assert.throws(() => fence.renderDocument({}, template), /authenticated-session/);
    assert.throws(() => fence.renderDocument(requestFor(), '<html></html>'), /unexpected-document/);
    const req = requestFor(); const html = fence.renderDocument(req, template);
    assert.throws(() => fence.renderDocument(req, html), /unexpected-document/);
    assert.throws(() => fence.renderDocument(req, template), /document-limit/);
    const res = response(); req.headers['x-stsync-page'] = getToken(html); let accepted = false;
    fence.middleware(req, res, () => { accepted = true; }); assert.equal(accepted, true); assert.equal(fence.diagnostic.documents, 1);
});

test('terminal closure rejects new pages, ordinary requests and old callbacks without claiming to drain them', () => {
    const fence = new CandidatePageFence(); const req = requestFor(); const html = fence.renderDocument(req, template);
    const page = browser(html); req.headers['x-stsync-page'] = page.context.getRequestHeaders()['X-STSync-Page'];
    fence.closeAdmission(); fence.closeAdmission();
    const res = response(); fence.middleware(req, res, () => assert.fail('admitted after closure'));
    assert.equal(res.statusCode, 423); assert.equal(fence.diagnostic.drainsRequests, false);
    assert.throws(() => fence.renderDocument(req, template), /admission-closed/);
    assert.equal(typeof fence.resume, 'undefined');
});

test('fresh server identity rejects a previous boot token even with unchanged session and user', () => {
    const first = new CandidatePageFence(); const req = requestFor(); const html = first.renderDocument(req, template);
    req.headers['x-stsync-page'] = getToken(html);
    const next = new CandidatePageFence(); const res = response(); next.middleware(req, res, () => assert.fail('old boot accepted'));
    assert.equal(res.statusCode, 409); assert.notEqual(first.diagnostic.bootId, next.diagnostic.bootId);
});

test('actual server placement precedes ping, proxy, multer and private route registration', () => {
    const position = serverMain.indexOf('app.use((request, response, next) => stsyncPageFence');
    assert.ok(position > serverMain.indexOf('app.use(requireLoginMiddleware);'));
    for (const fragment of ["app.post('/api/ping'", "app.use('/proxy/:url(*)'", 'app.use(stsyncUploadDrain ?', 'setupPrivateEndpoints(app);']) {
        assert.ok(position < serverMain.indexOf(fragment), fragment);
    }
    assert.ok(serverMain.includes("process.env.STSYNC_OFFLINE_PAGE_FENCE === '1'"));
});

test('isolated HTTP root and real file endpoint refuse missing/stale headers before the write path', async () => {
    const root = await mkdtemp(join(tmpdir(), 'stsync-page-http-'));
    const fence = new CandidatePageFence(); const hooks = actualServerHooks(fence); const session = {}; let writes = 0;
    const server = createServer(async (req, res) => {
        req.user = { profile: { handle: 'fixture-user' } }; req.session = session;
        const reply = { once:(name,callback)=>res.once(name,callback), status(code) { res.statusCode = code; return this; }, set(name, value) { res.setHeader(name, value); return this; },
            vary(value) { res.setHeader('Vary', value); return this; }, type() { return this; },
            send(value) { res.end(value); return this; }, json(value) { res.end(JSON.stringify(value)); return this; } };
        if (req.url === '/') return hooks.route(req, reply);
        return hooks.gate(req, reply, () => {
            void writeFile(join(root, 'settings.json'), '{"saved":true}').then(() => { writes++; res.end('saved'); });
        });
    });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    const url = `http://127.0.0.1:${server.address().port}`;
    try {
        const doc = await fetch(url); assert.equal(doc.headers.get('cache-control'), 'no-store, max-age=0');
        const page = browser(await doc.text()); const headers = page.context.getRequestHeaders();
        const missing = await fetch(url + '/api/settings/save', { method: 'POST' }); assert.equal(missing.status, 409); await missing.text();
        assert.equal(writes, 0);
        const accepted = await fetch(url + '/api/settings/save', { method: 'POST', headers }); assert.equal(accepted.status, 200); await accepted.text();
        assert.equal(writes, 1); assert.equal(await readFile(join(root, 'settings.json'), 'utf8'), '{"saved":true}');
        fence.closeAdmission();
        const late = await fetch(url + '/api/settings/save', { method: 'POST', headers }); assert.equal(late.status, 423); await late.text(); assert.equal(writes, 1);
    } finally { server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); await rm(root, { recursive: true }); }
});

test('actual candidate startup enables stats only under its explicit flag and before stats init', () => {
    const snippet = extract(serverMain, "const stsyncCommandEnabled =", '// Select only after the isolated command profile');
    for (const enabled of [false, true]) {
        let calls = 0;
        const context = vm.createContext({ path:{join:(...parts)=>parts.join('/')},cliArgs:{dataRoot:'/fixture'},UPLOADS_DIRECTORY:'uploads', process: { env: enabled ? { STSYNC_OFFLINE_STATS_DRAIN: '1' } : {} },
            createPinnedScopedCommandControl() { assert.fail('Disabled command boundary must not construct a transport'); },
            CandidatePageFence, enableStatsDrain: () => { calls++; return Object.freeze({ candidateOnly: true }); } });
        vm.runInContext(snippet.replaceAll('import.meta.url',JSON.stringify(pathToFileURL(join(tree,'src/server-main.js')).href)), context);
        assert.equal(vm.runInContext('stsyncCommandEnabled', context), false);
        assert.equal(vm.runInContext('stsyncCommand', context), null);
        assert.equal(calls, enabled ? 1 : 0);
        assert.equal(vm.runInContext('stsyncPageFence', context), null);
    }
    assert.ok(serverMain.indexOf('enableStatsDrain() : null') < serverMain.indexOf('await statsInit()'));
});

// Execute actual client entry and actual immutable document-header capture.
// HTTP/authentication are boundary doubles here, not a full runtime claim.
test('actual getClientVersion sends captured page headers and never bypasses missing/fake page fence', async () => {
    const fence=new CandidatePageFence(), req=requestFor();
    const page=browser(fence.renderDocument(req,template));
    let called=false;
    Object.assign(page.context, { console:{error(error){throw error;}}, $:()=>({text(){}}),
        fetch:async(url,options)=>{
            called=true;assert.equal(url,'/version');
            assert.equal(options.headers['Content-Type'],undefined);
            assert.equal(options.headers['X-CSRF-Token'],'existing-csrf');
            assert.equal(options.headers['X-STSync-Page'],page.context.getRequestHeaders()['X-STSync-Page']);
            let admitted=false;
            const request={...req,path:'/version',headers:{'x-stsync-page':options.headers['X-STSync-Page']}};
            fence.middleware(request,response(),()=>{admitted=true;});assert.equal(admitted,true);
            for(const headers of [{},{'x-stsync-page':'Z'.repeat(43)}]) {
                const denied=response();fence.middleware({...request,headers},denied,()=>assert.fail('unbound version request accepted'));
                assert.equal(denied.statusCode,409);assert.equal(denied.body.error,'stsync-page-reload-required');
            }
            return {json:async()=>({agent:'fixture-agent',pkgVersion:'fixture-version'})};
        }});
    vm.runInContext(extract(main,'async function getClientVersion() {','\nexport function reloadMarkdownProcessor()'),page.context);
    await vm.runInContext('getClientVersion()',page.context);
    assert.equal(called,true);assert.equal(page.context.currentVersion,'fixture-version');
    assert.equal(fence.diagnostic.state,'open');
});
