package stsync.android.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.width
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import stsync.android.NativeNode

// Home: phone state, allowed computers, shared scope, receiving and tasks.
// Technical details stay in development diagnostics.
@Composable
fun DevicePage(
    node: NativeNode,
    onReceive: () -> Unit,
    onSettings: () -> Unit,
    onOpenDetail: (String) -> Unit,
    onDiagnostics: () -> Unit,
) {
    val status by node.status.collectAsState()
    val push by node.push.stateFlow.collectAsState()
    val palette = LocalGlassPalette.current
    val connected = status.connectedPeer.isNotEmpty()
    val confirming = status.pendingPeer.isNotEmpty()

    val (pillText, pillTone) = when {
        confirming -> "等待确认" to StatusTone.Waiting
        status.port == 0 -> "已暂停" to StatusTone.Idle
        connected -> "已连接" to StatusTone.Connected
        else -> "等待电脑" to StatusTone.Waiting
    }
    val hint = when {
        confirming -> "确认这台电脑后，手机才会接受它的请求。"
        status.port == 0 -> "点击“允许电脑连接”后，等待电脑选择这部手机。"
        connected -> "电脑已获准连接，下次会自动识别。"
        else -> status.detail
    }

    GlassScaffold(
        title = "设备",
        actions = { SettingsAction(onClick = onSettings) },
    ) {
        if (confirming) {
            SectionHeader("这台手机")
            GlassSurface(tier = GlassTier.Floating, modifier = Modifier.fillMaxWidth()) {
                Column(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    Text(
                        text = status.pendingName + " 请求连接这部手机",
                        style = MaterialTheme.typography.titleMedium,
                        color = palette.textPrimary,
                        textAlign = TextAlign.Center,
                    )
                    Spacer(Modifier.height(6.dp))
                    Text(
                        text = "请核对电脑上的确认码，两端一致才允许。",
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textSecondary,
                        textAlign = TextAlign.Center,
                    )
                    Spacer(Modifier.height(16.dp))
                    if (status.confirmationCode.isNotEmpty()) {
                        CodeGrid(status.confirmationCode)
                        Spacer(Modifier.height(16.dp))
                        GlassPrimaryButton(
                            text = "允许此电脑连接",
                            onClick = { node.confirm(true, status.pendingPeer, status.confirmationCode) },
                        )
                    } else {
                        Text(
                            text = "对方版本需要手动核对身份。请更新电脑应用，或打开开发诊断完成验证。",
                            style = MaterialTheme.typography.bodySmall,
                            color = palette.textSecondary,
                            textAlign = TextAlign.Center,
                        )
                        Spacer(Modifier.height(12.dp))
                    }
                    Spacer(Modifier.height(4.dp))
                    GlassTextButton(
                        text = "拒绝连接",
                        danger = true,
                        onClick = { node.confirm(false, status.pendingPeer, status.confirmationCode) },
                    )
                }
            }
            return@GlassScaffold
        }

        SectionHeader("这台手机")
        GlassSurface(tier = GlassTier.Content, modifier = Modifier.fillMaxWidth()) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                StatusPill(pillText, pillTone)
                Spacer(Modifier.width(10.dp))
                Text(
                    text = hint,
                    style = MaterialTheme.typography.bodySmall,
                    color = palette.textSecondary,
                    modifier = Modifier.weight(1f),
                )
            }
            Spacer(Modifier.height(12.dp))
            if (status.port == 0) {
                if (status.preparing) {
                    GlassPrimaryButton(text = "正在准备连接…", onClick = {}, enabled = false)
                } else {
                    GlassPrimaryButton(text = "允许电脑连接", onClick = { node.start() })
                }
            } else {
                GlassPrimaryButton(text = "暂停连接", onClick = { node.close() })
            }
        }

        if (push.receiving || push.currentPath.isNotEmpty() || push.paused) {
            SectionHeader("接收进度")
            GlassSurface(tier = GlassTier.Content, modifier = Modifier.fillMaxWidth()) {
                if (push.currentPath.isNotEmpty()) {
                    Text(
                        text = "正在接收：" + push.currentPath,
                        style = MaterialTheme.typography.bodyMedium,
                        color = palette.textPrimary,
                    )
                    Spacer(Modifier.height(8.dp))
                    val fraction = if (push.currentTotal > 0) {
                        push.currentTransferred.toFloat() / push.currentTotal
                    } else {
                        0f
                    }
                    GlassProgressBar(progress = fraction)
                    Spacer(Modifier.height(6.dp))
                    Text(
                        text = stsync.android.NativeInbox.formatBytes(push.currentTransferred) + " / " +
                            stsync.android.NativeInbox.formatBytes(push.currentTotal),
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textSecondary,
                    )
                } else {
                    Text(
                        text = push.message.ifEmpty { "接收已暂停。" },
                        style = MaterialTheme.typography.bodyMedium,
                        color = if (push.lastError.isEmpty()) palette.textPrimary else palette.danger,
                    )
                }
                if (push.message.isNotEmpty() && push.currentPath.isNotEmpty()) {
                    Spacer(Modifier.height(6.dp))
                    Text(
                        text = push.message,
                        style = MaterialTheme.typography.bodySmall,
                        color = if (push.lastError.isEmpty()) palette.textSecondary else palette.danger,
                    )
                }
                Spacer(Modifier.height(10.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    if (push.receiving && !push.paused) {
                        GlassSecondaryButton(text = "暂停接收", onClick = { node.push.pause() })
                    }
                    if (push.paused) {
                        GlassPrimaryButton(text = "继续接收", onClick = { node.push.resume() })
                        GlassSecondaryButton(text = "重试", onClick = { node.push.retryFailed() })
                    }
                }
            }
        }

        SectionHeader("已允许的电脑")
        ListGroup {
            if (status.peers.isEmpty()) {
                EmptyState("尚未配对电脑。在电脑上选择这部手机即可开始配对。")
            } else {
                status.peers.forEachIndexed { index, peer ->
                    if (index > 0) RowDivider()
                    val peerConnected = status.connectedPeer == peer
                    ListRow(
                        title = node.peerName(peer),
                        subtitle = (if (peerConnected) "已连接" else "可重新连接") +
                            " · " + node.lastSeen(peer),
                        onClick = { onOpenDetail(peer) },
                        leading = {
                            StatusDot(if (peerConnected) StatusTone.Connected else StatusTone.Idle)
                        },
                        trailing = { TrailingChevron() },
                    )
                }
            }
        }

        SectionHeader("共享内容")
        ListGroup {
            if (status.peers.isEmpty()) {
                EmptyState("连接确认后可设置共享文件夹。")
            } else {
                status.peers.forEachIndexed { index, peer ->
                    if (index > 0) RowDivider()
                    ListRow(
                        title = node.peerName(peer),
                        subtitle = "共享文件夹：" + node.sharedName(peer),
                        onClick = { onOpenDetail(peer) },
                        trailing = {
                            StateChip(
                                text = if (node.hasShare(peer)) "已授权" else "未授权",
                                tone = if (node.hasShare(peer)) StatusTone.Connected else StatusTone.Idle,
                            )
                        },
                    )
                }
            }
        }

        SectionHeader("接收")
        ListGroup {
            val receiveHint = when {
                !connected -> "连接电脑后可接收文件"
                !push.manifestAvailable -> "电脑尚未配置共享目录，或对方版本暂不支持"
                else -> push.manifestState
            }
            ListRow(
                title = "接收电脑文件",
                subtitle = receiveHint,
                onClick = onReceive,
                trailing = { TrailingChevron() },
            )
            if (push.stagedCount > 0) {
                RowDivider()
                ListRow(
                    title = "已校验暂存 · 未部署",
                    subtitle = "已暂存 " + push.stagedCount + " 项，共 " +
                        stsync.android.NativeInbox.formatBytes(push.stagedBytes),
                    onClick = onReceive,
                    trailing = { TrailingChevron() },
                )
            }
        }

        SectionHeader(
            title = "任务",
            actionText = if (push.queryAvailable) "刷新任务" else null,
            onAction = { node.push.queryRemoteTasks() },
        )
        ListGroup {
            val local = push.localTasks.take(3)
            val remote = push.remoteTasks.take(3)
            if (local.isEmpty() && remote.isEmpty()) {
                EmptyState(
                    text = "暂无任务记录。接收电脑文件后在这里查看。",
                    actionText = if (connected) "去接收" else null,
                    onAction = onReceive,
                )
            } else {
                local.forEachIndexed { index, task ->
                    if (index > 0) RowDivider()
                    ListRow(
                        title = "任务：" + task.path + " · " + taskStateLabel(task.state),
                        subtitle = task.peerName + " · " +
                            stsync.android.NativeInbox.formatBytes(task.sizeBytes),
                        trailing = {
                            StateChip(taskStateLabel(task.state), taskStateTone(task.state))
                        },
                    )
                }
                if (local.isNotEmpty()) RowDivider()
                ListRow(
                    title = "电脑任务",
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
                remote.forEach { task ->
                    RowDivider()
                    ListRow(
                        title = "任务：" + task.path + " · " + taskStateLabel(task.state),
                        subtitle = stsync.android.NativeInbox.formatBytes(task.sizeBytes) + " · " +
                            stsync.android.NativeInbox.formatBytes(task.transferredBytes) + " 已服务",
                        trailing = {
                            StateChip(taskStateLabel(task.state), taskStateTone(task.state))
                        },
                    )
                }
            }
        }

        SectionHeader("更多")
        ListGroup {
            ListRow(
                title = "开发诊断",
                subtitle = "完整指纹、端口、能力、原始错误与样本核对。",
                onClick = onDiagnostics,
                trailing = { TrailingChevron() },
            )
        }
        Spacer(Modifier.height(8.dp))
    }
}
