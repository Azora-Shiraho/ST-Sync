package stsync.android.ui

import stsync.android.UserErrors

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.ui.unit.dp
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.setValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Modifier
import stsync.android.BootstrapProtocol
import stsync.android.BootstrapSourceSelection
import stsync.android.NativeInbox
import stsync.android.NativeNode
import stsync.android.InstanceBootstrapStore
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.withContext

/** UI confirmation selects an authenticated scope; the desktop still approves its instance. */
@Composable
fun ComputerInitializationContent(
    node: NativeNode,
    source: BootstrapSourceSelection?,
    onRefreshSource: () -> Unit,
    onOpenDevices: () -> Unit,
    canImport: Boolean,
    currentInstancePresent: Boolean,
    onImport: (String, Boolean, Boolean) -> Unit,
) {
    val context = LocalContext.current.applicationContext
    val status by node.status.collectAsState()
    val live by node.bootstrap.stateFlow.collectAsState()
    val connected = status.connectedPeer.isNotEmpty()
    val peerSupportsBootstrap = BootstrapProtocol.CAPABILITY_V2 in status.peerCapabilities
    val peerSupportsScope = BootstrapProtocol.SCOPE_CAPABILITY in status.peerCapabilities
    var showJobs by rememberSaveable { mutableStateOf(false) }
    // Never restore a confirmation across process/configuration recreation.
    var confirmImport by remember { mutableStateOf<String?>(null) }
    var directOverwrite by remember { mutableStateOf(false) }
    var recoveryJobId by remember { mutableStateOf<String?>(null) }
    var confirmRecovery by remember { mutableStateOf<InstanceBootstrapStore.RecoveryRecord?>(null) }
    var submitted by remember { mutableStateOf("") }
    var error by remember { mutableStateOf("") }
    val selected = source?.takeIf { connected && it.peerId == status.connectedPeer }
    val available = BootstrapProtocol.ENABLED && peerSupportsBootstrap && peerSupportsScope && live.available
    val busy = live.phase in setOf("preparing", "indexing", "receiving", "verifying", "recovery_checking", "recovery_waiting")
    fun canRecoverNow(record: InstanceBootstrapStore.RecoveryRecord? = null): Boolean {
        val now = node.status.value
        val current = node.bootstrap.stateFlow.value
        return BootstrapProtocol.ENABLED && now.connectedPeer.isNotEmpty() &&
            BootstrapProtocol.CAPABILITY_V2 in now.peerCapabilities &&
            BootstrapProtocol.SCOPE_CAPABILITY in now.peerCapabilities && current.available &&
            current.phase !in setOf("preparing", "indexing", "receiving", "verifying", "recovery_checking", "recovery_waiting") &&
            submitted.isEmpty() && (record == null || (record.job.scope.version == 2 && record.job.scope.peer == now.connectedPeer))
    }
    LaunchedEffect(recoveryJobId, status.connectedPeer, status.peerCapabilities, live.available, busy) {
        confirmRecovery = null
        val id = recoveryJobId ?: return@LaunchedEffect
        if (!canRecoverNow()) { recoveryJobId = null; return@LaunchedEffect }
        try {
            val record = withContext(Dispatchers.IO) {
                InstanceBootstrapStore(context).use { it.inspectRecovery(id) }
            }
            if (canRecoverNow(record)) confirmRecovery = record
            else { error = "原作业来源与当前连接或能力不一致，未开始恢复。"; recoveryJobId = null }
        } catch (cancelled: CancellationException) { throw cancelled }
        catch (failure: Exception) {
            error = "无法读取原完成候选，未开始恢复：${failure.message ?: "记录不可用"}"
            recoveryJobId = null
        }
    }
    // Scope discovery is read-only and automatic after a trusted connection.
    LaunchedEffect(status.connectedPeer, available, busy) {
        if (available && !busy && selected == null) onRefreshSource()
    }
    LaunchedEffect(live.jobId, live.phase, live.detail) {
        submitted = ""
    }
    fun startSync() {
        val expected = selected ?: return
        val now = node.status.value
        val current = node.bootstrap.stateFlow.value
        if (!available || busy || submitted.isNotEmpty() ||
            expected != node.bootstrapSource.value || now.connectedPeer != expected.peerId ||
            !current.available || current.phase in setOf("preparing", "indexing", "receiving", "verifying", "recovery_checking", "recovery_waiting")) {
            error = "连接已变化，请稍后重试。"
            return
        }
        error = ""
        runCatching {
            submitted = node.bootstrap.start(expected.mappingId, expected.rootId, "",
                BootstrapProtocol.categories, 1024L * 1024L * 1024L, scopeConfirmed = true, version = 2)
        }.onFailure { error = it.message ?: "暂时无法同步"; submitted = "" }
    }
    if (!BootstrapProtocol.ENABLED) {
        ComputerInitializationOverview(
            connection = if (connected) node.peerName(status.connectedPeer) else "尚未连接电脑",
            capabilityDetail = if (peerSupportsBootstrap) "电脑支持完整目录协议。" else "需要双方支持完整目录 v2 协议。",
            showJobs = showJobs,
            onOpenDevices = onOpenDevices,
            onToggleJobs = { showJobs = !showJobs },
        )
    } else {
        ListGroup {
            ListRow(
                title = if (connected) node.peerName(status.connectedPeer) else "电脑",
                onClick = onOpenDevices,
                trailing = {
                    StateChip(
                        text = if (connected) "已连接" else "未连接",
                        tone = if (connected) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
            if (connected) {
                RowDivider()
                val tavernChip = when {
                    !peerSupportsBootstrap -> "需升级电脑端"
                    !peerSupportsScope -> "未配置"
                    live.waitingDesktopStop -> "需先停止"
                    selected != null -> "就绪"
                    else -> "刷新"
                }
                val tavernTone = when {
                    selected != null && !live.waitingDesktopStop -> StatusTone.Connected
                    !peerSupportsBootstrap || !peerSupportsScope || live.waitingDesktopStop -> StatusTone.Waiting
                    else -> StatusTone.Idle
                }
                ListRow(
                    title = selected?.label?.ifBlank { "电脑酒馆" } ?: "电脑酒馆",
                    onClick = if (selected == null && available && !busy && submitted.isEmpty()) onRefreshSource else null,
                    trailing = { StateChip(text = tavernChip, tone = tavernTone) },
                )
            }
        }

        if (live.waitingDesktopApproval) {
            SetupNotice("等待电脑允许", "请在电脑弹窗中允许。")
        } else if (live.jobId.isEmpty() && live.phase == "failed") {
            SetupNotice("无法开始", UserErrors.message(live.detail), warning = true)
        }

        if (live.phase != "ready_for_import") {
            GlassPrimaryButton(
                text = when {
                    !connected -> "连接电脑"
                    live.waitingDesktopApproval -> "等待电脑允许…"
                    busy -> "接收中…"
                    else -> "从电脑初始化"
                },
                onClick = { if (!connected) onOpenDevices() else startSync() },
                enabled = !connected || (available && selected != null && !busy && submitted.isEmpty()),
                modifier = Modifier.fillMaxWidth(),
            )
        }

        if (live.jobId.isNotEmpty()) {
            val errorPhase = live.phase in setOf("failed", "interrupted", "cancelled", "persistence_failed",
                "completion_unknown", "permission_unknown", "completion_pending")
            SectionHeader("传输进度")
            ListGroup {
                ListRow(
                    title = if (errorPhase) UserErrors.message(live.detail.ifBlank { live.phase })
                    else live.detail.ifBlank { live.phase },
                    subtitle = "${live.verifiedFiles} / ${live.totalFiles} 个文件 · ${NativeInbox.formatBytes(live.verifiedBytes)} / ${NativeInbox.formatBytes(live.totalBytes)}",
                    danger = errorPhase,
                )
            }
            if (busy) {
                GlassSecondaryButton("取消接收", onClick = { node.bootstrap.cancel() }, modifier = Modifier.fillMaxWidth())
            }
            if (!busy && live.phase in setOf("interrupted", "cancelled", "failed")) {
                GlassSecondaryButton(
                    text = "重新核对并继续",
                    onClick = { node.bootstrap.resume(live.jobId) },
                    enabled = available && submitted.isEmpty(),
                    modifier = Modifier.fillMaxWidth(),
                )
            }
            if (live.phase == "ready_for_import") {
                SetupNotice("接收完成", "文件已全部校验通过，可以导入为手机酒馆。")
                GlassPrimaryButton(
                    text = "导入到手机酒馆",
                    onClick = {
                        directOverwrite = false
                        confirmImport = live.jobId
                    },
                    enabled = canImport,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
        }
        SetupDetails("迁移历史") {
            BootstrapJobsSection(
                node = node,
                onSelectRecovery = { id ->
                    if (canRecoverNow()) { error = ""; recoveryJobId = id }
                },
                recoveryEnabled = available && !busy && submitted.isEmpty() && recoveryJobId == null,
            )
        }
    }
    if (error.isNotBlank()) SetupNotice("提示", UserErrors.message(error), warning = true)
    confirmImport?.let { expectedJob ->
        val palette = LocalGlassPalette.current
        AlertDialog(
            onDismissRequest = { confirmImport = null },
            title = { Text(if (currentInstancePresent) "替换当前手机酒馆？" else "导入为手机酒馆？") },
            text = {
                androidx.compose.foundation.layout.Column {
                    Text(
                        if (currentInstancePresent) {
                            if (directOverwrite) "将在校验通过后直接覆盖现有酒馆，并清理旧版本目录（不保留恢复点，无法一键回退）。"
                            else "默认会为当前酒馆保留恢复点，在新版本校验通过后再切换，随时可回退。"
                        } else "将基于已校验的内容准备手机运行环境，完成后即可直接启动酒馆。",
                        color = palette.textSecondary,
                    )
                    if (currentInstancePresent) {
                        androidx.compose.foundation.layout.Spacer(androidx.compose.ui.Modifier.height(12.dp))
                        androidx.compose.foundation.layout.Row(
                            verticalAlignment = androidx.compose.ui.Alignment.CenterVertically,
                            modifier = androidx.compose.ui.Modifier.fillMaxWidth().clickable { directOverwrite = !directOverwrite },
                        ) {
                            androidx.compose.material3.Checkbox(
                                checked = directOverwrite,
                                onCheckedChange = { directOverwrite = it },
                            )
                            Text("直接覆盖（不保留旧恢复点，节省空间）", color = palette.textPrimary)
                        }
                    }
                }
            },
            confirmButton = {
                TextButton(onClick = {
                    val keepRecoveryPoint = !directOverwrite
                    confirmImport = null
                    if (canImport && live.jobId == expectedJob && live.phase == "ready_for_import") {
                        onImport(expectedJob, currentInstancePresent, keepRecoveryPoint)
                    } else error = "作业状态或本机准备状态已变化，请重新核对。"
                }) { Text(if (directOverwrite && currentInstancePresent) "确认直接覆盖" else "确认导入") }
            },
            dismissButton = { TextButton(onClick = { confirmImport = null }) { Text("取消") } },
        )
    }
    confirmRecovery?.let { expected ->
        val job = expected.job
        AlertDialog(onDismissRequest = { confirmRecovery = null; recoveryJobId = null },
            title = { Text("恢复原完成候选？") },
            text = { Text("原作业：${job.scope.job}\n来源电脑：${node.peerName(job.scope.peer)}\n映射：${job.scope.mapping}\n根目录：${job.scope.root}\n范围：${job.scope.sourceRelative.ifEmpty { "授权实例根目录" }}\n类别：${bootstrapCategoriesText(job.scope.categories)}\n${job.entries} 项 · ${NativeInbox.formatBytes(job.bytes)}\n仅重新核对原快照、文件和许可，不重新选择范围，不直接覆盖或导入当前实例。") },
            confirmButton = { TextButton(onClick = {
                confirmRecovery = null; recoveryJobId = null
                if (!canRecoverNow(expected)) error = "连接、能力或作业状态已变化，请重新选择候选。"
                else { error = ""; submitted = job.scope.job; node.bootstrap.recoverCandidate(expected, scopeConfirmed = true) }
            }) { Text("确认原范围并核对") } },
            dismissButton = { TextButton(onClick = { confirmRecovery = null; recoveryJobId = null }) { Text("取消") } })
    }
    if (recoveryJobId != null && confirmRecovery == null) SetupFact("候选核对", "正在读取原作业记录")
    if (!BootstrapProtocol.ENABLED && showJobs) BootstrapJobsSection(node, onSelectRecovery = { id ->
        if (canRecoverNow()) { error = ""; recoveryJobId = id }
    }, recoveryEnabled = available && !busy && submitted.isEmpty() && recoveryJobId == null)
}
