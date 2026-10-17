'use strict';
// Real legacy implementation, isolated data/config and ephemeral credentials.
// Usage: node legacy-agent.cjs <legacy repository> <dedicated data root>
const path = require('node:path');
const crypto = require('node:crypto');
const fs = require('node:fs/promises');
const [legacyRoot, dataRoot] = process.argv.slice(2);
if (!legacyRoot || !dataRoot) throw new Error('dedicated paths required');
const { defaults } = require(path.resolve(legacyRoot, 'src/shared/config.js'));
const { Agent } = require(path.resolve(legacyRoot, 'src/agent/server.js'));
const http = require('node:http');
(async () => {
    const cfg = defaults('agent');
    cfg.roots.phone.path = path.resolve(dataRoot);
    cfg.agent = { listen: '127.0.0.1', port: 0 };
    cfg.stavern.autoStart = false;
    cfg.auth.username = 'acceptance';
    cfg.auth.password = crypto.randomBytes(24).toString('hex');
    cfg.auth.secret = crypto.randomBytes(32).toString('hex');
    cfg.ignore = ['.stsync/', 'node_modules/', '.git/'];
    process.env.STSYNC_CONFIG = path.join(dataRoot, '.stsync/isolated-config.json');
    await fs.mkdir(dataRoot, { recursive: true });
    const agent = new Agent(cfg, { log: () => {} });
    await agent.init();
    const server = http.createServer(async (req, res) => {
        // Dedicated fixture fault: close one real file response mid-stream.
        // The marker lives under the excluded test metadata directory.
        if (req.url.startsWith('/api/v1/file?')) {
            try {
                await fs.unlink(path.join(dataRoot, '.stsync/fixture-disconnect'));
                const write = res.write.bind(res);
                res.write = (...args) => {
                    const result = write(...args);
                    setImmediate(() => res.destroy());
                    return result;
                };
            } catch (error) {
                if (error.code !== 'ENOENT') {
                    res.writeHead(500);
                    res.end();
                    return;
                }
            }
        }
        agent.handle(req, res).catch(() => {
            if (!res.headersSent) res.writeHead(500);
            res.end();
        });
    });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    // Read only by the parent test process, never included in evidence logs.
    process.stdout.write(JSON.stringify({ port: server.address().port,
        username: cfg.auth.username, password: cfg.auth.password }) + '\n');
})().catch(() => { process.stderr.write('isolated legacy fixture failed\n'); process.exit(1); });
