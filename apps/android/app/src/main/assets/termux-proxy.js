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
const characterStageRoot = path.join(tavernRoot, 'material-staging');
const deploymentRoot = path.join(tavernRoot, 'material-deployments');
const characterRoot = path.join(dataRoot, 'default-user', 'characters');
const maxCharacterBytes = 32 * 1024 * 1024;
let servicePort = 18882;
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
const activeCharacterDeployments = new Map();
let characterDeploymentBusy = false;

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
  servicePort = Number(instance.port || servicePort);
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

function ensureManagedDirectory(directory, privateOnly = false) {
  fs.mkdirSync(directory, { recursive: true, mode: 0o700 });
  const stat = fs.lstatSync(directory);
  if (stat.isSymbolicLink() || !stat.isDirectory() || fs.realpathSync(directory) !== path.resolve(directory)) throw new Error('专用资料目录无法安全核验。');
  if (privateOnly && (stat.mode & 0o077) !== 0) throw new Error('专用事务目录权限过宽。');
}

function isTaskId(value) { return typeof value === 'string' && /^[a-f0-9]{32}$/i.test(value); }

function characterName(value) {
  if (typeof value !== 'string' || value.length < 5 || value.length > 200 || !value.toLowerCase().endsWith('.png') || value === '.' || value === '..' || /[\\/\x00-\x1f\x7f]/.test(value)) {
    throw new Error('角色卡文件名无效。');
  }
  return value;
}

function crc32(bytes) {
  let crc = 0xffffffff;
  for (const byte of bytes) {
    crc ^= byte;
    for (let bit = 0; bit < 8; bit += 1) crc = (crc >>> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
  }
  return (crc ^ 0xffffffff) >>> 0;
}

function validateCharacterBytes(bytes) {
  if (!Buffer.isBuffer(bytes) || bytes.length < 45 || bytes.length > maxCharacterBytes) throw new Error('角色卡大小超出允许范围。');
  if (!bytes.subarray(0, 8).equals(Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]))) throw new Error('文件不是有效 PNG 角色卡。');
  let offset = 8;
  let first = true;
  let ended = false;
  const metadata = new Map();
  while (!ended) {
    if (offset + 12 > bytes.length) throw new Error('PNG 数据不完整。');
    const length = bytes.readUInt32BE(offset);
    if (length > maxCharacterBytes || offset + 12 + length > bytes.length) throw new Error('PNG 区块长度无效。');
    const type = bytes.toString('ascii', offset + 4, offset + 8);
    if (first && (type !== 'IHDR' || length !== 13)) throw new Error('PNG 首区块无效。');
    if (!first && type === 'IHDR') throw new Error('PNG 包含重复图像头。');
    const dataStart = offset + 8;
    const dataEnd = dataStart + length;
    if (bytes.readUInt32BE(dataEnd) !== crc32(bytes.subarray(offset + 4, dataEnd))) throw new Error('PNG 校验码不匹配。');
    if (type === 'tEXt') {
      const data = bytes.subarray(dataStart, dataEnd);
      const separator = data.indexOf(0);
      if (separator > 0) {
        const key = data.toString('latin1', 0, separator);
        if (key === 'chara' || key === 'ccv3') {
          if (metadata.has(key)) throw new Error('PNG 包含重复角色信息。');
          metadata.set(key, data.toString('ascii', separator + 1));
        }
      }
    }
    if (type === 'IEND') {
      if (length !== 0 || dataEnd + 4 !== bytes.length) throw new Error('PNG 结束区块无效。');
      ended = true;
    }
    first = false;
    offset = dataEnd + 4;
  }
  const encoded = metadata.get('ccv3') || metadata.get('chara');
  if (!encoded || !/^[A-Za-z0-9+/]*={0,2}$/.test(encoded)) throw new Error('PNG 缺少酒馆角色信息。');
  let card;
  try { card = JSON.parse(Buffer.from(encoded, 'base64').toString('utf8')); } catch (_) { throw new Error('角色信息无法读取。'); }
  if (card.spec === 'chara_card_v3') {
    const version = Number(card.spec_version);
    if (!(version >= 3 && version < 4) || !card.data || typeof card.data !== 'object' || Array.isArray(card.data)) throw new Error('V3 角色信息无效。');
  } else if (card.spec === 'chara_card_v2') {
    const fields = ['name', 'description', 'personality', 'scenario', 'first_mes', 'mes_example', 'creator_notes', 'system_prompt', 'post_history_instructions', 'alternate_greetings', 'tags', 'creator', 'character_version', 'extensions'];
    if (card.spec_version !== '2.0' || !fields.every(key => Object.hasOwn(card.data || {}, key)) || !Array.isArray(card.data.alternate_greetings) || !Array.isArray(card.data.tags) || !card.data.extensions || typeof card.data.extensions !== 'object') throw new Error('V2 角色信息无效。');
    if (card.data.character_book && (!Array.isArray(card.data.character_book.entries) || !card.data.character_book.extensions)) throw new Error('角色世界书信息无效。');
  } else if (!['name', 'description', 'personality', 'scenario', 'first_mes', 'mes_example'].every(key => Object.hasOwn(card, key))) throw new Error('角色信息格式不受支持。');
  return { digest: `sha256:${crypto.createHash('sha256').update(bytes).digest('hex')}`, size: bytes.length };
}

