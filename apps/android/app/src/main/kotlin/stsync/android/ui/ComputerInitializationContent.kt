package stsync.android.ui

import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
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
    onImport: (String, Boolean) -> Unit,
) {
    val context = LocalContext.current.applicationContext
    val status by node.status.collectAsState()
    val live by node.bootstrap.stateFlow.collectAsState()
    val connected = status.connectedPeer.isNotEmpty()
    val peerSupportsBootstrap = BootstrapProtocol.CAPABILITY_V2 in status.peerCapabilities
    val peerSupportsScope = BootstrapProtocol.SCOPE_CAPABILITY in status.peerCapabilities
    var showJobs by rememberSaveable { mutableStateOf(false) }
    // Never restore a confirmation across process/configuration recreation.
    var confirmSource by remember { mutableStateOf<BootstrapSourceSelection?>(null) }
    var confirmImport by remember { mutableStateOf<String?>(null) }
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
    LaunchedEffect(status.connectedPeer, selected, available) {
        confirmSource = null
    }
    LaunchedEffect(live.jobId, live.phase, live.detail) {
        submitted = ""
    }
    if (!BootstrapProtocol.ENABLED) {
        ComputerInitializationOverview(
            connection = if (connected) node.peerName(status.connectedPeer) else "尚未连接电脑",
            capabilityDetail = if (peerSupportsBootstrap) "电脑支持完整目录协议，当前构建仍等待双端验收。" else "需要双方支持完整目录 v2 协议；不会降级为逐文件导入。",
            showJobs = showJobs,
            onOpenDevices = onOpenDevices,
            onToggleJobs = { showJobs = !showJobs },
        )
    } else {
        SectionHeader("从电脑完整接续")
        SetupFact("电脑", if (connected) node.peerName(status.connectedPeer) else "尚未连接")
        SetupFact("共享来源", selected?.label?.takeIf { it.isNotBlank() } ?: "尚未读取电脑授权范围")
        SetupNotice("完整目录与浏览器状态", "传输程序、依赖、资料、插件、空目录及受支持的浏览器状态，包含可能敏感的聊天与设置。电脑还会要求选择受管实例和当前账号。手机先存入隔离副本，不会在接收时覆盖当前酒馆。")
        when {
            !connected -> SetupNotice("尚未连接电脑", "请先通过下方“管理电脑连接”连接电脑。")
            status.peerCapabilities.isEmpty() -> SetupNotice("正在确认电脑能力", "连接确认完成后，可读取电脑授权范围。")
            !peerSupportsBootstrap -> SetupNotice("电脑未开放完整接续", "请使用支持完整目录 v2 的电脑端并授权完整实例根目录；不会自动降级。", warning = true)
            !peerSupportsScope -> SetupNotice("电脑未提供来源选择", "电脑端缺少授权范围查询能力，请使用配套版本；不会猜测目录或自动扫描整个实例。", warning = true)
        }
        if (live.jobId.isEmpty() && live.phase == "failed") SetupNotice("请求未开始", live.detail, warning = true)
        GlassTextButton("管理电脑连接", onOpenDevices)
        GlassSecondaryButton("读取电脑授权范围", onRefreshSource,
            enabled = available && !busy && submitted.isEmpty(), modifier = Modifier.fillMaxWidth())
        GlassPrimaryButton("请求完整接续", onClick = { selected?.let { confirmSource = it } },
            enabled = available && selected != null && !busy && submitted.isEmpty(), modifier = Modifier.fillMaxWidth())
        if (live.jobId.isNotEmpty()) {
            SetupFact("当前进度", live.detail.ifBlank { live.phase })
            SetupFact("已校验", "${live.verifiedFiles} / ${live.totalFiles} 个文件 · ${NativeInbox.formatBytes(live.verifiedBytes)} / ${NativeInbox.formatBytes(live.totalBytes)}")
            if (busy) GlassSecondaryButton("取消本次接收", onClick = { node.bootstrap.cancel() }, modifier = Modifier.fillMaxWidth())
            if (!busy && live.phase in setOf("interrupted", "cancelled", "failed")) {
                GlassSecondaryButton("重新核对并继续", onClick = { node.bootstrap.resume(live.jobId) },
                    enabled = available && submitted.isEmpty(), modifier = Modifier.fillMaxWidth())
            }
            if (live.phase == "ready_for_import") {
                SetupNotice("已完整接收，尚未切换", "下一步会创建独立手机运行副本并准备本机依赖。已有实例将保留恢复点，导入完成不代表浏览器状态已恢复。")
                GlassPrimaryButton("准备手机运行副本", onClick = { confirmImport = live.jobId },
                    enabled = canImport, modifier = Modifier.fillMaxWidth())
            }
        }
        GlassSecondaryButton(if (showJobs) "收起历史作业" else "查看历史作业", onClick = { showJobs = !showJobs }, modifier = Modifier.fillMaxWidth())
    }
    if (error.isNotBlank()) SetupNotice("未开始操作", error, warning = true)
    confirmSource?.let { expected ->
        AlertDialog(onDismissRequest = { confirmSource = null },
            title = { Text("从 ${node.peerName(expected.peerId)} 接收完整实例？") },
            text = { Text("来源：${expected.label.ifBlank { "电脑授权的实例根目录" }}\n包含全部资料、插件及受支持浏览器状态。电脑端仍须确认实际实例和账号。手机至少保留 1 GiB 空间；内容先进入隔离暂存，不覆盖当前实例。") },
            confirmButton = { TextButton(onClick = {
                confirmSource = null
                error = ""
                if (expected != selected || expected != node.bootstrapSource.value || node.status.value.connectedPeer != expected.peerId || !available || busy || submitted.isNotEmpty()) {
                    error = "连接或共享来源已变化，请重新读取并确认。"
                } else runCatching {
                    submitted = node.bootstrap.start(expected.mappingId, expected.rootId, "",
                        BootstrapProtocol.categories, 1024L * 1024L * 1024L, scopeConfirmed = true, version = 2)
                }.onFailure { error = it.message ?: "无法开始接收"; submitted = "" }
            }) { Text("确认请求") } },
            dismissButton = { TextButton(onClick = { confirmSource = null }) { Text("取消") } })
    }
    confirmImport?.let { expectedJob ->
        AlertDialog(onDismissRequest = { confirmImport = null }, title = { Text("准备并切换手机运行副本？") },
            text = { Text(if (currentInstancePresent) "当前实例将保留恢复点；导入会准备独立运行副本，核验后才切换。请确认不再编辑当前手机酒馆。" else "将从已校验作业准备手机运行副本及本机依赖。失败时保留接收数据，不自动启动服务。") },
            confirmButton = { TextButton(onClick = {
                confirmImport = null
                if (canImport && live.jobId == expectedJob && live.phase == "ready_for_import") onImport(expectedJob, currentInstancePresent)
                else error = "作业状态或本机准备状态已变化，请重新核对。"
            }) { Text("确认准备") } },
            dismissButton = { TextButton(onClick = { confirmImport = null }) { Text("取消") } })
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
    if (recoveryJobId != null && confirmRecovery == null) SetupFact("候选核对", "正在只读读取原作业记录")
    if (showJobs) BootstrapJobsSection(node, onSelectRecovery = { id ->
        if (canRecoverNow()) { error = ""; recoveryJobId = id }
    }, recoveryEnabled = available && !busy && submitted.isEmpty() && recoveryJobId == null)
}
