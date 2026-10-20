'use strict';

const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');
const crypto = require('node:crypto');
const net = require('node:net');
const { spawn } = require('node:child_process');

const root = __dirname;
const port = Number(process.env.STSYNC_PROXY_PORT || 38571);
const tokenPath = path.join(root, 'auth.token');
const logPath = path.join(root, 'proxy.log');
const taskPath = path.join(root, 'tasks.json');
const tavernRoot = path.resolve(root, '..', 'tavern');
const instancePath = path.join(tavernRoot, 'instance.json');
const instanceDir = path.join(tavernRoot, 'SillyTavern-1.19.0');
const dataRoot = path.join(tavernRoot, 'data');
const configRoot = path.join(tavernRoot, 'config');
const logsRoot = path.join(tavernRoot, 'logs');
const servicePort = 18882;
const releaseTag = '1.19.0';
const releaseCommitPrefix = '7e8663c';
const repositoryUrl = 'https://github.com/SillyTavern/SillyTavern.git';
const token = fs.readFileSync(tokenPath, 'utf8').trim();
const taskLimit = 128;
const terminalTaskStates = new Set(['succeeded', 'failed', 'cancelled']);
const tasks = new Map();
const activeChildren = new Map();
const activeProcesses = new Map();
const cancelledTasks = new Set();
const proxyProtocol = 2;

function log(message) {
  try { fs.appendFileSync(logPath, `${new Date().toISOString()} ${message}\n`, { mode: 0o600 }); } catch (_) {}
}

function writeJsonAtomic(file, value) {
  fs.mkdirSync(path.dirname(file), { recursive: true, mode: 0o700 });
  const temporary = `${file}.${process.pid}.${crypto.randomUUID()}.tmp`;
  fs.writeFileSync(temporary, JSON.stringify(value, null, 2), { mode: 0o600 });
  fs.chmodSync(temporary, 0o600);
  fs.renameSync(temporary, file);
  fs.chmodSync(file, 0o600);
}

function persistTasks() {
  writeJsonAtomic(taskPath, { version: 1, tasks: [...tasks.values()].slice(-taskLimit) });
}

function ensureNotCancelled(task) {
  if (cancelledTasks.has(task.id)) throw new Error('任务已取消，宿主进程已停止。');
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
        task.detail = '应用服务已重启，正在核对专用实例状态；任务未自动重放。';
        task.updatedAt = new Date().toISOString();
      }
      tasks.set(task.id, task);
    }
    persistTasks();
  } catch (_) { log('task store could not be recovered'); }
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

function run(command, args, options = {}) {
  return new Promise((resolve, reject) => {
    const { taskId, ...spawnOptions } = options;
    const child = spawn(command, args, { ...spawnOptions, detached: true, stdio: spawnOptions.stdio || ['ignore', 'pipe', 'pipe'] });
    if (taskId) activeProcesses.set(taskId, child);
    let stdout = '';
    let stderr = '';
    child.stdout?.on('data', chunk => { stdout = (stdout + chunk).slice(-8192); });
    child.stderr?.on('data', chunk => { stderr = (stderr + chunk).slice(-8192); });
    child.once('error', error => { if (taskId) activeProcesses.delete(taskId); reject(error); });
    child.once('close', code => {
      if (taskId) activeProcesses.delete(taskId);
      if (cancelledTasks.has(taskId)) return reject(new Error('任务已取消，宿主进程已停止。'));
      code === 0 ? resolve({ stdout, stderr }) : reject(new Error((stderr || stdout || `${command} exited ${code}`).slice(-2048)));
    });
  });
}

function processStartTicks(pid) {
  const stat = fs.readFileSync(`/proc/${pid}/stat`, 'utf8');
  const close = stat.lastIndexOf(')');
  if (close < 0) throw new Error('invalid proc stat');
  return stat.slice(close + 2).trim().split(/\s+/)[19];
}

function processCommand(pid) {
  return fs.readFileSync(`/proc/${pid}/cmdline`, 'utf8').replaceAll('\0', ' ').trim();
}

function verifiedServerProcess(instance) {
  const pid = Number(instance?.process?.pid || 0);
  if (!Number.isSafeInteger(pid) || pid <= 0) return null;
  try {
    const startTicks = processStartTicks(pid);
    const command = processCommand(pid);
    if (startTicks !== String(instance.process.startTicks) || !command.includes(path.join(instanceDir, 'server.js'))) return null;
    return { pid, startTicks, command };
  } catch (_) { return null; }
}

