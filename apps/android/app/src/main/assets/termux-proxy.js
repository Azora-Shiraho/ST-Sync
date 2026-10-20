'use strict';

const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');
const crypto = require('node:crypto');

const root = __dirname;
const port = Number(process.env.STSYNC_PROXY_PORT || 38571);
const tokenPath = path.join(root, 'auth.token');
const logPath = path.join(root, 'proxy.log');
const taskPath = path.join(root, 'tasks.json');
const token = fs.readFileSync(tokenPath, 'utf8').trim();
const taskLimit = 128;
const terminalTaskStates = new Set(['succeeded', 'failed', 'cancelled']);
const tasks = new Map();

function persistTasks() {
  const temporary = `${taskPath}.${process.pid}.tmp`;
  const records = [...tasks.values()].slice(-taskLimit);
  fs.writeFileSync(temporary, JSON.stringify({ version: 1, tasks: records }), { mode: 0o600 });
  fs.chmodSync(temporary, 0o600);
  fs.renameSync(temporary, taskPath);
  fs.chmodSync(taskPath, 0o600);
}

function loadTasks() {
  if (!fs.existsSync(taskPath)) return;
  try {
    const saved = JSON.parse(fs.readFileSync(taskPath, 'utf8'));
    if (saved.version !== 1 || !Array.isArray(saved.tasks)) throw new Error('invalid task store');
    for (const task of saved.tasks.slice(-taskLimit)) {
      if (!task || typeof task.id !== 'string' || task.id.length > 64) continue;
      if (!terminalTaskStates.has(task.state)) {
        task.state = 'waiting_recovery';
        task.detail = '代理重启后等待核对；未自动重放该操作。';
        task.updatedAt = new Date().toISOString();
      }
      tasks.set(task.id, task);
    }
    persistTasks();
  } catch (_) {
    log('task store could not be recovered');
  }
}

function submitTask(request, response) {
  if (request.method !== 'POST') return false;
  let body = '';
  request.on('data', chunk => {
    body += chunk;
    if (body.length > 4096) request.destroy();
  });
  request.on('end', () => {
    let input;
    try { input = JSON.parse(body || '{}'); } catch (_) {
      return send(response, 400, { error: 'invalid task request' });
    }
    if (input.operation !== 'runtime.inspect') {
      return send(response, 400, { error: 'unsupported task operation' });
    }
    if (tasks.size >= taskLimit) {
      for (const [id, task] of tasks) {
        if (terminalTaskStates.has(task.state)) tasks.delete(id);
        if (tasks.size < taskLimit) break;
      }
    }
    if (tasks.size >= taskLimit) return send(response, 429, { error: 'task store is full' });
    const now = new Date().toISOString();
    const task = {
      id: crypto.randomUUID(), operation: input.operation,
      state: 'submitted', submittedAt: now, updatedAt: now,
      detail: '已提交，等待执行。', result: null,
    };
    tasks.set(task.id, task);
    persistTasks();
    send(response, 202, task);
    setImmediate(() => {
      if (task.state !== 'submitted') return;
      task.state = 'running';
      task.startedAt = new Date().toISOString();
      task.updatedAt = task.startedAt;
      task.detail = '正在检查 Termux 运行环境。';
      persistTasks();
      try {
        task.result = {
          node: process.version,
          prefix: process.env.PREFIX || '',
          workingDirectory: root,
          proxyPid: process.pid,
        };
        task.state = 'succeeded';
        task.detail = '运行环境检查完成。';
      } catch (error) {
        task.state = 'failed';
        task.detail = `运行环境检查失败：${error.code || error.name}`;
      }
      task.updatedAt = new Date().toISOString();
      persistTasks();
    });
  });
  return true;
}

loadTasks();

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
    return send(response, 200, { protocol: 1, operations: ['runtime.inspect', 'task.submit', 'task.query', 'task.cancel', 'proxy.logs', 'proxy.shutdown'] });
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
  if (request.method === 'POST' && request.url === '/v1/tasks') return submitTask(request, response);
  if (request.method === 'GET' && request.url === '/v1/tasks') {
    return send(response, 200, { tasks: [...tasks.values()].slice(-taskLimit) });
  }
  const taskRoute = request.url.match(/^\/v1\/tasks\/([a-f0-9-]{36})$/i);
  if (taskRoute && request.method === 'GET') {
    const task = tasks.get(taskRoute[1]);
    return task ? send(response, 200, task) : send(response, 404, { error: 'task not found' });
  }
  if (taskRoute && request.method === 'DELETE') {
    const task = tasks.get(taskRoute[1]);
    if (!task) return send(response, 404, { error: 'task not found' });
    if (task.state !== 'submitted') return send(response, 409, { error: 'host task is no longer waiting to start', task });
    task.state = 'cancelled';
    task.detail = '任务已在宿主执行前取消。';
    task.updatedAt = new Date().toISOString();
    persistTasks();
    return send(response, 200, task);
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
