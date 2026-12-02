package stsync.android.ui

import android.content.Context
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import stsync.android.NativeNode
import stsync.android.R
import stsync.bridge.OnDeviceCheck
import stsync.bridge.StsyncBridge

@Composable
fun DiagnosticsPage(node: NativeNode, onBack: () -> Unit) {
    val context = LocalContext.current
    val status = remember { readBridgeStatus() }
    val nodeStatus by node.status.collectAsState()
    val push by node.push.stateFlow.collectAsState()
    val bootstrap by node.bootstrap.stateFlow.collectAsState()
    var summary by remember { mutableStateOf<OnDeviceCheck.Summary?>(null) }
    var running by remember { mutableStateOf(true) }
    var runCount by remember { mutableIntStateOf(0) }

    LaunchedEffect(runCount) {
        running = true
        summary = withContext(Dispatchers.IO) { OnDeviceCheck.run(context) }
        running = false
    }

    GlassScaffold(title = "开发诊断", onBack = onBack) {
        PrivateDiagnosticCard()

        SectionHeader("原生桥接")
        ListGroup {
            ListRow(
                title = stringResource(R.string.app_name),
                subtitle = "协议 ${status.protocol} · 能力 ${status.capabilities} 项",
                trailing = {
                    StateChip(
                        text = if (status.connected) "已连接" else "不可用",
                        tone = if (status.connected) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
            RowDivider()
            ListRow(title = "构建", subtitle = status.build)
            status.detail?.let {
                RowDivider()
                ListRow(title = "错误", subtitle = it, danger = true)
            }
        }

        SectionHeader(
            title = "设备侧核对",
            actionText = if (running) null else "重新核对",
            onAction = if (running) null else ({ runCount += 1 }),
        )
        ListGroup {
            val current = summary
            ListRow(
                title = when {
                    running -> "正在核对…"
                    current == null -> "未取得结果"
                    else -> "通过 ${current.passed} / 失败 ${current.failed}（共 ${current.total}）"
                },
                subtitle = current?.reportPath,
                trailing = if (!running && current != null) ({
                    StateChip(
                        text = if (current.failed == 0) "通过" else "异常",
                        tone = if (current.failed == 0) StatusTone.Connected else StatusTone.Waiting,
                    )
                }) else null,
            )
            current?.failures?.take(6)?.forEach { failure ->
                RowDivider()
                ListRow(title = failure, danger = true)
            }
        }

        SectionHeader("连接身份")
        ListGroup {
            ListRow(
                title = if (nodeStatus.port != 0) "端口 ${nodeStatus.port}" else "节点未启动",
                subtitle = nodeStatus.detail.ifBlank { null },
            )
            if (nodeStatus.port != 0) {
                RowDivider()
                ListRow(title = "本机指纹", subtitle = nodeStatus.fingerprint)
            }
            if (nodeStatus.pendingPeer.isNotEmpty()) {
                RowDivider()
                ListRow(title = "待确认指纹", subtitle = nodeStatus.pendingPeer)
                Row(
                    modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 10.dp),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    GlassPrimaryButton(text = "确认配对", onClick = { node.confirm(true) }, modifier = Modifier.weight(1f))
                    GlassSecondaryButton(text = "拒绝", onClick = { node.confirm(false) }, modifier = Modifier.weight(1f))
                }
            }
            RowDivider()
            ListRow(
                title = if (nodeStatus.port == 0) "启动节点" else "停止节点",
                onClick = { if (nodeStatus.port == 0) node.start() else node.close() },
                danger = nodeStatus.port != 0,
            )
            nodeStatus.peers.forEach { peer ->
                RowDivider()
                ListRow(
                    title = "撤销配对 ${peer.take(12)}",
                    subtitle = peer,
                    danger = true,
                    onClick = { node.revoke(peer) },
                )
            }
            if (nodeStatus.peers.isEmpty() && nodeStatus.port == 0) {
                RowDivider()
                ListRow(
                    title = "清除未配对身份",
                    danger = true,
                    onClick = { node.resetUnpairedIdentity() },
                )
            }
        }

        SectionHeader("传输与接续")
        ListGroup {
            ListRow(title = "暂存目录", subtitle = inboxRoot(context))
            RowDivider()
            ListRow(
                title = "任务与暂存",
                subtitle = "暂存 ${push.stagedCount} · 本机 ${push.localTasks.size} · 电脑 ${push.remoteTasks.size}",
            )
            RowDivider()
            ListRow(title = "接续阶段", subtitle = bootstrap.phase.ifBlank { "空闲" })
            val err = bootstrap.diagnosticError.ifBlank { push.diagnosticError }
            if (err.isNotBlank()) {
                RowDivider()
                ListRow(title = "最近错误", subtitle = err, danger = true)
            }
            if (nodeStatus.peerCapabilities.isNotEmpty()) {
                RowDivider()
                ListRow(title = "电脑能力", subtitle = nodeStatus.peerCapabilities.joinToString(" · "))
            }
        }
        Spacer(Modifier.height(8.dp))
    }
}

private fun inboxRoot(context: Context): String =
    java.io.File(context.filesDir, "receive").absolutePath

private data class BridgeStatus(
    val connected: Boolean,
    val protocol: String,
    val build: String,
    val capabilities: Int,
    val detail: String?,
)

private fun readBridgeStatus(): BridgeStatus = try {
    StsyncBridge.load()
    BridgeStatus(
        connected = true,
        protocol = StsyncBridge.protocolVersion(),
        build = StsyncBridge.nativeBuildInfo(),
        capabilities = StsyncBridge.knownCapabilities().size,
        detail = null,
    )
} catch (error: Throwable) {
    BridgeStatus(
        connected = false,
        protocol = "-",
        build = "-",
        capabilities = 0,
        detail = error.message ?: error.javaClass.simpleName,
    )
}