function readInstance() {
  try {
    const value = JSON.parse(fs.readFileSync(instancePath, 'utf8'));
    if (value.schemaVersion !== 1 || value.source?.tag !== releaseTag || path.resolve(value.installPath) !== instanceDir || path.resolve(value.dataRoot) !== dataRoot) return null;
    return value;
  } catch (_) { return null; }
}

function requestReady() {
  return new Promise(resolve => {
    const request = http.get({ host: '127.0.0.1', port: servicePort, path: '/', timeout: 900 }, response => {
      let body = '';
      response.setEncoding('utf8');
      response.on('data', chunk => { body = (body + chunk).slice(0, 16384); });
      response.on('end', () => resolve(response.statusCode === 200 && /SillyTavern/i.test(body)));
    });
    request.on('timeout', () => request.destroy());
    request.on('error', () => resolve(false));
  });
}

async function tavernStatus() {
  const instance = readInstance();
  if (!instance) return { managed: false, desiredState: 'stopped', state: 'not_prepared', detail: '专用酒馆尚未准备。', port: servicePort };
  const processIdentity = verifiedServerProcess(instance);
  const ready = processIdentity ? await requestReady() : false;
  const state = ready ? 'ready' : processIdentity ? 'starting' : 'stopped';
  return {
    managed: true,
    state,
    desiredState: instance.desiredState || 'stopped',
    version: instance.version,
    commit: instance.source?.commit || '',
    installPath: instance.installPath,
    dataRoot: instance.dataRoot,
    configPath: instance.configPath,
    logPath: instance.logPath,
    port: instance.port,
    process: processIdentity ? { pid: processIdentity.pid, startTicks: processIdentity.startTicks } : null,
    httpReady: ready,
    detail: ready ? '隔离酒馆已通过本机 HTTP 就绪检查。' : processIdentity ? '酒馆进程存在，HTTP 服务尚未就绪。' : '酒馆当前已停止。',
  };
}

async function assertPrivateRoot() {
  const canonicalRoot = fs.realpathSync(root);
  const expectedParent = path.resolve(root, '..');
  if (canonicalRoot !== path.resolve(root) || !canonicalRoot.startsWith(`${expectedParent}${path.sep}`)) {
    throw new Error('代理根目录不是预期的 Termux 专用测试目录。');
  }
  const stat = fs.statSync(canonicalRoot);
  if ((stat.mode & 0o077) !== 0) throw new Error('Termux 专用测试根权限必须限制为当前应用用户。');
}

async function prepareTavern(task) {
  await assertPrivateRoot();
  const nodeMajor = Number(process.versions.node.split('.')[0]);
  if (process.arch !== 'arm64' || nodeMajor < 18) throw new Error(`当前 Termux 环境不满足要求：${process.arch} / Node.js ${process.version}。需要 arm64 与 Node.js 18 或更高版本。`);
  await run('git', ['--version']);
  await run('npm', ['--version']);
  if (fs.existsSync(instancePath)) {
    const existing = readInstance();
    if (existing) return existing;
    throw new Error('专用实例记录存在但无法核验。为保留现场，未覆盖该目录。');
  }
  if (fs.existsSync(instanceDir)) throw new Error('专用酒馆目录已存在且没有有效实例记录。为保留现场，未覆盖该目录。');

  const stageDir = path.join(tavernRoot, `source-${task.id}`);
  const configPath = path.join(configRoot, 'config.yaml');
  const appLog = path.join(logsRoot, 'sillytavern.log');
  fs.mkdirSync(tavernRoot, { recursive: true, mode: 0o700 });
  fs.mkdirSync(dataRoot, { recursive: true, mode: 0o700 });
  fs.mkdirSync(configRoot, { recursive: true, mode: 0o700 });
  fs.mkdirSync(logsRoot, { recursive: true, mode: 0o700 });
  task.detail = '正在从官方仓库取得固定版本源码。';
  task.updatedAt = new Date().toISOString();
  persistTasks();
  await run('git', ['clone', '--depth', '1', '--branch', releaseTag, repositoryUrl, stageDir], { cwd: tavernRoot, taskId: task.id });
  ensureNotCancelled(task);
  const commit = (await run('git', ['-C', stageDir, 'rev-parse', 'HEAD'])).stdout.trim();
  ensureNotCancelled(task);
  if (!commit.startsWith(releaseCommitPrefix)) throw new Error(`官方标签解析到非预期提交 ${commit.slice(0, 12)}。`);
  const upstreamConfig = path.join(stageDir, 'default', 'config.yaml');
  if (!fs.existsSync(path.join(stageDir, 'server.js')) || !fs.existsSync(path.join(stageDir, 'package-lock.json')) || !fs.existsSync(upstreamConfig)) {
    throw new Error('固定版本源码缺少服务入口、依赖锁文件或官方默认配置模板。');
  }
  task.detail = '源码已核验，正在使用 Termux/npm 与锁定依赖安装运行组件。';
  task.updatedAt = new Date().toISOString();
  persistTasks();
  await run('npm', ['ci', '--omit=dev', '--no-audit', '--no-fund', '--progress=false'], { cwd: stageDir, taskId: task.id });
  ensureNotCancelled(task);
  if (!fs.existsSync(configPath)) fs.copyFileSync(upstreamConfig, configPath, fs.constants.COPYFILE_EXCL);
  else if (!fs.lstatSync(configPath).isFile() || fs.lstatSync(configPath).isSymbolicLink() || !fs.readFileSync(configPath).equals(fs.readFileSync(upstreamConfig))) throw new Error('独立配置路径已存在且与官方模板不一致；为保留现场，未覆盖。');
  fs.chmodSync(configPath, 0o600);
  fs.renameSync(stageDir, instanceDir);

  const instance = {
    schemaVersion: 1,
    version: releaseTag,
    source: { repository: repositoryUrl, tag: releaseTag, commit },
    installPath: instanceDir,
    dataRoot,
    configPath,
    logPath: appLog,
    port: servicePort,
    desiredState: 'stopped',
    process: null,
    updatedAt: new Date().toISOString(),
  };
  writeJsonAtomic(instancePath, instance);
  return instance;
}

