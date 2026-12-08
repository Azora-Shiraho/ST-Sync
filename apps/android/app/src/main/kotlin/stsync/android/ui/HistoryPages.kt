package stsync.android.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.ui.graphics.Color
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import stsync.android.AndroidSetupManager
import stsync.android.AppLogStore
import stsync.android.AppPreferences
import stsync.android.InstanceBootstrapStore
import stsync.android.NativeInbox
import stsync.android.NativeNode
import stsync.android.RuntimeStore
import stsync.android.RuntimeTask
import stsync.android.SetupTask
import stsync.android.TaskLogSnapshot

private fun setupTaskTitle(task: SetupTask): String = when (task.operation) {
    "update" -> "酒馆更新"
    "restore" -> "恢复版本"
    "recover_pending" -> "恢复未完成切换"
    else -> when (task.source) {
        "github" -> "在线安装"
        "computer", "computer_bootstrap" -> "电脑初始化"
        "folder" -> "目录导入"
        else -> "酒馆安装"
    }
}

private fun runtimeTaskTitle(task: RuntimeTask): String = when (task.operation) {
    "tavern.prepare" -> "准备随包组件"
    "tavern.start" -> "启动酒馆"
    "tavern.stop" -> "停止酒馆"
    "tavern.install" -> "初始化酒馆"
    "material.write" -> "写入酒馆资料"
    "material.recover" -> "核对资料写入"
    "tavern.reload" -> "重新加载酒馆"
    else -> "酒馆运行"
}

private fun formatRecordTime(raw: String): String =
    raw.take(19).replace('T', ' ').ifBlank { "未知时间" }

private object HistoryMemoryCache {
    @Volatile var installTasks: List<SetupTask> = emptyList()
    @Volatile var bootstrapJobs: List<InstanceBootstrapStore.Summary> = emptyList()
    @Volatile var installEpochLoaded: Int = -1
    @Volatile var runtimeTasks: List<RuntimeTask> = emptyList()
    @Volatile var runtimeEpochLoaded: Int = -1
}

