package stsync.android.ui

import stsync.android.PairedWholeEndpoint
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Column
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
import stsync.android.NativePush

@Composable
fun DeviceDetailPage(
    node: NativeNode,
    peer: String,
    onReceive: () -> Unit,
    onOpenTask: (String) -> Unit,
    onOpenActivity: () -> Unit,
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
        SectionHeader("设备")
        ListGroup {
            ListRow(
                title = "连接状态",
                subtitle = if (connected) "电脑已连接到这部手机。" else "连接已中断。请在电脑重新选择这部手机。",
                trailing = {
                    StateChip(
                        text = if (connected) "已连接" else "已断开",
                        tone = if (connected) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
            RowDivider()
            ListRow(title = "最近连接", subtitle = node.lastSeen(peer))
        }

        SectionHeader("共享给这台电脑的文件夹")
        ListGroup {
            ListRow(
                title = "共享状态",
                subtitle = if (node.hasShare(peer)) {
                    node.sharedName(peer) + " · 允许此电脑只读访问"
                } else {
                    "尚未选择。电脑只能读取你授权的文件夹。"
                },
                trailing = {
                    StateChip(
                        text = if (node.hasShare(peer)) "已授权" else "未选择",
                        tone = if (node.hasShare(peer)) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
            if (node.hasShare(peer)) {
                RowDivider()
                ListRow(title = "共享来源", subtitle = node.sharedPath(peer))
            }
            if (PairedWholeEndpoint.LIVE) {
                RowDivider()
                val permitted=node.hasWholeTavern(peer)
                ListRow(title = if(permitted) "撤销内置酒馆同步" else "允许同步内置酒馆", onClick = {
                    if(permitted){node.revokeWholeTavern(peer);shareError=null}
                    else shareError=if(node.grantWholeTavernAfterConsent(peer)) null else "请先连接电脑并准备内置酒馆"
                })
            }
            RowDivider()
            ListRow(
                title = "共享内置酒馆资料",
                subtitle = "角色、聊天、世界书与预设；切换当前共享来源",
                onClick = {
                    shareError = runCatching { node.shareEmbeddedData(peer) }.exceptionOrNull()?.let { "请先准备内置酒馆资料" }
                },
            )
            RowDivider()
            ListRow(
                title = "作为电脑初始化来源",
                subtitle = "电脑首次设置用；切换当前共享来源",
                onClick = {
                    shareError = runCatching { node.shareEmbeddedSetup(peer) }.exceptionOrNull()?.let { "请先准备内置酒馆与资料" }
                },
            )
            RowDivider()
            ListRow(
                title = if (node.hasShare(peer)) "更换共享文件夹" else "选择共享文件夹",
                subtitle = "通过 Android 文件夹选择器授予读取权限。",
                onClick = {
                    shareError = null
                    folderPicker.launch(null)
                },
                trailing = { TrailingChevron() },
            )
            if (node.hasShare(peer)) {
                RowDivider()
                ListRow(
                    title = "停止共享",
                    subtitle = "撤销这台电脑的后续读取权限。",
                    onClick = {
                        shareError = runCatching { node.removeShare(peer) }.exceptionOrNull()?.let {
                            "未能停止共享，请重试。"
                        }
                    },
                    danger = true,
                )
            }
        }
        shareError?.let {
            Text(
                text = it,
                style = MaterialTheme.typography.bodySmall,
                color = palette.danger,
                modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp),
            )
        }

        SectionHeader("初始化与资料同步")
        ListGroup {
            ListRow(title = "完整初始化", subtitle = "当前手机尚未开放从电脑完整初始化酒馆。此处不会建立或替换运行实例，也不能用逐文件接收替代。")
            RowDivider()
            ListRow(title = "酒馆资料同步", subtitle = "资料同步需要识别关联内容并确认写入目标。本页只管理连接、共享和暂存文件，不会自动把资料写入酒馆。")
        }
        SectionHeader("高级文件接收")
        ListGroup {
            ListRow(
                title = "选择文件并暂存",
                subtitle = when {
                    !connected -> "电脑连接已中断。重新连接后可以读取清单。"
                    !push.manifestAvailable -> "电脑尚未开放文件接收能力。请检查电脑端共享设置。"
                    push.scopeReady -> push.manifestState
                    else -> "按文件选择并保存到手机暂存区，不安装酒馆，也不自动合并资料。"
                },
                onClick = onReceive,
                trailing = { TrailingChevron() },
            )
        }

        val tasks = remember(push.localTasks, push.remoteTasks, peer) {
            (push.localTasks + push.remoteTasks)
                .filter { it.peerId == peer }
                .distinctBy { it.taskId.ifEmpty { it.path + it.updatedUtc } }
                .sortedByDescending { it.updatedUtc }
                .take(3)
        }
        SectionHeader("最近活动", if (tasks.isNotEmpty()) "查看全部" else null, onOpenActivity.takeIf { tasks.isNotEmpty() })
        ListGroup {
            if (tasks.isEmpty()) {
                EmptyState("与这台电脑有关的任务会显示在这里。")
            } else {
                tasks.forEachIndexed { index, task ->
                    if (index > 0) RowDivider()
                    val state = if (task.taskId == push.currentTaskId) "receiving" else task.state
                    ListRow(
                        title = task.path.substringAfterLast('/'),
                        subtitle = taskStateLabel(state),
                        onClick = { onOpenTask(task.taskId) },
                        trailing = { StateChip(taskStateLabel(state), taskStateTone(state)) },
                    )
                }
            }
        }

        Spacer(Modifier.height(8.dp))
        SectionHeader("移除设备")
        ListGroup {
            ListRow(
                title = "移除此电脑",
                subtitle = "撤销连接与共享授权。手机上的文件会保留。",
                danger = true,
                onClick = { confirmRemove = true },
                trailing = { TrailingChevron() },
            )
        }
    }

    if (confirmRemove) {
        AlertDialog(
            onDismissRequest = { confirmRemove = false },
            title = { Text("移除此电脑") },
            text = {
                Text("移除 " + node.peerName(peer) + " 的连接和共享授权。再次连接时需要重新允许，手机上的文件会保留。")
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
