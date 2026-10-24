package stsync.android.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import stsync.android.NativeNode
import stsync.android.NativeInbox
import stsync.android.NativePush
import java.time.Instant

private data class ActivityEntry(
    val task: NativePush.TaskView,
    val origin: String,
    val updatedMillis: Long,
)

@Composable
fun ActivityPage(
    node: NativeNode,
    onOpenTask: (String) -> Unit,
    onRefresh: () -> Unit,
) {
    val push by node.push.stateFlow.collectAsState()
    val palette = LocalGlassPalette.current
    val entries = remember(push.localTasks, push.remoteTasks, push.currentPath, push.currentTaskId, node.status.value) {
        activityEntries(node, push)
    }
    val active = entries.filter { it.task.state == "receiving" }
    val needsAttention = entries.filter { it.task.state == "failed" || it.task.state == "interrupted" }
    val recent = entries.filter { it.task.state == "verified" || it.task.state == "complete" }
    val other = entries.filterNot { it in active || it in needsAttention || it in recent }

    GlassScaffold(
        title = "活动",
        actions = { GlassTextButton(text = "刷新", onClick = onRefresh) },
    ) {
        if (active.isEmpty() && needsAttention.isEmpty() && recent.isEmpty() && other.isEmpty()) {
            SectionHeader("任务")
            ListGroup {
                EmptyState("暂无任务记录。接收文件后，可在这里查看进度和结果。")
            }
            if (push.queryAvailable && push.attached) {
                GlassSecondaryButton(text = "查询电脑任务", onClick = onRefresh, modifier = Modifier.fillMaxWidth())
            }
        } else {
            if (active.isNotEmpty()) {
                SectionHeader("正在进行")
                ActivityGroup(active, push, onOpenTask)
            }
            if (needsAttention.isNotEmpty()) {
                SectionHeader("需要处理", "${needsAttention.size} 项")
                ActivityGroup(needsAttention, push, onOpenTask)
            }
            if (recent.isNotEmpty()) {
                SectionHeader("最近完成")
                ActivityGroup(recent, push, onOpenTask)
            }
            if (other.isNotEmpty()) {
                SectionHeader("最近记录")
                ActivityGroup(other, push, onOpenTask)
            }
            if (push.attached && push.queryAvailable) {
                SectionHeader("电脑任务")
                ListGroup {
                    ListRow(
                        title = "刷新电脑任务",
                        subtitle = push.taskQuery,
                        onClick = onRefresh,
                        trailing = { TrailingChevron() },
                    )
                }
            }
        }
        Spacer(Modifier.height(8.dp))
    }
}

@Composable
private fun ActivityGroup(
    entries: List<ActivityEntry>,
    push: NativePush.State,
    onOpenTask: (String) -> Unit,
) {
    val rows = entries.sortedByDescending { it.updatedMillis }
    ListGroup {
        rows.forEachIndexed { index, entry ->
            if (index > 0) RowDivider()
            val task = entry.task
            val progress = if (task.state == "receiving" && task.sizeBytes > 0) {
                (push.currentTransferred.toDouble() / task.sizeBytes.toDouble()).coerceIn(0.0, 1.0)
            } else null
            ListRow(
                title = task.path.substringAfterLast('/'),
                subtitle = buildString {
                    append(task.peerName.ifEmpty { "未知电脑" })
                    append(" · ")
                    append(entry.origin)
                    if (progress != null) {
                        append(" · ")
                        append(NativeInbox.formatBytes(push.currentTransferred))
                        append(" / ")
                        append(NativeInbox.formatBytes(task.sizeBytes))
                    }
                },
                onClick = { if (task.taskId.isNotEmpty()) onOpenTask(task.taskId) },
                trailing = {
                    StateChip(taskStateLabel(task.state), taskStateTone(task.state))
                },
            )
            if (progress != null) {
                Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 2.dp)) {
                    GlassProgressBar(progress.toFloat())
                }
            }
        }
    }
}

