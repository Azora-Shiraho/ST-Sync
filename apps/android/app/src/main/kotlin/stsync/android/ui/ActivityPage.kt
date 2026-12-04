package stsync.android.ui

import androidx.compose.foundation.layout.Column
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
import stsync.android.NativeInbox
import stsync.android.NativeNode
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
    onBack: (() -> Unit)? = null,
) {
    val push by node.push.stateFlow.collectAsState()
    val status by node.status.collectAsState()
    val entries = remember(push, status.connectedPeer) {
        activityEntries(status.connectedPeer, push)
    }
    val active = entries.filter { it.task.state == "receiving" }
    val needsAttention = entries.filter { it.task.state == "failed" || it.task.state == "interrupted" }
    val recent = entries.filter { it.task.state == "verified" || it.task.state == "complete" }
    val other = entries.filterNot { it in active || it in needsAttention || it in recent }

    GlassScaffold(
        title = "传输记录",
        onBack = onBack,
        actions = { GlassTextButton(text = "刷新", onClick = onRefresh) },
    ) {
        if (entries.isEmpty()) {
            ListGroup {
                EmptyState("暂无传输记录。")
            }
        } else {
            if (active.isNotEmpty()) {
                SectionHeader("进行中")
                ActivityGroup(active, push, onOpenTask)
            }
            if (needsAttention.isNotEmpty()) {
                SectionHeader("需要处理")
                ActivityGroup(needsAttention, push, onOpenTask)
            }
            if (recent.isNotEmpty()) {
                SectionHeader("已完成")
                ActivityGroup(recent, push, onOpenTask)
            }
            if (other.isNotEmpty()) {
                SectionHeader("其他")
                ActivityGroup(other, push, onOpenTask)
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
                    append("  ")
                    append(entry.origin)
                    if (progress != null) {
                        append("  ")
                        append(NativeInbox.formatBytes(push.currentTransferred))
                        append(" / ")
                        append(NativeInbox.formatBytes(task.sizeBytes))
                    }
                },
                onClick = { if (task.taskId.isNotEmpty()) onOpenTask(task.taskId) },
                trailing = { StateChip(taskStateLabel(task.state), taskStateTone(task.state)) },
            )
            if (progress != null) {
                Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 4.dp)) {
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
    val entry = remember(push, status.connectedPeer, taskId) {
        activityEntries(status.connectedPeer, push).firstOrNull { it.task.taskId == taskId }
    }
    val current = push.currentPath.isNotEmpty() && push.currentTaskId == taskId
    val task = entry?.task
    val displayName = task?.path?.substringAfterLast('/') ?: push.currentPath.substringAfterLast('/').ifEmpty { "任务详情" }
    val isLocal = entry?.origin?.contains("手机") == true
    val needsRetry = isLocal && (task?.state == "failed" || task?.state == "interrupted")

    GlassScaffold(title = displayName, onBack = onBack) {
        ListGroup {
            ListRow(
                title = "状态",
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
                ListRow(title = "文件路径", subtitle = task.path)
                RowDivider()
                ListRow(title = "大小", subtitle = NativeInbox.formatBytes(task.sizeBytes))
            } else if (current) {
                RowDivider()
                ListRow(title = "来源电脑", subtitle = push.peerName)
                RowDivider()
                ListRow(title = "文件路径", subtitle = push.currentPath)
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
                    Spacer(Modifier.height(6.dp))
                    Text(
                        NativeInbox.formatBytes(push.currentTransferred) + " / " +
                            NativeInbox.formatBytes(push.currentTotal),
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textSecondary,
                    )
                }
                RowDivider()
                ListRow(
                    title = "取消接收",
                    danger = true,
                    onClick = { node.push.cancel() },
                )
            }
        } else if (task?.state == "verified" && isLocal) {
            CharacterDeploymentSection(taskId)
        } else if (task?.state == "failed" || task?.state == "interrupted") {
            SectionHeader("恢复")
            ListGroup {
                ListRow(
                    title = push.lastError.ifEmpty { if (task.state == "interrupted") "接收中断" else "接收失败" },
                    danger = true,
                )
                if (needsRetry && status.connectedPeer.isNotEmpty()) {
                    RowDivider()
                    ListRow(
                        title = "重试接收",
                        onClick = { node.push.retryFailed() },
                        trailing = { TrailingChevron() },
                    )
                } else if (needsRetry) {
                    entry?.task?.peerId?.takeIf { it.isNotEmpty() }?.let { peerId ->
                        RowDivider()
                        ListRow(
                            title = "前往设备详情",
                            onClick = { onOpenDevice(peerId) },
                            trailing = { TrailingChevron() },
                        )
                    }
                }
            }
        }
    }
}

private fun activityEntries(connectedPeer: String, push: NativePush.State): List<ActivityEntry> {
    val sourceTasks = push.localTasks + push.remoteTasks
    val groups = sourceTasks.groupBy { task ->
        if (task.taskId.isNotEmpty()) task.taskId + "|" + task.peerId + "|" + task.path
        else (if (task.remote) "remote" else "local") + "|" + task.peerId + "|" + task.path
    }.toMutableMap()

    if (push.currentPath.isNotEmpty() && push.currentTaskId.isNotEmpty() &&
        sourceTasks.none { it.taskId == push.currentTaskId && it.path == push.currentPath }
    ) {
        val peer = connectedPeer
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
            local != null && remote != null -> "手机与电脑"
            local != null -> "手机"
            else -> "电脑"
        }
        val merged = base.copy(
            state = state,
            peerName = base.peerName.ifEmpty { remote?.peerName.orEmpty() },
            sizeBytes = if (base.sizeBytes > 0) base.sizeBytes else remote?.sizeBytes ?: 0L,
            updatedUtc = listOfNotNull(local?.updatedUtc, remote?.updatedUtc).maxByOrNull { parseUtc(it) }.orEmpty(),
        )
        ActivityEntry(merged, origin, parseUtc(merged.updatedUtc))
    }
}

private fun parseUtc(value: String): Long =
    runCatching { if (value.isBlank()) 0L else Instant.parse(value).toEpochMilli() }.getOrDefault(0L)