function readJsonRequest(request, limit = 8192) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let size = 0;
    request.on('data', chunk => {
      size += chunk.length;
      if (size > limit) { reject(Object.assign(new Error('请求内容过大。'), { statusCode: 413 })); request.destroy(); return; }
      chunks.push(chunk);
    });
    request.on('end', () => {
      try { resolve(JSON.parse(Buffer.concat(chunks).toString('utf8') || '{}')); }
      catch (_) { reject(Object.assign(new Error('请求内容格式无效。'), { statusCode: 400 })); }
    });
    request.on('error', reject);
    request.on('aborted', () => reject(Object.assign(new Error('请求已中断。'), { statusCode: 400 })));
  });
}

function checkedCharacterPaths(name) {
  const instance = readInstance();
  if (!instance || path.resolve(instance.dataRoot) !== dataRoot) throw new Error('Termux 专用酒馆尚未准备完成。');
  if (fs.realpathSync(tavernRoot) !== path.resolve(tavernRoot)) throw new Error('Termux 酒馆目录无法安全核验。');
  for (const directory of [tavernRoot, dataRoot, path.join(dataRoot, 'default-user'), characterRoot]) {
    const stat = fs.lstatSync(directory);
    if (stat.isSymbolicLink() || !stat.isDirectory() || fs.realpathSync(directory) !== path.resolve(directory)) throw new Error('酒馆资料目录无法安全核验。');
  }
  const settings = path.join(dataRoot, 'default-user', 'settings.json');
  if (fs.lstatSync(settings).isSymbolicLink() || !fs.lstatSync(settings).isFile()) throw new Error('酒馆用户资料尚未初始化。');
  const destination = path.join(characterRoot, characterName(name));
  try {
    const stat = fs.lstatSync(destination);
    if (stat.isSymbolicLink() || !stat.isFile()) throw new Error('角色卡目标不是普通文件。');
  } catch (error) { if (error.code !== 'ENOENT') throw error; }
  return destination;
}

function fileDigest(file) {
  try {
    const stat = fs.lstatSync(file);
    if (stat.isSymbolicLink() || !stat.isFile()) throw new Error('目标文件类型不安全。');
    return `sha256:${crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex')}`;
  } catch (error) { if (error.code === 'ENOENT') return null; throw error; }
}

function materialScope(input) {
  for (const key of ['peerId', 'mappingId', 'rootId']) {
    if (typeof input[key] !== 'string' || input[key].length < 1 || input[key].length > 160 || /[\x00-\x1f]/.test(input[key])) throw new Error('同步来源标识无效。');
  }
  return `sha256:${crypto.createHash('sha256').update(['termux', tavernRoot, dataRoot, input.peerId, input.mappingId, input.rootId].join('\0')).digest('hex')}`;
}

function characterStagingFile(taskId) {
  ensureManagedDirectory(tavernRoot);
  ensureManagedDirectory(characterStageRoot, true);
  const file = path.join(characterStageRoot, `${taskId}.png`);
  const stat = fs.lstatSync(file);
  if (stat.isSymbolicLink() || !stat.isFile()) throw new Error('Termux 暂存角色卡无法安全核验。');
  return file;
}

