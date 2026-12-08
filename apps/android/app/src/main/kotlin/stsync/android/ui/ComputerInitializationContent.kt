package stsync.android.ui

import stsync.android.UserErrors

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.ui.Alignment
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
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
import kotlinx.coroutines.delay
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
    var persistedReadyJob by remember { mutableStateOf<InstanceBootstrapStore.Summary?>(null) }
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
            else { error = "当前连接的电脑与上次记录不一致，无法继续恢复。"; recoveryJobId = null }
        } catch (cancelled: CancellationException) { throw cancelled }
        catch (failure: Exception) {
            error = "无法读取上次的接收记录：${failure.message ?: "记录不可用"}"
            recoveryJobId = null
        }
    }
    // Scope discovery is read-only and automatic after a trusted connection.
    LaunchedEffect(status.connectedPeer, available, busy) {
        if (available && !busy && selected == null) onRefreshSource()
    }
    LaunchedEffect(submitted) {
        if (submitted.isNotEmpty()) {
            delay(5000)
            submitted = ""
        }
    }
    LaunchedEffect(live.jobId, live.phase, live.detail) {
        submitted = ""
        if (live.jobId.isEmpty()) {
            persistedReadyJob = runCatching {
                withContext(Dispatchers.IO) {
                    InstanceBootstrapStore(context).use { store ->
                        store.readRecentJobsPreserving(8).firstOrNull { job ->
                            val jobDir = java.io.File(
                                context.filesDir,
                                "instance-bootstrap/${stsync.android.BootstrapFiles.isolatedJobName(job.peerId, job.jobId)}",
                            )
                            job.state == "ready_for_import" && jobDir.isDirectory
                        }
                    }
                }
            }.getOrNull()
        } else {
            persistedReadyJob = null
        }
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
            val giB = 1024L * 1024L * 1024L
            val availableBytes = runCatching {
                android.os.StatFs(context.filesDir.absolutePath).availableBytes
            }.getOrDefault(8L * giB)
            val reserveBytes = 512L * 1024L * 1024L
            val usableBytes = (availableBytes - reserveBytes).coerceAtLeast(giB)
            val configuredGb = stsync.android.AppPreferences(context).bootstrapMaxGb
            val maxBudget = 64L * giB
            val budgetBytes = if (configuredGb > 0) {
                (configuredGb.toLong() * giB).coerceAtMost(usableBytes).coerceIn(giB, maxBudget)
            } else {
                usableBytes.coerceIn(giB, maxBudget)
            }
            submitted = node.bootstrap.start(expected.mappingId, expected.rootId, "",
                BootstrapProtocol.categories, budgetBytes, scopeConfirmed = true, version = 2)
        }.onFailure { error = it.message ?: "暂时无法同步"; submitted = "" }
    }
    if (!BootstrapProtocol.ENABLED) {
        ComputerInitializationOverview(
            connection = if (connected) node.peerName(status.connectedPeer) else "尚未连接电脑",
            capabilityDetail = if (peerSupportsBootstrap) "电脑端支持完整迁移。" else "请将电脑端和手机端更新到最新版本。",
            showJobs = showJobs,
            onOpenDevices = onOpenDevices,
            onToggleJobs = { showJobs = !showJobs },
        )
    } else {
        val showPersistedReady = live.jobId.isEmpty() && persistedReadyJob != null
        val palette = LocalGlassPalette.current

        SectionHeader("来源电脑")
        ListGroup {
            val tavernSubtitle = when {
                !connected -> null
                !peerSupportsBootstrap -> "需升级电脑端"
                !peerSupportsScope -> "电脑端未配置酒馆"
                live.waitingDesktopStop -> "请先在电脑端停止酒馆"
                selected != null -> selected.label.ifBlank { "电脑酒馆" }
                else -> "正在读取电脑酒馆…"
            }
            val needsAttention = connected && (!peerSupportsBootstrap || !peerSupportsScope || live.waitingDesktopStop)
            ListRow(
                title = if (connected) node.peerName(status.connectedPeer) else "尚未连接电脑",
                subtitle = tavernSubtitle ?: "点击连接或切换电脑",
                onClick = if (busy) null else ({
                    if (connected && selected == null && available && submitted.isEmpty()) {
                        onRefreshSource()
                    } else {
                        onOpenDevices()
                    }
                }),
                trailing = if (needsAttention) ({
                    StateChip(
                        text = when {
                            !peerSupportsBootstrap -> "需升级"
                            live.waitingDesktopStop -> "需先停止"
                            else -> "未配置"
                        },
                        tone = StatusTone.Waiting,
                    )
                }) else if (!busy) ({
                    TrailingChevron()
                }) else null,
            )
        }

        if (showPersistedReady) {
            val ready = persistedReadyJob!!
            ListGroup(modifier = Modifier.fillMaxWidth()) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 20.dp, vertical = 24.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                    verticalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    Box(
                        modifier = Modifier
                            .size(56.dp)
                            .clip(CircleShape)
                            .background(palette.success.copy(alpha = 0.14f)),
                        contentAlignment = Alignment.Center,
                    ) {
                        SharedIcon(
                            id = SharedIconId.Check,
                            tint = palette.success,
                            modifier = Modifier.size(26.dp),
                        )
                    }
                    Text(
                        text = "接收完成",
                        style = MaterialTheme.typography.headlineSmall,
                        fontWeight = FontWeight.SemiBold,
                        color = palette.textPrimary,
                        textAlign = TextAlign.Center,
                    )
                    Text(
                        text = "已接收 ${NativeInbox.formatBytes(ready.totalBytes)}，可以导入到手机酒馆",
                        style = MaterialTheme.typography.bodyMedium,
                        color = palette.textSecondary,
                        textAlign = TextAlign.Center,
                    )
                }
            }
            GlassPrimaryButton(
                text = "导入到手机酒馆",
                onClick = {
                    directOverwrite = false
                    confirmImport = ready.jobId
                },
                enabled = canImport,
                modifier = Modifier.fillMaxWidth(),
            )
            if (connected) {
                GlassSecondaryButton(
                    text = "重新从电脑接收",
                    onClick = { startSync() },
                    enabled = available && selected != null && !busy && submitted.isEmpty(),
                    modifier = Modifier.fillMaxWidth(),
                )
            }
        }

        if (live.waitingDesktopApproval && live.jobId.isEmpty()) {
            SetupNotice("等待电脑允许", "请在电脑弹窗中允许。")
        } else if (live.jobId.isEmpty() && live.phase == "failed") {
            SetupNotice("无法开始", UserErrors.message(live.detail), warning = true)
        }

        val hasRecoverableFailure = live.jobId.isNotEmpty() && !busy &&
            live.phase in setOf("interrupted", "cancelled", "failed")
        val connectionBroken = !connected || !available ||
            (hasRecoverableFailure && (
                live.connectionUsed ||
                    live.detail.contains("ST-E2004", ignoreCase = true) ||
                    live.detail.contains("请重新连接")
                ))
        val needsReconnect = connectionBroken

        if (!showPersistedReady && !busy && live.phase != "ready_for_import" && !hasRecoverableFailure) {
            GlassPrimaryButton(
                text = if (needsReconnect) "连接电脑" else "从电脑初始化",
                onClick = { if (needsReconnect) onOpenDevices() else startSync() },
                enabled = needsReconnect || (available && selected != null && submitted.isEmpty()),
                modifier = Modifier.fillMaxWidth(),
            )
        }

        if (live.jobId.isNotEmpty()) {
            val cancelledPhase = live.phase == "cancelled" ||
                live.detail.contains("ST-E2003", ignoreCase = true) ||
                live.detail.contains("操作已取消")
            val errorPhase = !cancelledPhase && live.phase in setOf("failed", "interrupted", "persistence_failed",
                "completion_unknown", "permission_unknown", "completion_pending")
            val receivedBytes = (live.verifiedBytes + live.currentWrittenBytes).coerceAtMost(
                if (live.totalBytes > 0L) live.totalBytes else Long.MAX_VALUE,
            )
            val speedText = when {
                live.bytesPerSecond >= 1024L * 1024L -> String.format("%.1f MB/s", live.bytesPerSecond / (1024.0 * 1024.0))
                live.bytesPerSecond >= 1024L -> String.format("%.0f KB/s", live.bytesPerSecond / 1024.0)
                live.bytesPerSecond > 0L -> "${live.bytesPerSecond} B/s"
                else -> ""
            }
            val awaitingDesktopApproval = live.waitingDesktopApproval ||
                (live.phase == "preparing" && !live.desktopApproved && live.totalEntries == 0L)
            val progressSubtitle = when {
                cancelledPhase -> if (live.verifiedBytes > 0L) {
                    if (live.connectionUsed) {
                        "已保留 ${NativeInbox.formatBytes(live.verifiedBytes)}，重新连接电脑后可继续接收"
                    } else {
                        "已保留 ${NativeInbox.formatBytes(live.verifiedBytes)}，可继续接收或重新发起"
                    }
                } else if (live.connectionUsed) {
                    "已取消本次迁移，重新连接电脑后即可再次发起"
                } else {
                    "已取消本次迁移，可随时重新发起"
                }
                awaitingDesktopApproval ->
                    "请在电脑端弹窗中点击「允许发送」，确认后将自动开始传输"
                live.phase == "preparing" -> live.detail.ifBlank { "电脑端正在扫描与打包酒馆资料…" }
                live.phase == "indexing" -> if (live.totalEntries > 0L) {
                    "已读取 ${live.indexedEntries} / ${live.totalEntries} 项"
                } else {
                    "正在读取电脑端文件清单…"
                }
                live.phase == "receiving" -> buildString {
                    if (live.totalFiles > 1L) append("${live.verifiedFiles} / ${live.totalFiles} 项  ")
                    append("${NativeInbox.formatBytes(receivedBytes)} / ${NativeInbox.formatBytes(live.totalBytes)}")
                    if (speedText.isNotEmpty()) append("  $speedText")
                }
                live.totalBytes > 0L || live.totalFiles > 0L ->
                    "${live.verifiedFiles} / ${live.totalFiles} 项  ${NativeInbox.formatBytes(live.verifiedBytes)} / ${NativeInbox.formatBytes(live.totalBytes)}"
                else -> ""
            }
            if (live.phase == "ready_for_import") {
                val totalSize = NativeInbox.formatBytes(if (live.totalBytes > 0L) live.totalBytes else live.verifiedBytes)
                ListGroup(modifier = Modifier.fillMaxWidth()) {
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 20.dp, vertical = 24.dp),
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.spacedBy(10.dp),
                    ) {
                        Box(
                            modifier = Modifier
                                .size(56.dp)
                                .clip(CircleShape)
                                .background(palette.success.copy(alpha = 0.14f)),
                            contentAlignment = Alignment.Center,
                        ) {
                            SharedIcon(
                                id = SharedIconId.Check,
                                tint = palette.success,
                                modifier = Modifier.size(26.dp),
                            )
                        }
                        Text(
                            text = "接收完成",
                            style = MaterialTheme.typography.headlineSmall,
                            fontWeight = FontWeight.SemiBold,
                            color = palette.textPrimary,
                            textAlign = TextAlign.Center,
                        )
                        Text(
                            text = "已接收 $totalSize，可以导入到手机酒馆",
                            style = MaterialTheme.typography.bodyMedium,
                            color = palette.textSecondary,
                            textAlign = TextAlign.Center,
                        )
                    }
                }
                GlassPrimaryButton(
                    text = "导入到手机酒馆",
                    onClick = {
                        directOverwrite = false
                        confirmImport = live.jobId
                    },
                    enabled = canImport,
                    modifier = Modifier.fillMaxWidth(),
                )
            } else {
                val friendlyTitle = when {
                    cancelledPhase -> "已取消接收"
                    errorPhase -> UserErrors.message(live.detail.ifBlank { live.phase })
                    awaitingDesktopApproval -> "等待电脑端确认"
                    live.phase == "preparing" -> "正在准备酒馆资料"
                    live.phase == "indexing" -> "正在读取文件清单"
                    live.phase == "receiving" -> "正在接收酒馆文件"
                    live.phase == "verifying" -> "正在校验文件"
                    live.phase in setOf("recovery_checking", "recovery_waiting") -> "正在恢复上次接收"
                    else -> "正在接收酒馆"
                }
                ListGroup(modifier = Modifier.fillMaxWidth()) {
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 24.dp, vertical = 26.dp),
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.spacedBy(10.dp),
                    ) {
                        Box(
                            modifier = Modifier
                                .size(52.dp)
                                .clip(CircleShape)
                                .background(
                                    when {
                                        cancelledPhase -> palette.hairline.copy(alpha = 0.7f)
                                        errorPhase -> palette.danger.copy(alpha = 0.14f)
                                        else -> palette.accent.copy(alpha = 0.12f)
                                    },
                                ),
                            contentAlignment = Alignment.Center,
                        ) {
                            when {
                                cancelledPhase -> {
                                    SharedIcon(
                                        id = SharedIconId.Info,
                                        tint = palette.textSecondary,
                                        modifier = Modifier.size(24.dp),
                                    )
                                }
                                errorPhase -> {
                                    SharedIcon(
                                        id = SharedIconId.Alert,
                                        tint = palette.danger,
                                        modifier = Modifier.size(24.dp),
                                    )
                                }
                                else -> {
                                    androidx.compose.material3.CircularProgressIndicator(
                                        modifier = Modifier.size(24.dp),
                                        strokeWidth = 2.5.dp,
                                        color = palette.accent,
                                    )
                                }
                            }
                        }
                        Text(
                            text = friendlyTitle,
                            style = MaterialTheme.typography.titleMedium,
                            fontWeight = FontWeight.SemiBold,
                            color = if (errorPhase) palette.danger else palette.textPrimary,
                            textAlign = TextAlign.Center,
                        )
                        if (progressSubtitle.isNotBlank()) {
                            Text(
                                text = progressSubtitle,
                                style = MaterialTheme.typography.bodyMedium,
                                color = palette.textSecondary,
                                textAlign = TextAlign.Center,
                            )
                        }
                        if (busy) {
                            val fraction = when {
                                live.phase == "indexing" && live.totalEntries > 0L ->
                                    (live.indexedEntries.toFloat() / live.totalEntries.toFloat()).coerceIn(0f, 1f)
                                live.phase == "receiving" && live.totalBytes > 0L ->
                                    (receivedBytes.toFloat() / live.totalBytes.toFloat()).coerceIn(0f, 1f)
                                live.phase == "receiving" && live.totalFiles > 0L ->
                                    (live.verifiedFiles.toFloat() / live.totalFiles.toFloat()).coerceIn(0f, 1f)
                                else -> null
                            }
                            val barModifier = Modifier
                                .fillMaxWidth()
                                .padding(top = 6.dp)
                                .height(6.dp)
                                .clip(RoundedCornerShape(3.dp))
                            if (fraction != null) {
                                androidx.compose.material3.LinearProgressIndicator(
                                    progress = { fraction },
                                    color = palette.accent,
                                    trackColor = palette.hairline,
                                    modifier = barModifier,
                                )
                            } else {
                                androidx.compose.material3.LinearProgressIndicator(
                                    color = palette.accent,
                                    trackColor = palette.hairline,
                                    modifier = barModifier,
                                )
                            }
                        }
                    }
                }
                if (busy) {
                    GlassSecondaryButton("取消接收", onClick = { node.bootstrap.cancel() }, modifier = Modifier.fillMaxWidth())
                }
                if (!busy && live.phase in setOf("interrupted", "cancelled", "failed")) {
                    if (connectionBroken) {
                        GlassPrimaryButton(
                            text = "重新连接电脑",
                            onClick = {
                                submitted = ""
                                node.close()
                                onOpenDevices()
                            },
                            modifier = Modifier.fillMaxWidth(),
                        )
                    } else if (live.verifiedBytes > 0L) {
                        GlassPrimaryButton(
                            text = "重新核对并继续",
                            onClick = { node.bootstrap.resume(live.jobId) },
                            enabled = submitted.isEmpty(),
                            modifier = Modifier.fillMaxWidth(),
                        )
                        GlassSecondaryButton(
                            text = "重新发起初始化",
                            onClick = { startSync() },
                            enabled = selected != null && submitted.isEmpty(),
                            modifier = Modifier.fillMaxWidth(),
                        )
                    } else {
                        GlassPrimaryButton(
                            text = "重新发起初始化",
                            onClick = { startSync() },
                            enabled = selected != null && submitted.isEmpty(),
                            modifier = Modifier.fillMaxWidth(),
                        )
                    }
                }
            }
        }
    }
    if (error.isNotBlank()) SetupNotice("提示", UserErrors.message(error), warning = true)
    confirmImport?.let { expectedJob ->
        val palette = LocalGlassPalette.current
        AlertDialog(
            onDismissRequest = { confirmImport = null },
            title = { Text(if (currentInstancePresent) "替换当前酒馆？" else "导入酒馆？") },
            text = {
                androidx.compose.foundation.layout.Column {
                    Text(
                        if (currentInstancePresent) {
                            if (directOverwrite) "直接覆盖现有酒馆，不保留旧版备份。"
                            else "导入前会自动备份当前酒馆，随时可以回退。"
                        } else "文件已就绪，导入后即可直接启动酒馆。",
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
                            Text("直接覆盖（不保留旧备份）", color = palette.textPrimary)
                        }
                    }
                }
            },
            confirmButton = {
                val dangerAction = directOverwrite && currentInstancePresent
                androidx.compose.material3.Button(
                    onClick = {
                        val keepRecoveryPoint = !directOverwrite
                        confirmImport = null
                        val matchesLive = live.jobId == expectedJob && live.phase == "ready_for_import"
                        val matchesPersisted = persistedReadyJob?.jobId == expectedJob
                        if (canImport && (matchesLive || matchesPersisted)) {
                            onImport(expectedJob, currentInstancePresent, keepRecoveryPoint)
                        } else error = "状态已变化，请重试。"
                    },
                    colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                        containerColor = if (dangerAction) palette.danger else palette.accent,
                        contentColor = androidx.compose.ui.graphics.Color.White,
                    ),
                ) { Text(if (dangerAction) "确认覆盖" else "开始导入") }
            },
            dismissButton = {
                TextButton(onClick = { confirmImport = null }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
    confirmRecovery?.let { expected ->
        val job = expected.job
        val palette = LocalGlassPalette.current
        AlertDialog(onDismissRequest = { confirmRecovery = null; recoveryJobId = null },
            title = { Text("继续上次的传输？") },
            text = { Text("来源电脑：${node.peerName(job.scope.peer)}\n共 ${job.entries} 项（${NativeInbox.formatBytes(job.bytes)}），将继续校验上次未完成的记录。") },
            confirmButton = {
                androidx.compose.material3.Button(
                    onClick = {
                        confirmRecovery = null; recoveryJobId = null
                        if (!canRecoverNow(expected)) error = "连接状态已变化，请重试。"
                        else { error = ""; submitted = job.scope.job; node.bootstrap.recoverCandidate(expected, scopeConfirmed = true) }
                    },
                    colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = androidx.compose.ui.graphics.Color.White,
                    ),
                ) { Text("继续") }
            },
            dismissButton = {
                TextButton(onClick = { confirmRecovery = null; recoveryJobId = null }) {
                    Text("取消", color = palette.textSecondary)
                }
            })
    }
    if (recoveryJobId != null && confirmRecovery == null) SetupFact("候选核对", "正在读取原作业记录")
    if (!BootstrapProtocol.ENABLED && showJobs) BootstrapJobsSection(node, onSelectRecovery = { id ->
        if (canRecoverNow()) { error = ""; recoveryJobId = id }
    }, recoveryEnabled = available && !busy && submitted.isEmpty() && recoveryJobId == null)
}
