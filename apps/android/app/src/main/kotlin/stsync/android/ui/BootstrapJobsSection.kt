package stsync.android.ui

import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import stsync.android.InstanceBootstrapStore
import stsync.android.NativeInbox
import stsync.android.NativeNode
import stsync.android.UserErrors
import java.util.UUID

/** Observation-only by default; an optional product callback selects an ID, never grants permission.
 * The preserving Store entry uses an independent read-only connection, not its helper.
 */
@Composable
fun BootstrapJobsSection(node: NativeNode, onSelectRecovery: ((String) -> Unit)? = null, recoveryEnabled: Boolean = false) {
    val context = LocalContext.current.applicationContext
    val live by node.bootstrap.stateFlow.collectAsState()
    var jobs by remember { mutableStateOf(emptyList<InstanceBootstrapStore.Summary>()) }
    var refresh by remember { mutableIntStateOf(0) }
    var observation by remember { mutableStateOf(BootstrapReadObservation()) }
    val currentKey = remember(live.jobId, live.phase, refresh) {
        BootstrapReadKey(live.jobId, live.phase, UUID.randomUUID().toString())
    }
    val latestKey by rememberUpdatedState(currentKey)
    val readStatus = observation.status(currentKey)
    val loading = readStatus == BootstrapReadStatus.CHECKING
    val readFailed = readStatus == BootstrapReadStatus.FAILED
    // Invalidation is derived in composition, before LaunchedEffect starts.
    // Progress counters do not change this key; phase changes and refresh do.
    LaunchedEffect(currentKey) {
        val readingKey = currentKey
        try {
            val loaded = withContext(Dispatchers.IO) {
                InstanceBootstrapStore(context).use { it.readRecentJobsPreserving(16) }
            }
            if (readingKey == latestKey) {
                jobs = loaded
                observation = observation.complete(readingKey, latestKey, failed = false)
            }
        } catch (error: CancellationException) {
            throw error
        } catch (error: Exception) {
            if (readingKey == latestKey) {
                val issue = when ((error as? InstanceBootstrapStore.SummaryReadException)?.reason) {
                    InstanceBootstrapStore.SummaryReadFailure.MISSING -> BootstrapReadIssue.MISSING
                    InstanceBootstrapStore.SummaryReadFailure.LEGACY -> BootstrapReadIssue.LEGACY
                    else -> BootstrapReadIssue.UNREADABLE
                }
                jobs = emptyList() // A failed current read cannot reuse a previous summary.
                observation = observation.complete(readingKey, latestKey, failed = true, issue = issue)
            }
        }
    }
    SectionHeader("迁移记录")
    if (readFailed) {
        val presentation = bootstrapReadFailurePresentation(observation.issue)
        ListGroup {
            ListRow(title = presentation.title, subtitle = UserErrors.message(presentation.detail), danger = observation.issue != BootstrapReadIssue.MISSING)
            RowDivider()
            ListRow(title = "下一步", subtitle = presentation.nextStep)
        }
    } else if (jobs.isEmpty() && live.jobId.isEmpty()) {
        ListGroup { ListRow(title = if (loading) "正在加载记录" else "暂无迁移记录") }
    }
    jobs.forEach { job ->
        val active = live.jobId == job.jobId
        val presentation = bootstrapObservedJobPresentation(job.state, live.phase.takeIf { active }, readStatus)
        ListGroup {
            ListRow(title = presentation.title, subtitle = "${node.peerName(job.peerId)} · ${job.sourceRelative.ifEmpty { "授权实例根目录" }}", danger = presentation.title == "初始化未完成")
            RowDivider()
            ListRow(title = "作业范围", subtitle = "${job.totalFiles} 项 · ${NativeInbox.formatBytes(job.totalBytes)} · 作业 ${job.jobId.take(8)}")
            RowDivider()
            ListRow(title = "内容类别", subtitle = bootstrapCategoriesText(job.categories))
            RowDivider()
            val errorPhase = (if (active) live.phase else job.state) in setOf("failed", "interrupted", "cancelled",
                "persistence_failed", "completion_unknown", "permission_unknown", "completion_pending")
            ListRow(title = "当前情况", subtitle = if (!loading && errorPhase)
                UserErrors.message(if (active) live.detail.ifBlank { live.phase } else presentation.detail)
                else presentation.detail)
            if (!loading && active && live.phase in setOf("preparing", "indexing", "receiving", "verifying")) {
                RowDivider()
                ListRow(title = "已校验 ${live.verifiedFiles} 项", subtitle = NativeInbox.formatBytes(live.verifiedBytes))
            }
            RowDivider()
            ListRow(title = "下一步", subtitle = if (onSelectRecovery != null && job.state in setOf("completion_pending", "ready_for_import")) "选择下方候选，确认原作业来源和范围；核对通过后，在当前作业准备手机运行副本。" else presentation.nextStep)
        }
        if (onSelectRecovery != null && job.state in setOf("completion_pending", "ready_for_import")) {
            GlassSecondaryButton("核对并继续导入", onClick = { onSelectRecovery(job.jobId) },
                enabled = recoveryEnabled && !loading && !readFailed, modifier = Modifier.fillMaxWidth())
        }
    }
    if (!readFailed && live.jobId.isNotEmpty() && jobs.none { it.jobId == live.jobId }) {
        val presentation = bootstrapObservedJobPresentation(null, live.phase, readStatus)
        ListGroup {
            val errorPhase = live.phase in setOf("failed", "interrupted", "cancelled", "persistence_failed",
                "completion_unknown", "permission_unknown", "completion_pending")
            ListRow(title = presentation.title, subtitle = if (!loading && errorPhase)
                UserErrors.message(live.detail.ifBlank { live.phase }) else presentation.detail,
                danger = presentation.title == "初始化未完成")
            RowDivider()
            ListRow(title = "下一步", subtitle = presentation.nextStep)
        }
    }
    GlassSecondaryButton(text = if (loading) "正在读取" else "刷新记录", enabled = !loading,
        onClick = { refresh++ }, modifier = Modifier.fillMaxWidth())
    ListGroup { ListRow(title = "仅保留最近 16 条记录", subtitle = "继续导入前会再次核对文件完整性。") }
}