function writeFileSynced(file, bytes) {
  fs.mkdirSync(path.dirname(file), { recursive: true, mode: 0o700 });
  const descriptor = fs.openSync(file, 'wx', 0o600);
  try { fs.writeFileSync(descriptor, bytes); fs.fsyncSync(descriptor); } finally { fs.closeSync(descriptor); }
  fs.chmodSync(file, 0o600);
}

function writeMaterialJournal(directory, record) {
  ensureManagedDirectory(directory, true);
  writeJsonAtomic(path.join(directory, 'transaction.json'), record);
}

function materialJournalFile(attempt) {
  if (typeof attempt !== 'string' || !/^[a-f0-9-]{36}$/i.test(attempt)) throw new Error('事务标识无效。');
  ensureManagedDirectory(deploymentRoot, true);
  const directory = path.join(deploymentRoot, attempt);
  const directoryStat = fs.lstatSync(directory);
  if (directoryStat.isSymbolicLink() || !directoryStat.isDirectory() || fs.realpathSync(directory) !== path.resolve(directory)) throw new Error('事务目录无法安全核验。');
  const file = path.join(directory, 'transaction.json');
  const fileStat = fs.lstatSync(file);
  if (fileStat.isSymbolicLink() || !fileStat.isFile()) throw new Error('事务记录无法安全核验。');
  return file;
}

function materialRecords(taskId) {
  if (!isTaskId(taskId)) throw new Error('同步任务标识无效。');
  if (!fs.existsSync(deploymentRoot)) return [];
  ensureManagedDirectory(deploymentRoot, true);
  return fs.readdirSync(deploymentRoot, { withFileTypes: true }).filter(entry => entry.isDirectory() && entry.name !== 'baselines').map(entry => {
    const file = path.join(deploymentRoot, entry.name, 'transaction.json');
    try {
      const stat = fs.lstatSync(file);
      if (stat.isSymbolicLink() || !stat.isFile()) return null;
      return JSON.parse(fs.readFileSync(file, 'utf8'));
    } catch (_) { return null; }
  }).filter(record => record && record.source_task_id === taskId);
}

async function assertCharacterStopped() {
  const status = await tavernStatus();
  if (!status.managed || status.desiredState !== 'stopped' || status.httpReady || status.process) throw new Error('请先保存并停止 Termux 酒馆，再写入角色卡。');
}

async function allocateServicePort(excluded) {
  for (let attempt = 0; attempt < 128; attempt += 1) {
    const candidate = await new Promise((resolve, reject) => {
      const probe = net.createServer();
      probe.once('error', reject);
      probe.listen(0, '127.0.0.1', () => {
        const value = probe.address().port;
        probe.close(error => error ? reject(error) : resolve(value));
      });
    });
    if (!excluded.has(candidate)) return candidate;
  }
  throw new Error('无法为 Termux 酒馆分配新的本机端口。');
}

async function rotateServicePort() {
  await assertCharacterStopped();
  const instance = readInstance();
  if (!instance) throw new Error('Termux 酒馆实例记录不可用。');
  const previous = Number(instance.port || servicePort);
  const retired = new Set((Array.isArray(instance.retiredPorts) ? instance.retiredPorts : [])
    .filter(value => Number.isInteger(value) && value > 0 && value <= 65535));
  retired.add(previous);
  const next = await allocateServicePort(retired);
  retired.add(next);
  instance.retiredPorts = [...retired].sort((left, right) => left - right);
  instance.port = next;
  instance.updatedAt = new Date().toISOString();
  writeJsonAtomic(instancePath, instance);
  servicePort = next;
  return { previousPort: previous, port: next };
}

function saveCharacterBaseline(record) {
  ensureManagedDirectory(deploymentRoot, true);
  ensureManagedDirectory(path.join(deploymentRoot, 'baselines'), true);
  ensureManagedDirectory(path.join(deploymentRoot, 'baselines', record.scope_id.slice(7)), true);
  const baseline = path.join(deploymentRoot, 'baselines', record.scope_id.slice(7), record.name + '.json');
  writeJsonAtomic(baseline, { ...record, state: 'verified', updated_at: new Date().toISOString() });
}