async function startTavern(task) {
  ensureNotCancelled(task);
  let instance = readInstance();
  if (!instance) instance = await prepareTavern(task);
  const current = await tavernStatus();
  if (current.httpReady) {
    instance.desiredState = 'running';
    instance.updatedAt = new Date().toISOString();
    writeJsonAtomic(instancePath, instance);
    return await tavernStatus();
  }
  const available = await new Promise(resolve => {
    const server = net.createServer();
    server.once('error', () => resolve(false));
    server.listen(servicePort, '127.0.0.1', () => server.close(() => resolve(true)));
  });
  if (!available) throw new Error(`隔离端口 ${servicePort} 已被占用；为避免接管其它服务，未启动酒馆。`);
  if (!fs.existsSync(path.join(instanceDir, 'node_modules'))) throw new Error('Termux 依赖尚未完成准备。');
  fs.mkdirSync(path.dirname(instance.logPath), { recursive: true, mode: 0o700 });
  const fd = fs.openSync(instance.logPath, 'a', 0o600);
  fs.chmodSync(instance.logPath, 0o600);
  const args = [path.join(instanceDir, 'server.js'), '--listen', 'true', '--port', String(servicePort), '--configPath', instance.configPath, '--dataRoot', instance.dataRoot];
  const child = spawn(process.execPath, args, {
    cwd: instanceDir,
    detached: true,
    stdio: ['ignore', fd, fd],
    env: {
      ...process.env,
      SILLYTAVERN_LISTENADDRESS_IPV4: '127.0.0.1',
      SILLYTAVERN_PRIVATEADDRESSWHITELIST_ENABLED: 'true',
    },
  });
  fs.closeSync(fd);
  await new Promise((resolve, reject) => {
    child.once('spawn', resolve);
    child.once('error', reject);
  });
  child.unref();
  const startTicks = processStartTicks(child.pid);
  instance.process = { pid: child.pid, startTicks, command: args.join(' ') };
  instance.desiredState = 'running';
  instance.startedAt = new Date().toISOString();
  instance.updatedAt = instance.startedAt;
  writeJsonAtomic(instancePath, instance);
  task.detail = '酒馆进程已启动，正在检查 HTTP 服务就绪。';
  task.updatedAt = new Date().toISOString();
  persistTasks();
  for (let attempt = 0; attempt < 60; attempt += 1) {
    ensureNotCancelled(task);
    if (await requestReady()) return await tavernStatus();
    try { processStartTicks(child.pid); } catch (_) { throw new Error('酒馆进程已退出。请查看隔离实例日志后再试。'); }
    await new Promise(resolve => setTimeout(resolve, 500));
  }
  throw new Error('酒馆进程仍在运行，但 HTTP 服务未就绪。请查看隔离实例日志。');
}

