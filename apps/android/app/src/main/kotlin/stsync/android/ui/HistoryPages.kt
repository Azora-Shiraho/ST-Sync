package stsync.android.ui

import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import stsync.android.AndroidSetupManager
import stsync.android.AppPreferences
import stsync.android.NativeNode
import stsync.android.RuntimeStore
import stsync.android.RuntimeTask
import stsync.android.SetupTask

@Composable
fun InstallHistoryPage(
    node: NativeNode,
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val manager = remember(context) { AndroidSetupManager(context.applicationContext) }
    val preferences = remember(context) { AppPreferences(context.applicationContext) }
    var tasks by remember { mutableStateOf<List<SetupTask>>(emptyList()) }
    var busy by remember { mutableStateOf(false) }
    var notice by remember { mutableStateOf("") }

    fun reload() {
        scope.launch {
            tasks = runCatching { withContext(Dispatchers.IO) { manager.store.tasks() } }
                .getOrDefault(emptyList())
        }
    }

    LaunchedEffect(Unit) { reload() }

    GlassScaffold(title = "安装记录", onBack = onBack) {
        if (notice.isNotBlank()) {
            SetupNotice("提示", notice)
        }

        val recent = tasks.take(12)
        if (recent.isNotEmpty()) {
            SectionHeader("安装与初始化")
            recent.forEach { task ->
                val title = when (task.operation) {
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
                val timeText = task.updatedAt.take(16).replace('T', ' ')
                val detailText = buildString {
                    val clean = friendlySetupDetail(task.detail)
                    if (clean.isNotBlank()) append(clean)
                    if (timeText.isNotBlank()) {
                        if (isNotEmpty()) append("\n")
                        append(timeText)
                    }
                }.ifBlank { null }

                ListGroup {
                    ListRow(
                        title = title,
                        subtitle = detailText,
                        danger = task.state == "failed",
                        trailing = { StateChip(taskStateLabel(task.state), taskStateTone(task.state)) },
                    )
                    if (task.state in setOf("failed", "interrupted", "cancelled")) {
                        RowDivider()
                        ListRow(
                            title = "重试此任务",
                            onClick = if (!busy) ({
                                busy = true
                                notice = ""
                                scope.launch {
                                    try {
                                        val resumed = withContext(Dispatchers.IO) {
                                            requireNotNull(
                                                manager.resume(task.id, preferences.githubMirror, preferences.npmRegistry),
                                            ) { "任务记录已失效，请重新开始" }
                                        }
                                        withContext(Dispatchers.IO) { manager.run(resumed.id) }
                                        notice = "已完成重试。"
                                    } catch (error: Exception) {
                                        notice = error.message ?: "重试未完成。"
                                    } finally {
                                        busy = false
                                        reload()
                                    }
                                }
                            }) else null,
                            trailing = { TrailingChevron() },
                        )
                    }
                    if (task.recoveryPath.isNotBlank()) {
                        RowDivider()
                        ListRow(
                            title = "恢复更新前版本",
                            onClick = if (!busy) ({
                                busy = true
                                notice = ""
                                scope.launch {
                                    try {
                                        withContext(Dispatchers.IO) { manager.restoreRecovery(task.recoveryPath) }
                                        notice = "已恢复更新前版本。"
                                    } catch (error: Exception) {
                                        notice = error.message ?: "恢复失败，请重试。"
                                    } finally {
                                        busy = false
                                        reload()
                                    }
                                }
                            }) else null,
                            trailing = { TrailingChevron() },
                        )
                    }
                }
            }
        }

        SectionHeader("电脑初始化包")
        BootstrapJobsSection(node)

        if (recent.isEmpty()) {
            ListGroup {
                EmptyState("暂无安装记录。")
            }
        }
    }
}

@Composable
fun RuntimeHistoryPage(
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    var runtimeTasks by remember { mutableStateOf<List<RuntimeTask>>(emptyList()) }

    LaunchedEffect(Unit) {
        runtimeTasks = runCatching {
            withContext(Dispatchers.IO) { RuntimeStore(context.applicationContext, "embedded").tasks().asReversed() }
        }.getOrDefault(emptyList())
    }

    GlassScaffold(title = "运行记录", onBack = onBack) {
        if (runtimeTasks.isEmpty()) {
            ListGroup {
                EmptyState("暂无运行记录。")
            }
        } else {
            runtimeTasks.take(20).forEach { task ->
                val title = when (task.operation) {
                    "tavern.prepare" -> "准备随包组件"
                    "tavern.start" -> "启动酒馆"
                    "tavern.stop" -> "停止酒馆"
                    "tavern.install" -> "初始化酒馆"
                    "material.write" -> "写入酒馆资料"
                    "material.recover" -> "核对资料写入"
                    "tavern.reload" -> "重新加载酒馆"
                    else -> "酒馆运行"
                }
                ListGroup {
                    ListRow(
                        title = title,
                        subtitle = friendlySetupDetail(task.detail).ifBlank { null },
                        danger = task.state == "failed",
                        trailing = { StateChip(taskStateLabel(task.state), taskStateTone(task.state)) },
                    )
                }
            }
        }
    }
}
