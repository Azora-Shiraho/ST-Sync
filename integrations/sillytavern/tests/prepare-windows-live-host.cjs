// Fresh synthetic Windows fixture only. Never load existing user profiles.
'use strict';
const fs = require('node:fs'), path = require('node:path'), crypto = require('node:crypto'), os = require('node:os');
const { pathToFileURL } = require('node:url');
(async () => {
    if (process.argv.length !== 4) throw Error('fixture-root-and-port-required');
    const root = fs.realpathSync(process.argv[2]), port = Number(process.argv[3]);
    if (path.dirname(root).toLowerCase() !== fs.realpathSync(os.tmpdir()).toLowerCase() ||
        !/^stsync-live-host-[0-9a-f]{32}$/.test(path.basename(root)) ||
        !Number.isSafeInteger(port) || port < 1024 || port > 65535) throw Error('fresh-temp-fixture-required');
    const tavern = path.join(root, 'tavern'), dataRoot = path.join(root, 'data');
    const configPath = path.join(dataRoot, 'config.yaml');
    if (fs.lstatSync(tavern).isSymbolicLink() || path.dirname(fs.realpathSync(tavern)).toLowerCase() !== root.toLowerCase())
        throw Error('fixture-tavern-outside-root');
    for (const item of ['data','run-store','host.log','started.json','result.json','drain.request','login.json','fixture-marker.txt']) {
        if (fs.existsSync(path.join(root,item))) throw Error('fresh-fixture-required');
    }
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
    // Only the new synthetic account uses this fixed transparent image. Private
    // user /backgrounds routes remain behind the page-ticket fence.
    const transparentPath = path.join(tavern, 'default/content/backgrounds/__transparent.png');
    for (const entry of [path.dirname(transparentPath), transparentPath]) {
        if (fs.lstatSync(entry).isSymbolicLink()) throw Error('transparent-source-symlink-rejected');
    }
    const transparentBytes = fs.readFileSync(transparentPath);
    if (transparentBytes.length !== 68 || crypto.createHash('sha256').update(transparentBytes).digest('hex') !==
        '63ef318d96b5d0d0ceba6e04a4e622b1158335cdc67c49e27839132c6f655058') throw Error('transparent-source-identity-mismatch');
    const syntheticSettings = JSON.parse(fs.readFileSync(path.join(tavern, 'default/content/settings.json'), 'utf8'));
    syntheticSettings.background = { ...(syntheticSettings.background || {}), name: '__transparent.png',
        url: 'url("data:image/png;base64,' + transparentBytes.toString('base64') + '")' };
    // Fixed synthetic test inputs, not evidence that the create/configure UI passed.
    syntheticSettings.main_api = 'textgenerationwebui';
    syntheticSettings.active_character = 'STSync isolated QA.png';
    syntheticSettings.active_group = null;
    syntheticSettings.textgenerationwebui_settings = { ...(syntheticSettings.textgenerationwebui_settings || {}),
        type: 'generic', generic_model: 'stsync-isolated-qa', streaming: false, bypass_status_check: false,
        server_urls: { generic: 'http://127.0.0.1:18895' } };
    fs.writeFileSync(path.join(dataRoot, user, 'settings.json'), JSON.stringify(syntheticSettings), { flag: 'wx', mode: 0o600 });
    const fixtureCharacter = { name: 'STSync isolated QA', description: 'Synthetic local-only diagnostic character.',
        personality: '', scenario: '', first_mes: 'Synthetic diagnostic ready. Send a message to the local fixture.',
        mes_example: '', creator_notes: 'Test preparation only; not UI creation acceptance.', system_prompt: '',
        post_history_instructions: '', alternate_greetings: [], tags: [], creator: 'ST-Sync isolated QA', character_version: '1', extensions: {} };
    const card = { ...fixtureCharacter, spec: 'chara_card_v2', spec_version: '2.0', data: fixtureCharacter };
    const characterParser = await import(pathToFileURL(path.join(tavern, 'src/character-card-parser.js')).href);
    const characterBytes = characterParser.write(transparentBytes, JSON.stringify(card));
    if (JSON.parse(characterParser.read(characterBytes)).data.name !== fixtureCharacter.name) throw Error('fixture-character-roundtrip');
    fs.mkdirSync(path.join(dataRoot, user, 'characters'), { mode: 0o700 });
    fs.writeFileSync(path.join(dataRoot, user, 'characters/STSync isolated QA.png'), characterBytes, { flag: 'wx', mode: 0o600 });
    const origin = 'http://127.0.0.1:' + port;
    const config = { dataRoot, listen: false, listenAddress: { ipv4: '127.0.0.1', ipv6: '[::1]' }, protocol: { ipv4: true, ipv6: false },
        browserLaunch: { enabled: false }, port, heartbeatInterval: 1, enableUserAccounts: true, disableCsrfProtection: false,
        securityOverride: false, enableServerPlugins: false, enableServerPluginsAutoUpdate: false, enableDownloadableTokenizers: false,
        extensions: { enabled: false, autoUpdate: false, models: { autoDownload: false } }, skipContentCheck: true,
        logging: { enableAccessLog: false }, requestProxy: { enabled: false }, enableCorsProxy: false };
    fs.writeFileSync(configPath, JSON.stringify(config), { flag: 'wx', mode: 0o600 });
    // This random password belongs only to this disposable local test account.
    // Keep it local; do not put it into logs, evidence archives, or source commits.
    fs.writeFileSync(path.join(root, 'login.json'), JSON.stringify({user, password, url:origin + '/'}), {flag:'wx',mode:0o600});
    fs.writeFileSync(path.join(root, 'fixture-marker.txt'), 'STSYNC_PRIVATE_LIVE_FIXTURE_V1\n', {flag:'wx',mode:0o600});
    console.log('Synthetic fixture prepared; local login.json contains disposable credentials.');
})().catch(error => { console.error(error.message); process.exitCode = 1; });