async function stopTavern(stopTask = null) {
  const stopTaskIndex = stopTask ? [...tasks.keys()].indexOf(stopTask.id) : -1;
  let cancelledPriorTask = false;
  for (const [index, task] of [...tasks.values()].entries()) {
    if (stopTask && index >= stopTaskIndex) break;
    if (!['tavern.prepare', 'tavern.start'].includes(task.operation) || !['submitted', 'running'].includes(task.state)) continue;
    task.state = 'cancelled';
    task.cancelledAt = new Date().toISOString();
    task.updatedAt = task.cancelledAt;
    task.detail = '用户已要求停止；较早的准备或启动任务已取消。';
    cancelledTasks.add(task.id);
    const child = activeProcesses.get(task.id);
    if (child?.pid) {
      try { process.kill(-child.pid, 'SIGTERM'); } catch (error) { if (error.code !== 'ESRCH') log(`cancel prior task failed: ${error.code || error.name}`); }
    }
    cancelledPriorTask = true;
  }
  if (cancelledPriorTask) persistTasks();
  const instance = readInstance();
  if (!instance) return { managed: false, state: 'not_prepared', desiredState: 'stopped', detail: '没有已接管的专用实例。' };
  instance.desiredState = 'stopped';
  instance.updatedAt = new Date().toISOString();
  writeJsonAtomic(instancePath, instance);
  const identity = verifiedServerProcess(instance);
  if (!identity) {
    instance.process = null;
    instance.updatedAt = new Date().toISOString();
    writeJsonAtomic(instancePath, instance);
    return { ...(await tavernStatus()), detail: '酒馆已停止；用户停止意图已记录。' };
  }
  try { process.kill(-identity.pid, 'SIGTERM'); } catch (error) {
    if (error.code !== 'ESRCH') throw new Error(`无法安全停止已核验的酒馆进程：${error.code || error.name}`);
  }
  for (let attempt = 0; attempt < 40; attempt += 1) {
    await new Promise(resolve => setTimeout(resolve, 250));
    if (!verifiedServerProcess(instance)) {
      instance.process = null;
      instance.updatedAt = new Date().toISOString();
      writeJsonAtomic(instancePath, instance);
      return { ...(await tavernStatus()), detail: '酒馆已停止，进程身份已核对，用户停止意图已保留。' };
    }
  }
  throw new Error('停止请求已发送，但核验到的酒馆进程仍在运行。');
}

function runTask(task) {
  task.state = 'running';
  task.startedAt = new Date().toISOString();
  task.updatedAt = task.startedAt;
  task.detail = '正在处理。';
  persistTasks();
  const work = (async () => {
    if (task.operation === 'runtime.inspect') {
      task.result = { node: process.version, prefix: process.env.PREFIX || '', workingDirectory: root, architecture: process.arch };
    } else if (task.operation === 'tavern.prepare') {
      const instance = await prepareTavern(task);
      task.result = { installPath: instance.installPath, dataRoot: instance.dataRoot, configPath: instance.configPath, logPath: instance.logPath, version: instance.version, commit: instance.source.commit };
    } else if (task.operation === 'tavern.start') {
      task.result = await startTavern(task);
    } else if (task.operation === 'tavern.stop') {
      task.result = await stopTavern(task);
    } else if (task.operation === 'tavern.status') {
      task.result = await tavernStatus();
    } else if (task.operation === 'tavern.logs') {
      const lines = fs.existsSync(logsRoot) ? fs.readFileSync(path.join(logsRoot, 'sillytavern.log'), 'utf8').split('\n').slice(-120) : [];
      task.result = { lines };
    } else throw new Error('该任务类型不在允许范围内。');
    if (cancelledTasks.has(task.id)) return;
    task.state = 'succeeded';
    task.detail = task.operation === 'tavern.start' ? '酒馆 HTTP 服务已就绪。' : '任务已完成。';
  })();
  activeChildren.set(task.id, work);
  work.catch(error => {
    if (!cancelledTasks.has(task.id)) {
      task.state = 'failed';
      task.detail = String(error?.message || error).slice(0, 600);
    }
  }).finally(() => {
    activeChildren.delete(task.id);
    task.updatedAt = new Date().toISOString();
    task.finishedAt = task.updatedAt;
    persistTasks();
  });
}

loadTasks();