async function receiveCharacter(request, response, taskId) {
  if (!isTaskId(taskId)) return send(response, 400, { error: '任务标识无效。' });
  const chunks = [];
  let size = 0;
  try {
    for await (const chunk of request) {
      size += chunk.length;
      if (size > maxCharacterBytes) throw Object.assign(new Error('角色卡超过 32 MiB 限制。'), { statusCode: 413 });
      chunks.push(chunk);
    }
    const bytes = Buffer.concat(chunks);
    const info = validateCharacterBytes(bytes);
    const expected = request.headers['x-content-sha256'];
    if (expected !== info.digest) throw new Error('暂存角色卡摘要不匹配。');
    await assertPrivateRoot();
    ensureManagedDirectory(tavernRoot);
    ensureManagedDirectory(characterStageRoot, true);
    const staging = path.join(characterStageRoot, `${taskId}.png`);
    const temporary = `${staging}.${process.pid}.${crypto.randomUUID()}.tmp`;
    writeFileSynced(temporary, bytes);
    fs.renameSync(temporary, staging);
    return send(response, 200, { taskId, digest: info.digest, size: info.size });
  } catch (error) {
    return send(response, error.statusCode || 400, { error: String(error.message || error).slice(0, 400) });
  }
}

async function previewCharacter(request, response) {
  try {
    const input = await readJsonRequest(request);
    if (!isTaskId(input.taskId)) throw new Error('同步任务标识无效。');
    const name = characterName(input.name);
    await assertPrivateRoot();
    ensureManagedDirectory(tavernRoot);
    ensureManagedDirectory(characterStageRoot, true);
    const staging = characterStagingFile(input.taskId);
    const info = validateCharacterBytes(fs.readFileSync(staging));
    if (info.digest !== input.digest || info.size !== input.size) throw new Error('Termux 暂存文件与手机校验摘要不一致。');
    const target = checkedCharacterPaths(name);
    const targetDigest = fileDigest(target);
    return send(response, 200, { taskId: input.taskId, name, digest: info.digest, size: info.size, targetDigest, scope: materialScope(input), host: 'termux' });
  } catch (error) { return send(response, error.statusCode || 400, { error: String(error.message || error).slice(0, 400) }); }
}