@Composable
fun TaskDetailPage(
    node: NativeNode,
    taskId: String,
    onBack: () -> Unit,
    onOpenDevice: (String) -> Unit,
) {
    val push by node.push.stateFlow.collectAsState()
    val status by node.status.collectAsState()
    val palette = LocalGlassPalette.current
    val entry = remember(push.localTasks, push.remoteTasks, push.currentTaskId, push.currentPath, taskId) {
        activityEntries(node, push).firstOrNull { it.task.taskId == taskId }
    }
    val current = push.currentPath.isNotEmpty() && push.currentTaskId == taskId
    val task = entry?.task
    val displayName = task?.path?.substringAfterLast('/') ?: push.currentPath.substringAfterLast('/').ifEmpty { "任务详情" }
    val isLocal = entry?.origin?.contains("手机接收") == true || entry?.origin?.contains("关联") == true
    val needsRetry = isLocal && (task?.state == "failed" || task?.state == "interrupted")

    GlassScaffold(title = displayName, onBack = onBack) {
        SectionHeader("任务状态")
        ListGroup {
            ListRow(
                title = "状态",
                subtitle = task?.let { taskStateLabel(if (current) "receiving" else it.state) } ?: "任务记录暂不可用",
                trailing = {
                    StateChip(
                        text = task?.let { taskStateLabel(if (current) "receiving" else it.state) } ?: "未知",
                        tone = task?.let { taskStateTone(if (current) "receiving" else it.state) } ?: StatusTone.Idle,
                    )
                },
            )
            if (task != null) {
                RowDivider()
                ListRow(title = "来源电脑", subtitle = task.peerName.ifEmpty { "未知电脑" })
                RowDivider()
                ListRow(title = "来源", subtitle = entry?.origin ?: "任务记录")
                RowDivider()
                ListRow(title = "文件", subtitle = task.path)
                RowDivider()
                ListRow(
                    title = "大小",
                    subtitle = NativeInbox.formatBytes(task.sizeBytes),
                )
            } else if (current) {
                RowDivider()
                ListRow(title = "来源电脑", subtitle = push.peerName)
                RowDivider()
                ListRow(title = "文件", subtitle = push.currentPath)
            }
        }

        if (current) {
            SectionHeader("接收进度")
            ListGroup {
                val fraction = if (push.currentTotal > 0) {
                    (push.currentTransferred.toDouble() / push.currentTotal.toDouble()).coerceIn(0.0, 1.0)
                } else 0.0
                Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 12.dp)) {
                    GlassProgressBar(fraction.toFloat())
                    Spacer(Modifier.height(8.dp))
                    Text(
                        NativeInbox.formatBytes(push.currentTransferred) + " / " +
                            NativeInbox.formatBytes(push.currentTotal),
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textSecondary,
                    )
                }
                RowDivider()
                GlassTextButton(
                    text = "取消接收",
                    danger = true,
                    onClick = { node.push.cancel() },
                    modifier = Modifier.fillMaxWidth(),
                )
            }
        } else if (task?.state == "verified") {
            SectionHeader("接收结果")
            ListGroup {
                EmptyState("文件已接收并校验。写入结果见下方。")
            }
            if (isLocal) CharacterDeploymentSection(taskId)
        } else if (task?.state == "failed" || task?.state == "interrupted") {
            SectionHeader("恢复")
            ListGroup {
                val message = push.lastError.ifEmpty {
                    if (task.state == "interrupted") "接收中断，已校验的文件仍保留在暂存区。"
                    else "接收失败，已校验的文件仍保留在暂存区。"
                }
                ListRow(title = "失败原因", subtitle = message, danger = true)
                if (needsRetry) {
                    RowDivider()
                    if (status.connectedPeer.isNotEmpty()) {
                        GlassPrimaryButton(
                            text = "重试接收",
                            onClick = { node.push.retryFailed() },
                            modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
                        )
                    } else {
                        ListRow(
                            title = "等待电脑重新连接",
                            subtitle = "连接恢复后，可从活动详情重试此文件。",
                        )
                        entry?.task?.peerId?.let { peerId ->
                            if (peerId.isNotEmpty()) {
                                GlassSecondaryButton(
                                    text = "查看设备",
                                    onClick = { onOpenDevice(peerId) },
                                    modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
                                )
                            }
                        }
                    }
                } else {
                    ListRow(title = "电脑端任务", subtitle = "请在电脑重新连接后检查并重新发起接收。")
                }
            }
        } else if (task != null) {
            SectionHeader("任务结果")
            ListGroup {
                EmptyState(taskStateLabel(task.state))
            }
        }
    }
}

private fun activityEntries(node: NativeNode, push: NativePush.State): List<ActivityEntry> {
    val sourceTasks = push.localTasks + push.remoteTasks
    val groups = sourceTasks.groupBy { task ->
        if (task.taskId.isNotEmpty()) task.taskId + "|" + task.peerId + "|" + task.path
        else (if (task.remote) "remote" else "local") + "|" + task.peerId + "|" + task.path
    }.toMutableMap()

    if (push.currentPath.isNotEmpty() && push.currentTaskId.isNotEmpty() &&
        sourceTasks.none { it.taskId == push.currentTaskId && it.path == push.currentPath }
    ) {
        val peer = node.status.value.connectedPeer
        groups[push.currentTaskId + "|" + peer + "|" + push.currentPath] = listOf(
            NativePush.TaskView(
                taskId = push.currentTaskId,
                peerName = push.peerName.ifEmpty { "电脑" },
                path = push.currentPath,
                state = "receiving",
                sizeBytes = push.currentTotal,
                transferredBytes = push.currentTransferred,
                updatedUtc = "",
                remote = false,
                peerId = peer,
            ),
        )
    }

    return groups.values.map { related ->
        val local = related.firstOrNull { !it.remote }
        val remote = related.firstOrNull { it.remote }
        val base = local ?: requireNotNull(remote)
        val active = base.taskId == push.currentTaskId && push.currentPath == base.path
        val state = when {
            active -> "receiving"
            local?.state == "verified" -> "verified"
            local?.state == "failed" || local?.state == "interrupted" -> local.state
            else -> remote?.state ?: base.state
        }
        val origin = when {
            local != null && remote != null -> "手机接收与电脑传输记录已关联"
            local != null -> "手机接收"
            else -> "电脑任务"
        }
        val merged = base.copy(
            state = state,
            peerId = local?.peerId?.takeIf { it.isNotEmpty() } ?: remote?.peerId.orEmpty(),
        )
        ActivityEntry(
            task = merged,
            origin = origin,
            updatedMillis = maxOf(parseTaskTime(local?.updatedUtc), parseTaskTime(remote?.updatedUtc)),
        )
    }
}

private fun parseTaskTime(value: String?): Long = value?.let { text ->
    text.toLongOrNull()?.div(1_000_000L) ?: runCatching { Instant.parse(text).toEpochMilli() }.getOrDefault(0L)
} ?: 0L
