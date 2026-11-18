package stsync.android.ui

import android.content.Context
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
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

// Development diagnostics: complete fingerprints, ports, capability names, raw
// errors and the on-device sample check. Nothing here is needed for daily use.
@Composable
fun DiagnosticsPage(node: NativeNode, onBack: () -> Unit) {
    val context = LocalContext.current
    val palette = LocalGlassPalette.current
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

        GlassSurface(tier = GlassTier.Content, modifier = Modifier.fillMaxWidth()) {
            SectionTitle(text = "原生桥接", subtitle = "共享核心与协议的 JNI 边界。")
            Spacer(Modifier.height(8.dp))
            KeyValueRow("应用", stringResource(R.string.app_name))
            KeyValueRow(
                "native bridge",
                if (status.connected) "native bridge: connected" else "native bridge: unavailable",
            )
            KeyValueRow("protocol", "protocol: " + status.protocol)
            KeyValueRow("known capabilities", "known capabilities: " + status.capabilities)
            KeyValueRow("构建", status.build, selectable = true)
            status.detail?.let { KeyValueRow("错误", it, selectable = true) }
        }

        GlassSurface(tier = GlassTier.Content, modifier = Modifier.fillMaxWidth()) {
            SectionTitle(text = "设备侧核对", subtitle = "读取打包进 APK 的共享样本。")
            Spacer(Modifier.height(8.dp))
            val current = summary
            Text(
                text = when {
                    running -> "设备侧核对：进行中…"
                    current == null -> "设备侧核对：未取得结果"
                    else -> "设备侧核对：通过 " + current.passed + " 项 / 失败 " + current.failed +
                        " 项（共 " + current.total + " 项）"
                },
                style = MaterialTheme.typography.bodyMedium,
                color = palette.textPrimary,
            )
            current?.failures?.take(8)?.forEach { failure ->
                Text("· " + failure, style = MaterialTheme.typography.bodySmall, color = palette.danger)
            }
            current?.let { result ->
                Spacer(Modifier.height(4.dp))
                Text(
                    text = "报告：" + result.reportPath,
                    style = MaterialTheme.typography.bodySmall,
                    color = palette.textSecondary,
                )
            }
            Spacer(Modifier.height(6.dp))
            GlassSecondaryButton(text = "重新核对", enabled = !running, onClick = { runCount += 1 })
        }

        GlassSurface(tier = GlassTier.Content, modifier = Modifier.fillMaxWidth()) {
            SectionTitle(text = "连接身份", subtitle = "完整证书指纹与配对状态。")
            Spacer(Modifier.height(8.dp))
            Text(nodeStatus.detail, style = MaterialTheme.typography.bodyMedium, color = palette.textPrimary)
            if (nodeStatus.port != 0) {
                KeyValueRow("端口", "端口：" + nodeStatus.port)
                SelectionContainer {
                    Text(
                        "本机证书指纹：" + nodeStatus.fingerprint,
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textPrimary,
                    )
                }
            }
            if (nodeStatus.pendingPeer.isNotEmpty()) {
                Spacer(Modifier.height(6.dp))
                SelectionContainer {
                    Text(
                        "对端证书指纹：" + nodeStatus.pendingPeer,
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textPrimary,
                    )
                }
                Spacer(Modifier.height(6.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    GlassPrimaryButton(text = "确认配对", onClick = { node.confirm(true) })
                    GlassSecondaryButton(text = "拒绝配对", onClick = { node.confirm(false) })
                }
            }
            Spacer(Modifier.height(8.dp))
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                GlassPrimaryButton(
                    text = "启动原生验证节点",
                    enabled = nodeStatus.port == 0,
                    onClick = { node.start() },
                )
                GlassSecondaryButton(
                    text = "停止节点",
                    enabled = nodeStatus.port != 0,
                    onClick = { node.close() },
                )
            }
            nodeStatus.peers.forEach { peer ->
                Spacer(Modifier.height(8.dp))
                SelectionContainer {
                    Text(
                        "已配对设备：" + peer,
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textPrimary,
                    )
                }
                GlassTextButton(
                    text = "撤销配对 " + peer.take(12),
                    danger = true,
                    onClick = { node.revoke(peer) },
                )
            }
            if (nodeStatus.peers.isEmpty()) {
                Spacer(Modifier.height(8.dp))
                GlassTextButton(
                    text = "清除未配对的验证身份",
                    enabled = nodeStatus.port == 0,
                    onClick = { node.resetUnpairedIdentity() },
                )
            }
        }

        GlassSurface(tier = GlassTier.Content, modifier = Modifier.fillMaxWidth()) {
            SectionTitle(text = "传输诊断", subtitle = "电脑能力、暂存记录与安全错误摘要。")
            Spacer(Modifier.height(8.dp))
            KeyValueRow(
                "电脑能力",
                if (nodeStatus.peerCapabilities.isEmpty()) "（未连接或未报告）"
                else nodeStatus.peerCapabilities.joinToString("\n"),
                selectable = true,
            )
            KeyValueRow("本机暂存目录", inboxRoot(context), selectable = true)
            KeyValueRow("已校验暂存", push.stagedCount.toString() + " 项")
            KeyValueRow("清单状态", push.manifestState)
            KeyValueRow("最近查询", push.taskQuery)
            KeyValueRow("最近错误", push.diagnosticError.ifEmpty { "（无）" }, selectable = true)
            KeyValueRow("本机任务记录", push.localTasks.size.toString() + " 项")
            KeyValueRow("电脑任务记录", push.remoteTasks.size.toString() + " 项")
        }
        GlassSurface(tier = GlassTier.Content, modifier = Modifier.fillMaxWidth()) {
            SectionTitle(text = "完整接续诊断", subtitle = "仅显示错误码与允许公开的数字字段。")
            Spacer(Modifier.height(8.dp))
            KeyValueRow("作业阶段", bootstrap.phase)
            KeyValueRow("最近错误", bootstrap.diagnosticError.ifEmpty { "（无）" }, selectable = true)
        }
    }
}

private fun inboxRoot(context: Context): String =
    java.io.File(context.filesDir, "receive").absolutePath

// Result of one attempt to reach the shared core through the JNI bridge.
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
