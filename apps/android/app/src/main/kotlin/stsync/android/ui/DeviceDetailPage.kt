package stsync.android.ui

import stsync.android.PairedWholeEndpoint
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.ui.Alignment
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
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
    onOpenComputerInit: () -> Unit = {},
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
        val heroShape = RoundedCornerShape(26.dp)
        val heroBrush = Brush.verticalGradient(
            colors = if (palette.dark) {
                listOf(palette.contentTint, palette.accent.copy(alpha = 0.14f))
            } else {
                listOf(palette.contentTint, palette.accent.copy(alpha = 0.05f))
            },
        )
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .clip(heroShape)
                .background(heroBrush)
                .border(1.dp, palette.hairline, heroShape)
                .padding(20.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Box(
                    modifier = Modifier
                        .size(48.dp)
                        .clip(RoundedCornerShape(15.dp))
                        .background(palette.accent.copy(alpha = if (palette.dark) 0.22f else 0.10f)),
                    contentAlignment = Alignment.Center,
                ) {
                    SetupLineIcon(SetupGlyph.Sync, Modifier.size(24.dp))
                }
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                    Text(
                        text = if (connected) "已连接到这台电脑" else "当前未连接",
                        style = MaterialTheme.typography.titleLarge,
                        color = palette.textPrimary,
                    )
                    Text(
                        text = "最近连接：${node.lastSeen(peer)}",
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textSecondary,
                    )
                }
                StateChip(
                    text = if (connected) "已连接" else "已断开",
                    tone = if (connected) StatusTone.Connected else StatusTone.Idle,
                )
            }
            GlassPrimaryButton(
                text = "从这台电脑初始化酒馆",
                onClick = onOpenComputerInit,
                modifier = Modifier.fillMaxWidth(),
            )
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

        SectionHeader("从电脑初始化与同步")
        ListGroup {
            ListRow(
                title = "从电脑初始化完整酒馆",
                subtitle = "从这台电脑迁移完整酒馆、扩展与资料（需先停止电脑端酒馆并在电脑端确认）",
                onClick = onOpenComputerInit,
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "日常双向同步",
                subtitle = "已开启「允许同步内置酒馆」后，直接到电脑端「同步」页点击一键同步即可。",
            )
        }
        SectionHeader("高级 · 单文件暂存接收")
        ListGroup {
            ListRow(
                title = "按文件选择并暂存",
                subtitle = when {
                    !connected -> "电脑未连接，重连后可查看共享文件。"
                    !push.manifestAvailable -> "电脑尚未共享目录，请先在电脑端开启共享。"
                    push.scopeReady -> push.manifestState
                    else -> "仅将选中文件保存到手机暂存区，不会修改或覆盖当前酒馆。"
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
