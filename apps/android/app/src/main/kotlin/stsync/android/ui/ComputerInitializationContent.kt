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
        val step1Done = connected
        val step2Ready = connected && available && selected != null && !live.waitingDesktopStop
        val step3Done = live.phase == "ready_for_import"

        SectionHeader("初始化步骤")
        ListGroup {
            ListRow(
                title = "1. 连接电脑",
                subtitle = if (connected) {
                    "已连接 ${node.peerName(status.connectedPeer)}"
                } else {
                    "点此开启局域网发现，然后在电脑端「连接手机」选择本机"
                },
                onClick = onOpenDevices,
                trailing = {
                    StateChip(
                        text = if (step1Done) "已完成" else "去连接",
                        tone = if (step1Done) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
            RowDivider()
            val step2Subtitle = when {
                !connected -> "连接电脑后自动检测电脑端酒馆"
                !peerSupportsBootstrap -> "请先升级电脑端 ST-Sync"
                !peerSupportsScope -> "请先在电脑端配置酒馆目录"
                live.waitingDesktopStop -> "请先在电脑端「酒馆」页停止酒馆，再继续"
                selected != null -> selected.label.ifBlank { "已检测到电脑端酒馆，可开始传输" }
                else -> "未读取到电脑端酒馆，点此重新检测"
            }
            val step2Tone = when {
                step2Ready -> StatusTone.Connected
                connected && (!peerSupportsBootstrap || !peerSupportsScope || live.waitingDesktopStop) -> StatusTone.Waiting
                else -> StatusTone.Idle
            }
            val step2Chip = when {
                step2Ready -> "已就绪"
                live.waitingDesktopStop -> "需停止酒馆"
                connected && (!peerSupportsBootstrap || !peerSupportsScope) -> "未就绪"
                connected -> "重测"
                else -> "等待中"
            }
            ListRow(
                title = "2. 准备电脑端酒馆",
                subtitle = step2Subtitle,
                onClick = if (connected && selected == null && available && !busy && submitted.isEmpty()) onRefreshSource else null,
                trailing = { StateChip(text = step2Chip, tone = step2Tone) },
            )
            RowDivider()
            val step3Subtitle = when {
                step3Done -> "文件已校验完成，点击下方按钮导入到手机酒馆"
                live.waitingDesktopApproval -> "请在电脑弹出的确认框中点击「允许本次初始化」"
                busy -> "正在从电脑复制酒馆文件，请保持双方网络畅通"
                else -> "点击下方按钮发起请求，并在电脑端弹窗点「允许本次初始化」"
            }
            val step3Chip = when {
                step3Done -> "待导入"
                live.waitingDesktopApproval -> "待电脑允许"
                busy -> "传输中"
                else -> "未开始"
            }
            val step3Tone = when {
                step3Done -> StatusTone.Connected
                live.waitingDesktopApproval || busy -> StatusTone.Waiting
                else -> StatusTone.Idle
            }
            ListRow(
                title = "3. 电脑确认并传输",
                subtitle = step3Subtitle,
                trailing = { StateChip(text = step3Chip, tone = step3Tone) },
            )
        }

        if (live.jobId.isEmpty() && live.phase == "failed") {
            SetupNotice("未能开始", UserErrors.message(live.detail), warning = true)
        }

        if (live.phase != "ready_for_import") {
            GlassPrimaryButton(
                text = when {
                    !connected -> "先去连接电脑"
                    live.waitingDesktopApproval -> "等待电脑端允许…"
                    busy -> "正在接收酒馆文件…"
                    else -> "开始从电脑初始化"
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