function handleTaskSubmission(request, response) {
  let body = '';
  request.on('data', chunk => {
    body += chunk;
    if (body.length > 4096) request.destroy();
  });
  request.on('end', () => {
    let input;
    try { input = JSON.parse(body || '{}'); } catch (_) { return send(response, 400, { error: 'invalid task request' }); }
    const allowed = new Set(['runtime.inspect', 'tavern.prepare', 'tavern.start', 'tavern.stop', 'tavern.status', 'tavern.logs']);
    if (!allowed.has(input.operation)) return send(response, 400, { error: 'unsupported task operation' });
    if (tasks.size >= taskLimit) {
      for (const [id, task] of tasks) {
        if (terminalTaskStates.has(task.state)) tasks.delete(id);
        if (tasks.size < taskLimit) break;
      }
    }
    if (tasks.size >= taskLimit) return send(response, 429, { error: 'task store is full' });
    const now = new Date().toISOString();
    const task = { id: crypto.randomUUID(), operation: input.operation, state: 'submitted', submittedAt: now, updatedAt: now, detail: '已提交，等待执行。', result: null };
    tasks.set(task.id, task);
    persistTasks();
    send(response, 202, task);
    setImmediate(() => { if (task.state === 'submitted') runTask(task); });
  });
}

const server = http.createServer(async (request, response) => {
  if (!authorized(request)) {
    log('unauthorized request rejected');
    return send(response, 401, { error: 'unauthorized' });
  }
  if (request.method === 'GET' && request.url === '/v1/health') return send(response, 200, { service: 'stsync-termux-proxy', protocol: proxyProtocol, pid: process.pid, ready: true });
  if (request.method === 'GET' && request.url === '/v1/capabilities') return send(response, 200, { protocol: proxyProtocol, operations: ['runtime.inspect', 'task.submit', 'task.query', 'task.cancel', 'tavern.prepare', 'tavern.status', 'tavern.start', 'tavern.stop', 'tavern.logs', 'proxy.shutdown'] });
  if (request.method === 'GET' && request.url === '/v1/runtime') return send(response, 200, { node: process.version, architecture: process.arch, home: process.env.HOME || '', prefix: process.env.PREFIX || '', workingDirectory: root, port });
  if (request.method === 'GET' && request.url === '/v1/logs') {
    const lines = fs.existsSync(logPath) ? fs.readFileSync(logPath, 'utf8').trimEnd().split('\n').slice(-100) : [];
    return send(response, 200, { lines });
  }
  if (request.method === 'POST' && request.url === '/v1/tasks') return handleTaskSubmission(request, response);
  if (request.method === 'GET' && request.url === '/v1/tasks') return send(response, 200, { tasks: [...tasks.values()].slice(-taskLimit) });
  const taskRoute = request.url.match(/^\/v1\/tasks\/([a-f0-9-]{36})$/i);
  if (taskRoute && request.method === 'GET') {
    const task = tasks.get(taskRoute[1]);
    return task ? send(response, 200, task) : send(response, 404, { error: 'task not found' });
  }
  if (taskRoute && request.method === 'DELETE') {
    const task = tasks.get(taskRoute[1]);
    if (!task) return send(response, 404, { error: 'task not found' });
    if (task.state !== 'submitted' && task.state !== 'running') return send(response, 409, { error: 'task is no longer cancellable', task });
    task.state = 'cancelled';
    task.cancelledAt = new Date().toISOString();
    task.detail = '正在请求停止宿主任务。';
    task.updatedAt = task.cancelledAt;
    cancelledTasks.add(task.id);
    const child = activeProcesses.get(task.id);
    if (child?.pid) {
      try { process.kill(-child.pid, 'SIGTERM'); } catch (error) { if (error.code !== 'ESRCH') return send(response, 500, { error: 'unable to stop task process', task }); }
    }
    if (task.operation === 'tavern.start') await stopTavern(task).catch(() => {});
    task.detail = child ? '宿主进程已收到停止请求。' : '任务等待已取消。';
    persistTasks();
    return send(response, 200, task);
  }
  if (request.method === 'GET' && request.url === '/v1/tavern/status') return send(response, 200, await tavernStatus());
  if (request.method === 'GET' && request.url === '/v1/tavern/logs') {
    const file = path.join(logsRoot, 'sillytavern.log');
    const lines = fs.existsSync(file) ? fs.readFileSync(file, 'utf8').split('\n').slice(-120) : [];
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
