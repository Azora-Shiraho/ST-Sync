package stsync.android.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import stsync.android.NativeNode

// Per-computer detail: connection state, shared folder authorization, receiving,
// task query and the destructive removal action in its own section.
@Composable
fun DeviceDetailPage(
    node: NativeNode,
    peer: String,
    onReceive: () -> Unit,
    onBack: () -> Unit,
) {
    val status by node.status.collectAsState()
    val push by node.push.stateFlow.collectAsState()
    val palette = LocalGlassPalette.current
    val connected = status.connectedPeer == peer
    var confirmRemove by remember { mutableStateOf(false) }
    var shareError by remember { mutableStateOf<String?>(null) }

    val folderPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) {
            shareError = runCatching { node.shareFolder(peer, uri) }.exceptionOrNull()?.let {
                "无法访问此文件夹。请选择手机本地存储中的文件夹，并允许读取。"
            }
        }
    }

    GlassScaffold(title = node.peerName(peer), onBack = onBack) {
        SectionHeader("连接")
        ListGroup {
            ListRow(
                title = "状态",
                trailing = {
                    StatusPill(
                        text = if (connected) "已连接" else "可重新连接",
                        tone = if (connected) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "最近连接",
                trailing = {
                    Text(
                        text = node.lastSeen(peer),
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textSecondary,
                    )
                },
            )
        }

        SectionHeader("共享文件夹")
        ListGroup {
            ListRow(
                title = "共享文件夹",
                subtitle = if (node.hasShare(peer)) {
                    node.sharedName(peer) + " · 已授予读取权限"
                } else {
                    "尚未选择。电脑只能读取你选中的文件夹。"
                },
                trailing = {
                    if (node.hasShare(peer)) {
                        GlassTextButton(
                            text = "停止共享",
                            onClick = {
                                shareError = runCatching { node.removeShare(peer) }.exceptionOrNull()?.let {
                                    "未能停止共享，请重试。"
                                }
                            },
                        )
                    }
                },
            )
            RowDivider()
            ListRow(
                title = "选择同步内容",
                subtitle = "通过系统文件夹选择器授予只读访问。",
                onClick = {
                    shareError = null
                    folderPicker.launch(null)
                },
                trailing = { TrailingChevron() },
            )
        }
        shareError?.let {
            Text(
                text = it,
                style = MaterialTheme.typography.bodySmall,
                color = palette.danger,
                modifier = Modifier.fillMaxWidth().padding(horizontal = 4.dp),
            )
        }

        SectionHeader("接收")
        ListGroup {
            ListRow(
                title = "接收电脑文件",
                subtitle = when {
                    !connected -> "电脑连接已断开，连接后可接收"
                    !push.manifestAvailable -> "电脑尚未配置共享目录，或对方版本暂不支持"
                    else -> push.manifestState
                },
                onClick = onReceive,
                trailing = { TrailingChevron() },
            )
        }

        SectionHeader("任务")
        ListGroup {
            ListRow(
                title = "刷新任务",
                subtitle = push.taskQuery,
                onClick = if (push.queryAvailable) {
                    { node.push.queryRemoteTasks() }
                } else {
                    null
                },
                trailing = if (push.queryAvailable) {
                    { TrailingChevron() }
                } else {
                    null
                },
            )
        }

        SectionHeader("危险操作")
        ListGroup {
            ListRow(
                title = "移除设备",
                subtitle = "移除后再次连接需要重新允许，手机上的文件会保留。",
                danger = true,
                onClick = { confirmRemove = true },
                trailing = { TrailingChevron() },
            )
        }
        Spacer(Modifier.height(8.dp))
    }

    if (confirmRemove) {
        AlertDialog(
            onDismissRequest = { confirmRemove = false },
            title = { Text("移除设备") },
            text = {
                Text(
                    "移除 " + node.peerName(peer) +
                        " 的连接权限。再次连接时需要重新允许，手机上的文件会保留。",
                )
            },
            confirmButton = {
                TextButton(onClick = {
                    confirmRemove = false
                    node.revoke(peer)
                    onBack()
                }) { Text("确认移除") }
            },
            dismissButton = {
                TextButton(onClick = { confirmRemove = false }) { Text("取消") }
            },
        )
    }
}