async function deployCharacter(request, response) {
  if (characterDeploymentBusy) return send(response, 409, { error: '已有资料写入正在处理。' });
  characterDeploymentBusy = true;
  let input;
  try { input = await readJsonRequest(request); } catch (error) {
    characterDeploymentBusy = false;
    return send(response, error.statusCode || 400, { error: error.message });
  }
  if (!isTaskId(input.taskId) || !input.savedAndClosed) {
    characterDeploymentBusy = false;
    return send(response, 400, { error: '请先确认已保存并关闭酒馆页面。' });
  }
  const operation = { cancelled: false };
  activeCharacterDeployments.set(input.taskId, operation);
  response.on('close', () => { if (!response.writableEnded) operation.cancelled = true; });
  let record = null;
  let journalFile = '';
  try {
    const name = characterName(input.name);
    const scope = materialScope(input);
    const source = characterStagingFile(input.taskId);
    const info = validateCharacterBytes(fs.readFileSync(source));
    if (info.digest !== input.digest || info.size !== input.size || scope !== input.scope) throw new Error('预览内容已变化，请重新预览。');
    await assertCharacterStopped();
    const destination = checkedCharacterPaths(name);
    const before = fileDigest(destination);
    if (before !== (input.targetDigest || null)) throw new Error('酒馆目标已变化，请重新预览并处理同名角色。');
    if (before && before !== info.digest && !input.overwrite) throw new Error('同名角色需要选择保留两份或备份并替换。');
    if (materialRecords(input.taskId).some(item => item.name === name && !['verified', 'aborted'].includes(item.state))) throw new Error('该角色仍有未完成事务，请先恢复。');
    ensureManagedDirectory(deploymentRoot, true);
    await new Promise(resolve => setTimeout(resolve, 900));
    if (operation.cancelled) throw new Error('写入已取消。');
    await assertCharacterStopped();
    if (fileDigest(destination) !== before) throw new Error('酒馆目标在确认期间发生变化，请重新预览。');
    const attempt = crypto.randomUUID();
    const directory = path.join(deploymentRoot, attempt);
    fs.mkdirSync(directory, { recursive: true, mode: 0o700 });
    record = { attempt, source_task_id: input.taskId, scope_id: scope, name, source_digest: info.digest,
      target_digest: before, state: 'prepared', created_at: new Date().toISOString() };
    journalFile = path.join(directory, 'transaction.json');
    writeMaterialJournal(directory, record);
    if (before) {
      const backup = path.join(directory, 'backup.png');
      fs.copyFileSync(destination, backup, fs.constants.COPYFILE_EXCL);
      fs.chmodSync(backup, 0o600);
      const descriptor = fs.openSync(backup, 'r');
      try { fs.fsyncSync(descriptor); } finally { fs.closeSync(descriptor); }
      if (fileDigest(backup) !== before) throw new Error('原角色备份校验失败。');
    }
    const pending = path.join(directory, 'pending.png');
    fs.copyFileSync(source, pending, fs.constants.COPYFILE_EXCL);
    fs.chmodSync(pending, 0o600);
    const pendingDescriptor = fs.openSync(pending, 'r');
    try { fs.fsyncSync(pendingDescriptor); } finally { fs.closeSync(pendingDescriptor); }
    if (fileDigest(pending) !== info.digest) throw new Error('待写入角色卡摘要不匹配。');
    if (operation.cancelled) throw new Error('写入已取消。');
    await assertCharacterStopped();
    if (fileDigest(destination) !== before) throw new Error('酒馆目标已变化，写入已取消。');
    record = { ...record, state: 'writing', updated_at: new Date().toISOString() };
    writeMaterialJournal(directory, record);
    if (operation.cancelled) throw new Error('写入已取消。');
    fs.renameSync(pending, destination);
    record = { ...record, state: 'written', updated_at: new Date().toISOString() };
    writeMaterialJournal(directory, record);
    const finalInfo = validateCharacterBytes(fs.readFileSync(destination));
    if (finalInfo.digest !== info.digest || fileDigest(destination) !== info.digest) throw new Error('写入后角色卡复验失败。');
    record = { ...record, state: 'verified', updated_at: new Date().toISOString() };
    saveCharacterBaseline(record);
    writeMaterialJournal(directory, record);
    return send(response, 200, { attempt, taskId: input.taskId, state: 'verified', digest: info.digest, scope });
  } catch (error) {
    if (record && journalFile) {
      try {
        const destination = checkedCharacterPaths(record.name);
        const current = fileDigest(destination);
        if (current === record.source_digest) {
          validateCharacterBytes(fs.readFileSync(destination));
          record = { ...record, state: 'verified', updated_at: new Date().toISOString() };
          saveCharacterBaseline(record);
        } else if (current === record.target_digest) record = { ...record, state: 'aborted', updated_at: new Date().toISOString() };
        else record = { ...record, state: 'needs_recovery', updated_at: new Date().toISOString() };
        writeMaterialJournal(path.dirname(journalFile), record);
      } catch (_) {}
    }
    return send(response, 409, { error: String(error.message || error).slice(0, 400), state: record?.state || 'unchanged' });
  } finally {
    activeCharacterDeployments.delete(input.taskId);
    characterDeploymentBusy = false;
  }
}

async function characterState(response, taskId) {
  try {
    const transactions = materialRecords(taskId).map(record => {
      let verified = false;
      if (record.state === 'verified') {
        try { verified = fileDigest(checkedCharacterPaths(record.name)) === record.source_digest; } catch (_) {}
      }
      return { attempt: record.attempt, name: record.name, state: record.state, sourceDigest: record.source_digest,
        targetDigest: record.target_digest, scope: record.scope_id, verified };
    });
    return send(response, 200, { taskId, transactions });
  } catch (error) { return send(response, 400, { error: String(error.message || error).slice(0, 400) }); }
}

