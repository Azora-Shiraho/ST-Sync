'use strict';

const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');
const crypto = require('node:crypto');

const root = __dirname;
const port = Number(process.env.STSYNC_PROXY_PORT || 38571);
const tokenPath = path.join(root, 'auth.token');
const logPath = path.join(root, 'proxy.log');
const token = fs.readFileSync(tokenPath, 'utf8').trim();

function log(message) {
  const line = `${new Date().toISOString()} ${message}\n`;
  try { fs.appendFileSync(logPath, line, { mode: 0o600 }); } catch (_) {}
}

function authorized(request) {
  const provided = (request.headers.authorization || '').replace(/^Bearer\s+/i, '');
  const left = Buffer.from(provided);
  const right = Buffer.from(token);
  return left.length === right.length && crypto.timingSafeEqual(left, right);
}

function send(response, status, value) {
  response.writeHead(status, { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store' });
  response.end(JSON.stringify(value));
}

const server = http.createServer((request, response) => {
  if (!authorized(request)) {
    log('unauthorized request rejected');
    return send(response, 401, { error: 'unauthorized' });
  }
  if (request.method === 'GET' && request.url === '/v1/health') {
    return send(response, 200, { service: 'stsync-termux-proxy', protocol: 1, pid: process.pid, ready: true });
  }
  if (request.method === 'GET' && request.url === '/v1/capabilities') {
    return send(response, 200, { protocol: 1, operations: ['runtime.inspect', 'proxy.logs', 'proxy.shutdown'] });
  }
  if (request.method === 'GET' && request.url === '/v1/runtime') {
    return send(response, 200, {
      node: process.version,
      home: process.env.HOME || '',
      prefix: process.env.PREFIX || '',
      workingDirectory: root,
      port,
    });
  }
  if (request.method === 'GET' && request.url === '/v1/logs') {
    const lines = fs.existsSync(logPath) ? fs.readFileSync(logPath, 'utf8').trimEnd().split('\n').slice(-100) : [];
    return send(response, 200, { lines });
  }
  if (request.method === 'POST' && request.url === '/v1/shutdown') {
    log('authenticated shutdown requested');
    send(response, 202, { accepted: true });
    setTimeout(() => server.close(() => process.exit(0)), 50).unref();
    return;
  }
  return send(response, 404, { error: 'unsupported operation' });
});

server.on('error', error => {
  log(`server error: ${error.code || error.name}`);
  process.exitCode = 1;
});
server.listen(port, '127.0.0.1', () => log(`proxy ready on loopback port ${port}`));
