// Explicit isolated diagnostic page only. Never grants server or production authority.
import { runOfflineScopedCommand } from './stsync-scoped-command-entry.js';
import { assertOfflineGenerationStartupScope } from './stsync-offline-startup.js';
const page = document;
if (!page.body || page.getElementById('stsync-private-diagnostic')) throw Error('diagnostic-page-unavailable');
const panel = page.createElement('aside');
panel.id = 'stsync-private-diagnostic';
panel.setAttribute('aria-label', 'ST-Sync isolated diagnostic');
panel.style.cssText = 'position:fixed;bottom:8px;left:8px;z-index:2147483647;max-width:340px;padding:10px;background:#18202b;color:white;border:1px solid #8ab4f8;border-radius:8px;font:13px sans-serif';
const description = page.createElement('p');
description.textContent = '隔离诊断，不是正式同步。先完成一次受支持生成并打开一个消息编辑器，再在 ST-Sync 发起验证，30秒内点击下方按钮。验证后页面保持锁定，不能继续编辑。';
const button = page.createElement('button');
button.type = 'button'; button.textContent = '验证当前编辑保存（一次性）';
const status = page.createElement('p'); status.setAttribute('role', 'status');
status.textContent = '尚未执行；生产、完整状态和导出资格均关闭。';
let attempted = false;
button.addEventListener('click', async event => {
    if (!event.isTrusted || attempted || document !== page) return;
    try { assertOfflineGenerationStartupScope(); }
    catch { status.textContent = '应用尚未完成启动；请等待后再试。'; return; }
    attempted = true; button.disabled = true;
    status.textContent = '正在验证真实页面保存；此操作不允许恢复编辑。';
    try {
        const completion = await runOfflineScopedCommand();
        if (document !== page || completion.assertCurrent() !== true ||
            completion.result?.productionEligible !== false || completion.result?.fullStateComplete !== false ||
            completion.result?.exportReady !== false) throw Error('diagnostic-completion-invalid');
        status.textContent = '本页面保存流程已完成，仅为当前时刻观察，不代表正式同步或完整资格。页面保持锁定。';
    } catch {
        status.textContent = '验证未完成，不能视为保存成功。停止本次隔离诊断后重新准备；不要使用该结果同步。';
    }
}, { passive: true });
panel.append(description, button, status); page.body.append(panel);
