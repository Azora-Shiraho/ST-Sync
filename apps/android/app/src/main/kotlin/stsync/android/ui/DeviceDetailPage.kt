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
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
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
    val scope = rememberCoroutineScope()
    val connected = status.connectedPeer == peer
    var confirmRemove by remember { mutableStateOf(false) }
    var showRename by remember { mutableStateOf(false) }
    var aliasDraft by remember { mutableStateOf("") }
    var shareError by remember { mutableStateOf<String?>(null) }
    var shareBusy by remember { mutableStateOf(false) }
    val context = androidx.compose.ui.platform.LocalContext.current
    var phoneHasTavern by remember { mutableStateOf(false) }
    var syncRequestBusy by remember { mutableStateOf(false) }
    var syncRequestFeedback by remember { mutableStateOf("") }
    androidx.compose.runtime.LaunchedEffect(connected) {
        if (!connected) syncRequestFeedback = ""
        phoneHasTavern = withContext(Dispatchers.IO) {
            runCatching { stsync.android.EmbeddedHost.snapshot(context.applicationContext).managed }.getOrDefault(false)
        }
    }
    val displayName = remember(status.sharesRevision, peer) { node.peerName(peer) }

    fun runShareIo(fallbackError: String?, block: () -> Boolean) {
        if (shareBusy) return
        shareBusy = true
        scope.launch {
            val result = withContext(Dispatchers.IO) {
                runCatching { block() }
            }
            shareError = when {
                result.isFailure -> fallbackError ?: "操作失败，请稍后重试。"
                result.getOrDefault(false) -> null
                else -> fallbackError
            }
            shareBusy = false
        }
    }

    val folderPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) {
            runShareIo("无法访问此文件夹。请选择手机本地存储中的文件夹，并允许读取。") {
                node.shareFolder(peer, uri)
                true
            }
        }
    }

    GlassScaffold(
        title = displayName,
        onBack = onBack,
        actions = {
            GlassTextButton("备注", onClick = {
                aliasDraft = displayName
                showRename = true
            })
        },
    ) {
        val heroShape = RoundedCornerShape(22.dp)
        val material = LocalUiMaterial.current
        val heroBg = if (material == UiMaterial.Classic) palette.solidSurface else palette.contentTint
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .clip(heroShape)
                .background(heroBg)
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
                        text = if (connected) "已连接到此设备" else "当前未连接",
                        style = MaterialTheme.typography.titleLarge,
                        color = palette.textPrimary,
                    )
                    Text(
                        text = node.lastSeen(peer),
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textSecondary,
                    )
                }
            }
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                if (connected && PairedWholeEndpoint.LIVE && phoneHasTavern) {
                    GlassPrimaryButton(
                        text = if (syncRequestBusy) "请求中…" else "发起同步",
                        enabled = !syncRequestBusy,
                        onClick = {
                            if (syncRequestBusy) return@GlassPrimaryButton
                            syncRequestBusy = true
                            syncRequestFeedback = ""
                            scope.launch {
                                val ok = withContext(Dispatchers.IO) { node.requestRemoteSync(peer) }
                                syncRequestFeedback = if (ok) "已请求电脑端开始同步" else "发送同步请求失败，请确认连接正常"
                                syncRequestBusy = false
                            }
                        },
                        modifier = Modifier.weight(1f),
                    )
                    GlassSecondaryButton(
                        text = "从电脑迁移",
                        onClick = onOpenComputerInit,
                    )
                } else {
                    GlassPrimaryButton(
                        text = "从电脑迁移",
                        onClick = onOpenComputerInit,
                        modifier = Modifier.weight(1f),
                    )
                }
            }
            if (connected && !phoneHasTavern) {
                Text(
                    text = "手机尚未初始化酒馆，请先「从电脑迁移」或在主页完成配置后再发起同步。",
                    style = MaterialTheme.typography.bodySmall,
                    color = palette.textSecondary,
                )
            }
            if (connected && syncRequestFeedback.isNotEmpty()) {
                Text(
                    text = syncRequestFeedback,
                    style = MaterialTheme.typography.bodySmall,
                    color = if (syncRequestFeedback.contains("失败")) palette.danger else palette.accent,
                )
            }
        }

        if (PairedWholeEndpoint.LIVE) {
            val permitted = node.hasWholeTavern(peer)
            ListGroup {
                ListRow(
                    title = "允许双向同步",
                    onClick = {
                        if (permitted) {
                            runShareIo(null) { node.revokeWholeTavern(peer); true }
                        } else {
                            runShareIo("请先连接设备并准备本机酒馆") { node.grantWholeTavernAfterConsent(peer) }
                        }
                    },
                    trailing = {
                        GlassSwitch(
                            checked = permitted,
                            enabled = !shareBusy,
                            onCheckedChange = { enable ->
                                if (!enable) {
                                    runShareIo(null) { node.revokeWholeTavern(peer); true }
                                } else {
                                    runShareIo("请先连接设备并准备本机酒馆") { node.grantWholeTavernAfterConsent(peer) }
                                }
                            },
                        )
                    },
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

        SetupDetails("高级共享与单文件接收") {
            ListGroup {
                ListRow(
                    title = "选择单个文件接收",
                    subtitle = when {
                        !connected -> "设备未连接"
                        !push.manifestAvailable -> "对方未共享目录"
                        push.scopeReady -> push.manifestState
                        else -> null
                    },
                    onClick = onReceive,
                    trailing = { TrailingChevron() },
                )
                RowDivider()
                ListRow(
                    title = "当前共享给此设备",
                    subtitle = if (node.hasShare(peer)) node.sharedName(peer) else "未共享",
                )
                RowDivider()
                ListRow(
                    title = "共享内置酒馆资料",
                    onClick = {
                        runShareIo("请先准备本机酒馆") { node.shareEmbeddedData(peer); true }
                    },
                )
                RowDivider()
                ListRow(
                    title = "作为电脑初始化来源",
                    onClick = {
                        runShareIo("请先准备本机酒馆") { node.shareEmbeddedSetup(peer); true }
                    },
                )
                RowDivider()
                ListRow(
                    title = if (node.hasShare(peer)) "更换共享文件夹" else "选择共享文件夹",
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
                        onClick = {
                            runShareIo("未能停止共享") { node.removeShare(peer); true }
                        },
                        danger = true,
                    )
                }
            }
        }

        val tasks = remember(push.localTasks, push.remoteTasks, peer) {
            (push.localTasks + push.remoteTasks)
                .filter { it.peerId == peer }
                .distinctBy { it.taskId.ifEmpty { it.path + it.updatedUtc } }
                .sortedByDescending { it.updatedUtc }
                .take(3)
        }
        if (tasks.isNotEmpty()) {
            SectionHeader("最近活动", "查看全部", onOpenActivity)
            ListGroup {
                tasks.forEachIndexed { index, task ->
                    if (index > 0) RowDivider()
                    val state = if (task.taskId == push.currentTaskId) "receiving" else task.state
                    ListRow(
                        title = task.path.substringAfterLast('/'),
                        onClick = { onOpenTask(task.taskId) },
                        trailing = { StateChip(taskStateLabel(state), taskStateTone(state)) },
                    )
                }
            }
        }

        ListGroup {
            ListRow(
                title = "移除此设备",
                danger = true,
                onClick = { confirmRemove = true },
            )
        }
    }

    if (showRename) {
        AlertDialog(
            onDismissRequest = { showRename = false },
            title = { Text("修改设备备注") },
            text = {
                androidx.compose.material3.OutlinedTextField(
                    value = aliasDraft,
                    onValueChange = { aliasDraft = it },
                    label = { Text("备注名（留空恢复默认）") },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
            },
            confirmButton = {
                androidx.compose.material3.Button(
                    onClick = {
                        node.setPeerAlias(peer, aliasDraft)
                        showRename = false
                    },
                    colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) { Text("保存") }
            },
            dismissButton = {
                TextButton(onClick = { showRename = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }

    if (confirmRemove) {
        AlertDialog(
            onDismissRequest = { confirmRemove = false },
            title = { Text("移除此设备？") },
            text = {
                Text("移除后，「${node.peerName(peer)}」将无法再访问或同步你的酒馆数据。")
            },
            confirmButton = {
                androidx.compose.material3.Button(
                    onClick = {
                        confirmRemove = false
                        node.revoke(peer)
                        onBack()
                    },
                    colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                        containerColor = palette.danger,
                        contentColor = androidx.compose.ui.graphics.Color.White,
                    ),
                ) { Text("移除") }
            },
            dismissButton = {
                TextButton(onClick = { confirmRemove = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}
