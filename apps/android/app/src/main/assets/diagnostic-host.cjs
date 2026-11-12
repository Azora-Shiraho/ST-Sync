// Fixed isolated host. No caller-selected root, scripts, account or session.
'use strict';
const fs = require('node:fs'), path = require('node:path'), crypto = require('node:crypto');
const { pathToFileURL } = require('node:url');
const root = __dirname, tavern = path.join(root, 'tavern'), dataRoot = path.join(root, 'data');
const configPath = path.join(root, 'config.json');
process.exitCode = 1;
for (const name of ['log','warn','error','info','debug']) console[name] = () => {};
function notify(message) {
    if (!process.connected || !process.channel || typeof process.send !== 'function') throw Error('private-ipc-required');
    if (!process.send(message, error => { if (error) process.kill(process.pid, 'SIGTERM'); })) throw Error('private-ipc-backpressure');
}
(async () => {
    if (!process.connected || !process.channel || typeof process.send !== 'function') throw Error('private-ipc-required');
    if (!/^[a-f0-9-]{36}$/.test(path.basename(root)) || path.basename(path.dirname(root)) !== 'private-command' ||
        path.basename(path.dirname(path.dirname(root))) !== 'diagnostics') throw Error('isolated-root-required');
    for (const file of [root,tavern,path.join(root,'launch.json')]) if (fs.lstatSync(file).isSymbolicLink()) throw Error('symlink-rejected');
    const launchBytes = fs.readFileSync(path.join(root, 'launch.json'));
    if (launchBytes.length > 128) throw Error('launch-budget');
    const launch = JSON.parse(launchBytes);
    if (Object.keys(launch).sort().join() !== 'port,schema' || launch.schema !== 1 ||
        !Number.isSafeInteger(launch.port) || launch.port < 1024 || launch.port > 65535) throw Error('invalid-launch');
    // Fresh account/data only. No import of previous profiles, credentials or chats.
    fs.mkdirSync(dataRoot, { mode: 0o700 });
    // skipContentCheck is deliberate: seed only this pinned default CSS into
    // the fresh diagnostic root, never import an existing user's stylesheet.
    const cssSource = path.join(tavern, 'default/content/user.css');
    for (const entry of [path.join(tavern, 'default'), path.join(tavern, 'default/content'), cssSource]) {
        if (fs.lstatSync(entry).isSymbolicLink()) throw Error('css-source-symlink-rejected');
    }
    const cssBytes = fs.readFileSync(cssSource);
    if (cssBytes.length !== 30 || crypto.createHash('sha256').update(cssBytes).digest('hex') !==
        '27c9cd8a9a93e8d8fa487116153c03b36ee383ff77068664529a545d556169cf') throw Error('css-source-identity-mismatch');
    fs.mkdirSync(path.join(dataRoot, '_css'), { mode: 0o700 });
    fs.writeFileSync(path.join(dataRoot, '_css/user.css'), cssBytes, { flag: 'wx', mode: 0o600 });
    const load = require('node:module').createRequire(path.join(tavern, 'package.json'));
    const storage = load('node-persist');
    const user = 'runtime-fixture', password = crypto.randomBytes(24).toString('base64url');
    const salt = crypto.randomBytes(16).toString('base64');
    const store = storage.create({ dir: path.join(dataRoot, '_storage'), ttl: false, expiredInterval: 0, writeQueue: false });
    await store.init();
    await store.setItem('user:' + user, { handle: user, name: 'ST-Sync isolated diagnostic', created: Date.now(),
        password: crypto.scryptSync(password.normalize(), salt, 64).toString('base64'), salt, enabled: true, admin: true });
    store.stopWriteQueueInterval(); store.stopExpiredKeysInterval();
    fs.mkdirSync(path.join(dataRoot, user), { mode: 0o700 });
    fs.copyFileSync(path.join(tavern, 'default/content/settings.json'), path.join(dataRoot, user, 'settings.json'), fs.constants.COPYFILE_EXCL);
    const port = launch.port, origin = 'http://127.0.0.1:' + port;
    const config = { dataRoot, listen: false, listenAddress: { ipv4: '127.0.0.1', ipv6: '[::1]' }, protocol: { ipv4: true, ipv6: false },
        browserLaunch: { enabled: false }, port, heartbeatInterval: 1, enableUserAccounts: true, disableCsrfProtection: false,
        securityOverride: false, enableServerPlugins: false, enableServerPluginsAutoUpdate: false, enableDownloadableTokenizers: false,
        extensions: { enabled: false, autoUpdate: false, models: { autoDownload: false } }, skipContentCheck: true,
        logging: { enableAccessLog: false }, requestProxy: { enabled: false }, enableCorsProxy: false };
    fs.writeFileSync(configPath, JSON.stringify(config), { flag: 'wx', mode: 0o600 });
    process.env.STSYNC_OFFLINE_SCOPED_DRAIN = '1'; process.env.STSYNC_OFFLINE_SCOPED_COMMAND = '1';
    process.env.STSYNC_OFFLINE_PRIVATE_PARENT = '1'; process.env.STSYNC_OFFLINE_CONTROL_ORIGIN = origin;
    delete process.env.STSYNC_OFFLINE_CONTROL_TRANSPORT;
    const events = await import(pathToFileURL(path.join(tavern, 'src/server-events.js')).href);
    events.serverEvents.once(events.EVENT_NAMES.SERVER_STARTED, () => {
        notify({ kind: 'diagnostic-login', user, password, url: origin + '/', productionEligible: false });
    });
    process.argv = ['node', path.join(tavern, 'server.js'), '--configPath', configPath, '--dataRoot', dataRoot,
        '--port', String(port), '--listen', 'false', '--listenAddressIPv4', '127.0.0.1', '--enableIPv4', 'true',
        '--enableIPv6', 'false', '--browserLaunchEnabled', 'false'];
    await import(pathToFileURL(path.join(tavern, 'server.js')).href);
})().catch(() => {
    try { notify({ kind: 'diagnostic-failed', reason: 'isolated-startup-failed', productionEligible: false }); } catch {}
    process.exitCode = 1;
    if (process.connected) process.disconnect();
});
