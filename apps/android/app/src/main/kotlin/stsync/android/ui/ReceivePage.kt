package stsync.android.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CheckboxDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import stsync.android.NativeInbox
import stsync.android.NativeNode

// Receive screen: remote scope as list rows, selection, progress, results and
// task records. Technical identities stay out of this page.
@Composable
fun ReceivePage(node: NativeNode, onBack: () -> Unit) {
    val status by node.status.collectAsState()
    val received by node.push.stateFlow.collectAsState()
    val palette = LocalGlassPalette.current
    val connected = status.connectedPeer.isNotEmpty()
    var selected by remember { mutableStateOf(setOf<String>()) }

    val notVerified = received.entries.filter { it.state != "verified" }
    val entryPaths = received.entries.map { it.path }.toSet()
    LaunchedEffect(entryPaths) { selected = selected.intersect(entryPaths) }

    GlassScaffold(title = "接收电脑文件", onBack = onBack) {
        if (!connected) {
            ListGroup {
                EmptyState("电脑连接已断开，请返回设备页允许电脑连接。")
            }
            GlassPrimaryButton(text = "返回设备连接", onClick = onBack)
            return@GlassScaffold
        }

        SectionHeader(
            title = "电脑共享范围",
            actionText = if (received.manifestAvailable) "查看清单" else null,
            onAction = { node.push.refresh() },
        )
        ListGroup {
            ListRow(
                title = "共享清单",
                subtitle = if (received.manifestAvailable) {
                    received.manifestState
                } else {
                    "电脑尚未配置共享目录，或对方版本暂不支持从电脑接收文件。"
                },
                trailing = {
                    StateChip(
                        text = if (received.scopeReady) "已就绪" else if (received.manifestAvailable) "获取中" else "不可用",
                        tone = if (received.scopeReady) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
        }

        if (received.entries.isNotEmpty()) {
            SectionHeader("电脑共享内容")
            ListGroup {
                received.entries.forEachIndexed { index, entry ->
                    if (index > 0) RowDivider()
                    ListRow(
                        title = entry.path,
                        subtitle = NativeInbox.formatBytes(entry.sizeBytes),
                        leading = {
                            Checkbox(
                                checked = entry.path in selected && entry.state != "verified",
                                onCheckedChange = null,
                                enabled = entry.state != "verified",
                                colors = CheckboxDefaults.colors(
                                    checkedColor = palette.accent,
                                    uncheckedColor = palette.textSecondary,
                                    checkmarkColor = palette.onAccent,
                                ),
                            )
                        },
                        onClick = if (entry.state == "verified") {
                            null
                        } else {
                            {
                                selected = if (entry.path in selected) {
                                    selected - entry.path
                                } else {
                                    selected + entry.path
                                }
                            }
                        },
                        trailing = {
                            StateChip(taskStateLabel(entry.state), taskStateTone(entry.state))
                        },
                    )
                }
            }
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                GlassPrimaryButton(
                    text = "接收选中文件",
                    enabled = selected.any { path -> notVerified.any { it.path == path } },
                    onClick = {
                        node.push.receive(selected.toList())
                        selected = emptySet()
                    },
                )
                GlassSecondaryButton(
                    text = "全部接收",
                    onClick = {
                        node.push.receive(notVerified.map { it.path })
                        selected = emptySet()
                    },
                )
            }
        }

        SectionHeader("接收进度")
        ListGroup {
            if (received.currentPath.isNotEmpty()) {
                ListRow(
                    title = "正在接收：" + received.currentPath,
                    subtitle = NativeInbox.formatBytes(received.currentTransferred) + " / " +
                        NativeInbox.formatBytes(received.currentTotal),
                )
                val fraction = if (received.currentTotal > 0) {
                    received.currentTransferred.toFloat() / received.currentTotal
                } else {
                    0f
                }
                Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 4.dp)) {
                    GlassProgressBar(progress = fraction)
                }
            } else {
                EmptyState("尚未开始接收。")
            }
            if (received.message.isNotEmpty()) {
                RowDivider()
                ListRow(
                    title = received.message,
                    danger = received.lastError.isNotEmpty(),
                )
            }
            if (received.receiving || received.paused) {
                RowDivider()
                Row(
                    modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    if (received.receiving && !received.paused) {
                        GlassSecondaryButton(text = "取消本次接收", onClick = { node.push.cancel() })
                    }
                    if (received.paused) {
                        GlassPrimaryButton(text = "继续接收", onClick = { node.push.resume() })
                        GlassSecondaryButton(text = "重试", onClick = { node.push.retryFailed() })
                    }
                }
            }
        }

        SectionHeader("接收结果")
        ListGroup {
            ListRow(
                title = "已暂存 " + received.stagedCount + " 项",
                subtitle = NativeInbox.formatBytes(received.stagedBytes) + " · 未部署",
            )
            if (received.results.isEmpty()) {
                RowDivider()
                EmptyState("尚未接收内容。")
            } else {
                received.results.forEach { row ->
                    RowDivider()
                    ListRow(
                        title = row.path,
                        subtitle = NativeInbox.formatBytes(row.sizeBytes),
                        trailing = { StateChip(taskStateLabel(row.state), taskStateTone(row.state)) },
                    )
                }
            }
        }

        SectionHeader(
            title = "任务",
            actionText = if (received.queryAvailable) "刷新任务" else null,
            onAction = { node.push.queryRemoteTasks() },
        )
        ListGroup {
            ListRow(
                title = "本机接收任务",
                subtitle = if (received.localTasks.isEmpty()) "暂无任务记录" else
                    received.localTasks.size.toString() + " 项",
            )
            received.localTasks.take(5).forEach { task ->
                RowDivider()
                ListRow(
                    title = "任务：" + task.path + " · " + taskStateLabel(task.state),
                    subtitle = task.peerName + " · " + NativeInbox.formatBytes(task.sizeBytes),
                    trailing = { StateChip(taskStateLabel(task.state), taskStateTone(task.state)) },
                )
            }
            RowDivider()
            ListRow(
                title = "电脑任务",
                subtitle = received.taskQuery,
            )
            received.remoteTasks.take(5).forEach { task ->
                RowDivider()
                ListRow(
                    title = "任务：" + task.path + " · " + taskStateLabel(task.state),
                    subtitle = NativeInbox.formatBytes(task.sizeBytes) + " · " +
                        NativeInbox.formatBytes(task.transferredBytes) + " 已服务",
                    trailing = { StateChip(taskStateLabel(task.state), taskStateTone(task.state)) },
                )
            }
        }
        Spacer(Modifier.height(8.dp))
    }
}