@Composable
fun InstallHistoryPage(
    node: NativeNode,
    refreshEpoch: Int,
    onBack: () -> Unit,
    onOpenDetail: (String) -> Unit,
    onOpenBootstrapDetail: (String) -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val palette = LocalGlassPalette.current
    val manager = remember(context) { AndroidSetupManager(context.applicationContext) }
    var tasks by remember { mutableStateOf(HistoryMemoryCache.installTasks) }
    var bootstrapJobs by remember { mutableStateOf(HistoryMemoryCache.bootstrapJobs) }
    var refreshing by remember { mutableStateOf(false) }
    var dataRevision by remember { mutableIntStateOf(0) }
    var showClearConfirm by remember { mutableStateOf(false) }
    var notice by remember { mutableStateOf("") }

    fun triggerRefresh(epochToMark: Int? = null) {
        if (refreshing) return
        refreshing = true
        scope.launch {
            val loadedTasks = runCatching { withContext(Dispatchers.IO) { manager.store.tasks() } }
                .getOrDefault(tasks)
            val loadedJobs = runCatching {
                withContext(Dispatchers.IO) {
                    InstanceBootstrapStore(context.applicationContext).use { it.readRecentJobsPreserving(20) }
                }
            }.getOrDefault(bootstrapJobs)
            val changed = loadedTasks != tasks || loadedJobs != bootstrapJobs
            HistoryMemoryCache.installTasks = loadedTasks
            HistoryMemoryCache.bootstrapJobs = loadedJobs
            if (epochToMark != null) {
                HistoryMemoryCache.installEpochLoaded = epochToMark
            }
            tasks = loadedTasks
            bootstrapJobs = loadedJobs
            if (changed) {
                dataRevision++
            }
            refreshing = false
        }
    }

    LaunchedEffect(refreshEpoch, HistoryMemoryCache.installEpochLoaded) {
        if (HistoryMemoryCache.installEpochLoaded != refreshEpoch) {
            triggerRefresh(refreshEpoch)
        }
    }

    GlassScaffold(
        title = "安装记录",
        onBack = onBack,
        actions = {
            GlassTextButton(
                text = if (refreshing) "刷新中" else "刷新",
                enabled = !refreshing,
                onClick = { triggerRefresh() },
            )
        },
    ) {
        if (refreshing) {
            LinearProgressIndicator(
                color = palette.accent,
                trackColor = palette.hairline,
                modifier = Modifier.fillMaxWidth().height(2.dp),
            )
        }

        AnimatedContent(
            targetState = dataRevision,
            transitionSpec = {
                (fadeIn(tween(220)) + slideInVertically(tween(220)) { it / 24 })
                    .togetherWith(fadeOut(tween(120)))
            },
            label = "install-history-update",
        ) { _ ->
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                val recent = tasks.take(30)
                if (recent.isEmpty() && bootstrapJobs.isEmpty()) {
                    ListGroup {
                        EmptyState(if (refreshing) "正在加载安装记录…" else "暂无安装记录。")
                    }
                } else {
                    if (recent.isNotEmpty()) {
                        SectionHeader("安装与初始化")
                        ListGroup {
                            recent.forEachIndexed { index, task ->
                                if (index > 0) RowDivider()
                                ListRow(
                                    title = setupTaskTitle(task),
                                    subtitle = formatRecordTime(task.updatedAt),
                                    onClick = { onOpenDetail(task.id) },
                                    trailing = {
                                        Row(
                                            verticalAlignment = Alignment.CenterVertically,
                                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                                        ) {
                                            RecordStatusTag(taskStateLabel(task.state), taskStateTone(task.state))
                                            TrailingChevron()
                                        }
                                    },
                                )
                            }
                        }
                    }

                    if (bootstrapJobs.isNotEmpty()) {
                        SectionHeader("电脑接收记录")
                        ListGroup {
                            bootstrapJobs.forEachIndexed { index, job ->
                                if (index > 0) RowDivider()
                                val label = when (job.state) {
                                    "ready_for_import" -> "已接收"
                                    "failed" -> "失败"
                                    "cancelled" -> "已取消"
                                    "interrupted" -> "已中断"
                                    else -> "进行中"
                                }
                                val tone = when (job.state) {
                                    "ready_for_import" -> StatusTone.Connected
                                    else -> taskStateTone(job.state)
                                }
                                ListRow(
                                    title = "来自 ${node.peerName(job.peerId)}",
                                    subtitle = NativeInbox.formatBytes(job.totalBytes),
                                    onClick = { onOpenBootstrapDetail(job.jobId) },
                                    trailing = {
                                        Row(
                                            verticalAlignment = Alignment.CenterVertically,
                                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                                        ) {
                                            RecordStatusTag(label, tone)
                                            TrailingChevron()
                                        }
                                    },
                                )
                            }
                        }
                    }

                    if (notice.isNotBlank()) {
                        SetupNotice("提示", notice, onDismiss = { notice = "" })
                    }

                    if (recent.isNotEmpty()) {
                        Spacer(Modifier.height(12.dp))
                        ListGroup {
                            ListRow(
                                title = "清空全部安装记录",
                                danger = true,
                                onClick = if (refreshing) null else ({ showClearConfirm = true }),
                            )
                        }
                    }
                }
            }
        }
    }

    if (showClearConfirm) {
        AlertDialog(
            onDismissRequest = { showClearConfirm = false },
            title = { Text("清空全部安装记录？") },
            text = { Text("将永久删除全部安装与更新记录（进行中的切换保护记录除外），无法恢复。", color = palette.textSecondary) },
            confirmButton = {
                Button(
                    onClick = {
                        showClearConfirm = false
                        scope.launch {
                            val removed = runCatching {
                                withContext(Dispatchers.IO) { manager.store.clearAll() }
                            }.getOrDefault(0)
                            HistoryMemoryCache.installEpochLoaded = -1
                            notice = "已清空 $removed 条安装记录。"
                            triggerRefresh(refreshEpoch)
                        }
                    },
                    colors = ButtonDefaults.buttonColors(containerColor = palette.danger, contentColor = Color.White),
                ) { Text("确认清空") }
            },
            dismissButton = {
                TextButton(onClick = { showClearConfirm = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}

@Composable
fun BootstrapRecordDetailPage(
    node: NativeNode,
    jobId: String,
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var summary by remember { mutableStateOf<InstanceBootstrapStore.Summary?>(null) }
    var logSnapshot by remember { mutableStateOf<TaskLogSnapshot?>(null) }
    var notice by remember { mutableStateOf("") }
    var showDeleteConfirm by remember { mutableStateOf(false) }
    val palette = LocalGlassPalette.current

    LaunchedEffect(jobId) {
        summary = runCatching {
            withContext(Dispatchers.IO) {
                InstanceBootstrapStore(context.applicationContext).use { store ->
                    store.readRecentJobsPreserving(32).firstOrNull { it.jobId == jobId }
                }
            }
        }.getOrNull()
        logSnapshot = runCatching {
            withContext(Dispatchers.IO) { AppLogStore.read(context, "bootstrap:$jobId") }
        }.getOrNull()
    }

    val current = summary
    val statusText = when (current?.state) {
        "ready_for_import" -> "已接收完成（可导入）"
        "failed" -> "接收失败"
        "cancelled" -> "已取消"
        "interrupted" -> "已中断"
        null -> "未知"
        else -> current.state
    }
    val exportText = remember(current, logSnapshot) {
        buildString {
            appendLine("=== ST-Sync 电脑接收记录详情 ===")
            appendLine("任务标识：$jobId")
            appendLine("来源电脑：${current?.let { node.peerName(it.peerId) } ?: "未知"}")
            appendLine("当前状态：$statusText")
            appendLine("总大小：${current?.let { NativeInbox.formatBytes(it.totalBytes) } ?: "-"}")
            appendLine()
            appendLine("=== 日志（级别：${logSnapshot?.configuredLevel ?: "-"}）===")
            append(logSnapshot?.content?.ifBlank { "（无该级别日志）" } ?: "")
        }
    }
    val exportLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("text/plain"),
    ) { uri ->
        if (uri != null) {
            scope.launch {
                val ok = runCatching {
                    withContext(Dispatchers.IO) {
                        context.contentResolver.openOutputStream(uri)?.use { out ->
                            out.write(exportText.toByteArray(Charsets.UTF_8))
                        } ?: error("无法写入目标文件")
                    }
                }.isSuccess
                notice = if (ok) "日志已导出。" else "导出日志失败，请重试。"
            }
        }
    }

    GlassScaffold(title = "接收详情", onBack = onBack) {
        if (current == null) {
            ListGroup { EmptyState("未找到该接收记录。") }
            return@GlassScaffold
        }
        if (notice.isNotBlank()) {
            SetupNotice("提示", notice)
        }
        TraditionalDetailTable(
            rows = listOf(
                "来源电脑" to node.peerName(current.peerId),
                "当前状态" to statusText,
                "资料大小" to NativeInbox.formatBytes(current.totalBytes),
                "文件数量" to "${current.totalFiles}",
                "任务标识" to current.jobId,
            ),
            summary = if (current.state == "ready_for_import") "已完成校验，可在酒馆页进行导入。" else "",
            isError = current.state == "failed",
        )
        LogDetailSection(
            snapshot = logSnapshot,
            onExport = { exportLauncher.launch("stsync-receive-${current.jobId.take(8)}.txt") },
        )
    }
}

@Composable
fun RuntimeHistoryPage(
    refreshEpoch: Int,
    onBack: () -> Unit,
    onOpenDetail: (String) -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val palette = LocalGlassPalette.current
    var runtimeTasks by remember { mutableStateOf(HistoryMemoryCache.runtimeTasks) }
    var refreshing by remember { mutableStateOf(false) }
    var dataRevision by remember { mutableIntStateOf(0) }
    var showClearConfirm by remember { mutableStateOf(false) }
    var notice by remember { mutableStateOf("") }

    fun triggerRefresh(epochToMark: Int? = null) {
        if (refreshing) return
        refreshing = true
        scope.launch {
            val loaded = runCatching {
                withContext(Dispatchers.IO) { RuntimeStore(context.applicationContext, "embedded").tasks().asReversed() }
            }.getOrDefault(runtimeTasks)
            val changed = loaded != runtimeTasks
            HistoryMemoryCache.runtimeTasks = loaded
            if (epochToMark != null) {
                HistoryMemoryCache.runtimeEpochLoaded = epochToMark
            }
            runtimeTasks = loaded
            if (changed) {
                dataRevision++
            }
            refreshing = false
        }
    }

    LaunchedEffect(refreshEpoch, HistoryMemoryCache.runtimeEpochLoaded) {
        if (HistoryMemoryCache.runtimeEpochLoaded != refreshEpoch) {
            triggerRefresh(refreshEpoch)
        }
    }

    GlassScaffold(
        title = "运行记录",
        onBack = onBack,
        actions = {
            GlassTextButton(
                text = if (refreshing) "刷新中" else "刷新",
                enabled = !refreshing,
                onClick = { triggerRefresh() },
            )
        },
    ) {
        if (refreshing) {
            LinearProgressIndicator(
                color = palette.accent,
                trackColor = palette.hairline,
                modifier = Modifier.fillMaxWidth().height(2.dp),
            )
        }

        AnimatedContent(
            targetState = dataRevision,
            transitionSpec = {
                (fadeIn(tween(220)) + slideInVertically(tween(220)) { it / 24 })
                    .togetherWith(fadeOut(tween(120)))
            },
            label = "runtime-history-update",
        ) { _ ->
            if (runtimeTasks.isEmpty()) {
                ListGroup {
                    EmptyState(if (refreshing) "正在加载运行记录…" else "暂无运行记录。")
                }
            } else {
                Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    ListGroup {
                        runtimeTasks.take(30).forEachIndexed { index, task ->
                            if (index > 0) RowDivider()
                            ListRow(
                                title = runtimeTaskTitle(task),
                                subtitle = formatRecordTime(task.updatedAt),
                                onClick = { onOpenDetail(task.id) },
                                trailing = {
                                    Row(
                                        verticalAlignment = Alignment.CenterVertically,
                                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                                    ) {
                                        RecordStatusTag(taskStateLabel(task.state), taskStateTone(task.state))
                                        TrailingChevron()
                                    }
                                },
                            )
                        }
                    }
                    if (notice.isNotBlank()) {
                        SetupNotice("提示", notice, onDismiss = { notice = "" })
                    }
                    Spacer(Modifier.height(12.dp))
                    ListGroup {
                        ListRow(
                            title = "清空全部运行记录",
                            danger = true,
                            onClick = if (refreshing) null else ({ showClearConfirm = true }),
                        )
                    }
                }
            }
        }
    }

    if (showClearConfirm) {
        AlertDialog(
            onDismissRequest = { showClearConfirm = false },
            title = { Text("清空全部运行记录？") },
            text = { Text("将永久删除全部 ${runtimeTasks.size} 条酒馆运行记录，无法恢复。", color = palette.textSecondary) },
            confirmButton = {
                Button(
                    onClick = {
                        showClearConfirm = false
                        scope.launch {
                            val removed = runCatching {
                                withContext(Dispatchers.IO) { RuntimeStore(context.applicationContext, "embedded").clearTasks() }
                            }.getOrDefault(0)
                            HistoryMemoryCache.runtimeEpochLoaded = -1
                            notice = "已清空 $removed 条运行记录。"
                            triggerRefresh(refreshEpoch)
                        }
                    },
                    colors = ButtonDefaults.buttonColors(containerColor = palette.danger, contentColor = Color.White),
                ) { Text("确认清空") }
            },
            dismissButton = {
                TextButton(onClick = { showClearConfirm = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}

@Composable
fun InstallRecordDetailPage(
    taskId: String,
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val manager = remember(context) { AndroidSetupManager(context.applicationContext) }
    val preferences = remember(context) { AppPreferences(context.applicationContext) }
    val palette = LocalGlassPalette.current
    var activeTaskId by remember(taskId) { mutableStateOf(taskId) }
    var task by remember { mutableStateOf<SetupTask?>(null) }
    var logSnapshot by remember { mutableStateOf<TaskLogSnapshot?>(null) }
    var busy by remember { mutableStateOf(false) }
    var notice by remember { mutableStateOf("") }
    var showDeleteConfirm by remember { mutableStateOf(false) }

    suspend fun refreshOnce(targetId: String = activeTaskId) {
        val loadedTask = runCatching { withContext(Dispatchers.IO) { manager.store.get(targetId) } }.getOrNull()
        val loadedLog = runCatching { withContext(Dispatchers.IO) { AppLogStore.read(context, "setup:$targetId") } }.getOrNull()
        task = loadedTask
        logSnapshot = loadedLog
    }

    fun reload(targetId: String = activeTaskId) {
        scope.launch { refreshOnce(targetId) }
    }

    LaunchedEffect(activeTaskId) { refreshOnce(activeTaskId) }

    LaunchedEffect(busy, activeTaskId) {
        while (busy) {
            refreshOnce(activeTaskId)
            kotlinx.coroutines.delay(600L)
        }
    }

    val current = task
    val exportText = remember(current, logSnapshot) {
        buildString {
            appendLine("=== ST-Sync 安装记录详情 ===")
            appendLine("任务名称：${current?.let(::setupTaskTitle) ?: "未知"}")
            appendLine("任务标识：$taskId")
            appendLine("当前状态：${current?.let { taskStateLabel(it.state) } ?: "未知"}")
            appendLine("执行阶段：${current?.let { firstSetupStageLabel(it.stage) } ?: "-"}")
            appendLine("更新时间：${current?.let { formatRecordTime(it.updatedAt) } ?: "-"}")
            if (!current?.detail.isNullOrBlank()) {
                appendLine("说明：${friendlySetupDetail(current!!.detail)}")
            }
            appendLine()
            appendLine("=== 日志（级别：${logSnapshot?.configuredLevel ?: "-"}）===")
            append(logSnapshot?.content?.ifBlank { "（无该级别日志）" } ?: "")
        }
    }

    val exportLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("text/plain"),
    ) { uri ->
        if (uri != null) {
            scope.launch {
                val ok = runCatching {
                    withContext(Dispatchers.IO) {
                        context.contentResolver.openOutputStream(uri)?.use { out ->
                            out.write(exportText.toByteArray(Charsets.UTF_8))
                        } ?: error("无法写入目标文件")
                    }
                }.isSuccess
                notice = if (ok) "日志已导出。" else "导出日志失败，请重试。"
            }
        }
    }

    GlassScaffold(title = "安装详情", onBack = onBack) {
        if (current == null) {
            ListGroup { EmptyState("未找到该安装记录。") }
            return@GlassScaffold
        }

        if (notice.isNotBlank()) {
            SetupNotice("提示", notice)
        }

        androidx.compose.animation.AnimatedVisibility(visible = busy) {
            Column(
                modifier = Modifier.fillMaxWidth(),
                verticalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                androidx.compose.material3.LinearProgressIndicator(
                    color = palette.accent,
                    trackColor = palette.hairline,
                    modifier = Modifier.fillMaxWidth().height(3.dp),
                )
            }
        }

        androidx.compose.animation.AnimatedContent(
            targetState = "${current.state}|${current.stage}|${current.updatedAt}",
            transitionSpec = {
                (androidx.compose.animation.fadeIn(androidx.compose.animation.core.tween(180)))
                    .togetherWith(androidx.compose.animation.fadeOut(androidx.compose.animation.core.tween(120)))
            },
            label = "install-detail-status",
        ) { _ ->
            Column(
                modifier = Modifier.fillMaxWidth(),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                TraditionalDetailTable(
                    rows = listOf(
                        "任务类型" to setupTaskTitle(current),
                        "当前状态" to if (busy && current.state !in setOf("succeeded")) "进行中" else taskStateLabel(current.state),
                        "执行阶段" to firstSetupStageLabel(current.stage),
                        "更新时间" to formatRecordTime(current.updatedAt),
                        "任务标识" to current.id,
                    ),
                    summary = friendlySetupDetail(current.detail),
                    isError = !busy && current.state == "failed",
                )
            }
        }

        if (current.state in setOf("failed", "interrupted", "cancelled") && current.source == "archive") {
            SetupNotice(
                title = "请重新选择备份包导入",
                detail = "从备份包导入的任务不支持原地重试，请返回「管理」或「主页」重新选择 .stsync.zip 备份包。",
            )
        } else if (current.state in setOf("failed", "interrupted", "cancelled") || busy) {
            GlassPrimaryButton(
                text = if (busy) "正在重试…" else "重试此任务",
                enabled = !busy,
                onClick = {
                    busy = true
                    notice = ""
                    scope.launch {
                        var targetId = activeTaskId
                        try {
                            val resumed = withContext(Dispatchers.IO) {
                                requireNotNull(
                                    manager.resume(current.id, preferences.githubMirror, preferences.npmRegistry),
                                ) { "任务记录已失效，请重新开始" }
                            }
                            targetId = resumed.id
                            activeTaskId = resumed.id
                            refreshOnce(targetId)
                            withContext(Dispatchers.IO) { manager.run(resumed.id) }
                            notice = "重试已完成。"
                        } catch (error: Exception) {
                            notice = error.message ?: "重试未完成。"
                        } finally {
                            busy = false
                            refreshOnce(targetId)
                        }
                    }
                },
                modifier = Modifier.fillMaxWidth(),
            )
        }
        if (current.recoveryPath.isNotBlank()) {
            GlassSecondaryButton(
                text = "恢复更新前版本",
                enabled = !busy,
                onClick = {
                    busy = true
                    notice = ""
                    scope.launch {
                        try {
                            withContext(Dispatchers.IO) { manager.restoreRecovery(current.recoveryPath) }
                            notice = "已恢复更新前版本。"
                        } catch (error: Exception) {
                            notice = error.message ?: "恢复失败，请重试。"
                        } finally {
                            busy = false
                            reload()
                        }
                    }
                },
                modifier = Modifier.fillMaxWidth(),
            )
        }

        LogDetailSection(
            snapshot = logSnapshot,
            onExport = { exportLauncher.launch("stsync-install-${current.id.take(8)}.txt") },
        )

        ListGroup {
            ListRow(
                title = "删除此记录",
                danger = true,
                onClick = if (busy) null else ({ showDeleteConfirm = true }),
            )
        }
    }

    if (showDeleteConfirm && current != null) {
        AlertDialog(
            onDismissRequest = { showDeleteConfirm = false },
            title = { Text("删除此安装记录？") },
            text = { Text("将永久删除这条安装记录，无法恢复。", color = palette.textSecondary) },
            confirmButton = {
                Button(
                    onClick = {
                        showDeleteConfirm = false
                        scope.launch {
                            val ok = runCatching {
                                withContext(Dispatchers.IO) { manager.store.delete(current.id) }
                            }.getOrDefault(false)
                            if (ok) {
                                HistoryMemoryCache.installEpochLoaded = -1
                                onBack()
                            } else {
                                notice = "此记录正在关联未完成的切换，暂不可删除。"
                            }
                        }
                    },
                    colors = ButtonDefaults.buttonColors(containerColor = palette.danger, contentColor = Color.White),
                ) { Text("确认删除") }
            },
            dismissButton = {
                TextButton(onClick = { showDeleteConfirm = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}

@Composable
fun RuntimeRecordDetailPage(
    taskId: String,
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var task by remember { mutableStateOf<RuntimeTask?>(null) }
    var logSnapshot by remember { mutableStateOf<TaskLogSnapshot?>(null) }
    var notice by remember { mutableStateOf("") }
    var showDeleteConfirm by remember { mutableStateOf(false) }
    val palette = LocalGlassPalette.current

    LaunchedEffect(taskId) {
        task = runCatching {
            withContext(Dispatchers.IO) {
                RuntimeStore(context.applicationContext, "embedded").tasks().firstOrNull { it.id == taskId }
            }
        }.getOrNull()
        logSnapshot = runCatching {
            withContext(Dispatchers.IO) { AppLogStore.read(context, "runtime:$taskId") }
        }.getOrNull()
    }

    val current = task
    val exportText = remember(current, logSnapshot) {
        buildString {
            appendLine("=== ST-Sync 运行记录详情 ===")
            appendLine("操作名称：${current?.let(::runtimeTaskTitle) ?: "未知"}")
            appendLine("任务标识：$taskId")
            appendLine("当前状态：${current?.let { taskStateLabel(it.state) } ?: "未知"}")
            appendLine("开始时间：${current?.let { formatRecordTime(it.submittedAt) } ?: "-"}")
            appendLine("更新时间：${current?.let { formatRecordTime(it.updatedAt) } ?: "-"}")
            if (!current?.detail.isNullOrBlank()) {
                appendLine("说明：${friendlySetupDetail(current!!.detail)}")
            }
            appendLine()
            appendLine("=== 日志（级别：${logSnapshot?.configuredLevel ?: "-"}）===")
            append(logSnapshot?.content?.ifBlank { "（无该级别日志）" } ?: "")
        }
    }

    val exportLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("text/plain"),
    ) { uri ->
        if (uri != null) {
            scope.launch {
                val ok = runCatching {
                    withContext(Dispatchers.IO) {
                        context.contentResolver.openOutputStream(uri)?.use { out ->
                            out.write(exportText.toByteArray(Charsets.UTF_8))
                        } ?: error("无法写入目标文件")
                    }
                }.isSuccess
                notice = if (ok) "日志已导出。" else "导出日志失败，请重试。"
            }
        }
    }

    GlassScaffold(title = "运行详情", onBack = onBack) {
        if (current == null) {
            ListGroup { EmptyState("未找到该运行记录。") }
            return@GlassScaffold
        }

        if (notice.isNotBlank()) {
            SetupNotice("提示", notice)
        }

        TraditionalDetailTable(
            rows = listOf(
                "操作名称" to runtimeTaskTitle(current),
                "当前状态" to taskStateLabel(current.state),
                "开始时间" to formatRecordTime(current.submittedAt),
                "更新时间" to formatRecordTime(current.updatedAt),
                "任务标识" to current.id,
            ),
            summary = friendlySetupDetail(current.detail),
            isError = current.state == "failed",
        )

        LogDetailSection(
            snapshot = logSnapshot,
            onExport = { exportLauncher.launch("stsync-runtime-${current.id.take(8)}.txt") },
        )

        ListGroup {
            ListRow(
                title = "删除此记录",
                danger = true,
                onClick = { showDeleteConfirm = true },
            )
        }
    }

    if (showDeleteConfirm && current != null) {
        AlertDialog(
            onDismissRequest = { showDeleteConfirm = false },
            title = { Text("删除此运行记录？") },
            text = { Text("将永久删除这条酒馆运行记录，无法恢复。", color = palette.textSecondary) },
            confirmButton = {
                Button(
                    onClick = {
                        showDeleteConfirm = false
                        scope.launch {
                            val ok = runCatching {
                                withContext(Dispatchers.IO) {
                                    RuntimeStore(context.applicationContext, "embedded").deleteTask(current.id)
                                }
                            }.getOrDefault(false)
                            if (ok) {
                                HistoryMemoryCache.runtimeEpochLoaded = -1
                                onBack()
                            } else {
                                notice = "未能删除该记录，请稍后重试。"
                            }
                        }
                    },
                    colors = ButtonDefaults.buttonColors(containerColor = palette.danger, contentColor = Color.White),
                ) { Text("确认删除") }
            },
            dismissButton = {
                TextButton(onClick = { showDeleteConfirm = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}

@Composable
private fun RecordStatusTag(text: String, tone: StatusTone) {
    val palette = LocalGlassPalette.current
    val fg = when (tone) {
        StatusTone.Connected -> palette.success
        StatusTone.Waiting -> palette.warning
        StatusTone.Idle -> palette.textSecondary
        StatusTone.Error -> palette.danger
    }
    Box(
        modifier = Modifier
            .clip(RoundedCornerShape(6.dp))
            .background(fg.copy(alpha = 0.12f))
            .padding(horizontal = 8.dp, vertical = 3.dp),
    ) {
        Text(
            text = text,
            style = MaterialTheme.typography.labelMedium,
            color = fg,
            maxLines = 1,
        )
    }
}

@Composable
private fun TraditionalDetailTable(
    rows: List<Pair<String, String>>,
    summary: String,
    isError: Boolean,
) {
    val palette = LocalGlassPalette.current
    SectionHeader("基本信息")
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(10.dp))
            .background(MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.45f))
            .padding(horizontal = 14.dp, vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        rows.forEach { (label, value) ->
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.Top,
            ) {
                Text(
                    text = label,
                    style = MaterialTheme.typography.bodySmall,
                    color = palette.textSecondary,
                    modifier = Modifier.padding(end = 12.dp),
                )
                SelectionContainer {
                    Text(
                        text = value,
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textPrimary,
                    )
                }
            }
        }
        if (summary.isNotBlank()) {
            RowDivider()
            SelectionContainer {
                Text(
                    text = summary,
                    style = MaterialTheme.typography.bodyMedium,
                    color = if (isError) palette.danger else palette.textPrimary,
                )
            }
        }
    }
}

@Composable
private fun LogDetailSection(
    snapshot: TaskLogSnapshot?,
    onExport: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    val enabled = snapshot?.loggingEnabled == true
    val content = snapshot?.content.orEmpty()

    SectionHeader(if (enabled) "任务日志（${snapshot?.configuredLevel ?: "ERROR"}）" else "任务日志")

    if (!enabled) {
        SetupNotice(
            title = "未记录日志",
            detail = "该记录期间未开启日志记录，可在「设置 → 记录与日志」中开启。",
        )
    } else {
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(10.dp))
                .background(MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.45f))
                .padding(12.dp),
        ) {
            SelectionContainer {
                Text(
                    text = content.ifBlank { "本次记录未产生 ${snapshot?.configuredLevel ?: "ERROR"} 及以上级别日志。" },
                    fontFamily = FontFamily.Monospace,
                    fontSize = 12.sp,
                    lineHeight = 18.sp,
                    color = if (content.isBlank()) palette.textSecondary else palette.textPrimary,
                )
            }
        }
    }

    GlassSecondaryButton(
        text = "导出日志 (.txt)",
        enabled = enabled,
        onClick = onExport,
        modifier = Modifier.fillMaxWidth(),
    )
}