async function recoverCharacter(request, response) {
  let input;
  try { input = await readJsonRequest(request); } catch (error) { return send(response, error.statusCode || 400, { error: error.message }); }
  if (!isTaskId(input.taskId) || typeof input.attempt !== 'string' || !/^[a-f0-9-]{36}$/i.test(input.attempt) || !input.savedAndClosed) return send(response, 400, { error: '恢复前请确认已保存并关闭酒馆页面。' });
  try {
    await assertCharacterStopped();
    const file = materialJournalFile(input.attempt);
    const record = JSON.parse(fs.readFileSync(file, 'utf8'));
    if (record.attempt !== input.attempt || record.source_task_id !== input.taskId) throw new Error('事务与同步任务不匹配。');
    const destination = checkedCharacterPaths(record.name);
    const current = fileDigest(destination);
    if (record.state === 'verified' && current === record.source_digest) return send(response, 200, { attempt: record.attempt, state: 'verified', verified: true });
    if (current === record.target_digest) {
      writeMaterialJournal(path.dirname(file), { ...record, state: 'aborted', updated_at: new Date().toISOString() });
      return send(response, 200, { attempt: record.attempt, state: 'aborted', restored: true, verified: false });
    }
    if (current === record.source_digest) {
      validateCharacterBytes(fs.readFileSync(destination));
      const next = { ...record, state: 'verified', updated_at: new Date().toISOString() };
      saveCharacterBaseline(next);
      writeMaterialJournal(path.dirname(file), next);
      return send(response, 200, { attempt: record.attempt, state: 'verified', verified: true });
    }
    return send(response, 409, { error: '目标已有第三方变化，请重新预览并裁决。', state: 'needs_recovery' });
  } catch (error) { return send(response, 409, { error: String(error.message || error).slice(0, 400) }); }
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
  if (characterDeploymentBusy || activeCharacterDeployments.size) throw new Error('角色资料正在写入，请稍后启动酒馆。');
  let instance = readInstance();
  if (!instance) instance = await prepareTavern(task);
  servicePort = Number(instance.port || servicePort);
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
  servicePort = Number(instance.port || servicePort);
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
  if (request.method === 'GET' && request.url === '/v1/capabilities') return send(response, 200, { protocol: proxyProtocol, operations: ['runtime.inspect', 'task.submit', 'task.query', 'task.cancel', 'tavern.prepare', 'tavern.status', 'tavern.start', 'tavern.stop', 'tavern.rotate-port', 'tavern.logs', 'characters.preview', 'characters.deploy', 'characters.recover', 'proxy.shutdown'] });
  if (request.method === 'GET' && request.url === '/v1/runtime') return send(response, 200, { node: process.version, architecture: process.arch, home: process.env.HOME || '', prefix: process.env.PREFIX || '', workingDirectory: root, port });
  const characterUpload = request.url.match(/^\/v1\/characters\/staging\/([a-f0-9]{32})$/i);
  if (characterUpload && request.method === 'PUT') return receiveCharacter(request, response, characterUpload[1]);
  if (request.method === 'POST' && request.url === '/v1/characters/preview') return previewCharacter(request, response);
  if (request.method === 'POST' && request.url === '/v1/characters/deploy') return deployCharacter(request, response);
  if (request.method === 'POST' && request.url === '/v1/characters/recover') return recoverCharacter(request, response);
  const characterStateRoute = request.url.match(/^\/v1\/characters\/state\/([a-f0-9]{32})$/i);
  if (characterStateRoute && request.method === 'GET') return characterState(response, characterStateRoute[1]);
  const characterCancelRoute = request.url.match(/^\/v1\/characters\/deployments\/([a-f0-9]{32})$/i);
  if (characterCancelRoute && request.method === 'DELETE') {
    const operation = activeCharacterDeployments.get(characterCancelRoute[1]);
    if (!operation) return send(response, 409, { accepted: false, detail: '当前没有可取消的角色写入。' });
    operation.cancelled = true;
    return send(response, 202, { accepted: true, detail: '已请求在提交前取消角色写入。' });
  }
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
  if (request.method === 'POST' && request.url === '/v1/tavern/rotate-port') {
    try { return send(response, 200, await rotateServicePort()); }
    catch (error) { return send(response, 409, { error: String(error.message || error).slice(0, 400) }); }
  }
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
