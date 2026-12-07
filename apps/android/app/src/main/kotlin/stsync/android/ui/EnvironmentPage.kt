package stsync.android.ui

import androidx.compose.foundation.Canvas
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
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import stsync.android.AndroidSetupManager
import stsync.android.AppPreferences
import stsync.android.EmbeddedHost
import stsync.android.RuntimeInstance
import stsync.android.TermuxBusinessTask
import stsync.android.TermuxHost
import stsync.android.TermuxProxyStatus
import stsync.android.TermuxTavernStatus

@Composable
fun EnvironmentHomePage(
    operations: TavernOperationModel,
    runtimeMode: String,
    onSelectRuntimeMode: (String) -> Unit,
    termuxStatus: TermuxHost.Status,
    termuxProxyStatus: TermuxProxyStatus,
    onOpenTermux: () -> Unit,
    onGoHome: () -> Unit,
    onOpenTavernConfig: () -> Unit,
    onReplaceTavern: () -> Unit,
    onOpenUpdateProgress: (String) -> Unit,
) {
    val palette = LocalGlassPalette.current
    val context = LocalContext.current.applicationContext
    val manager = remember(context) { AndroidSetupManager(context) }
    val preferences = remember(context) { AppPreferences(context) }

    var instance by remember { mutableStateOf<RuntimeInstance?>(null) }
    var sourceSwitchRecoveryNeeded by remember { mutableStateOf(false) }
    var localNotice by remember { mutableStateOf("") }
    var pendingMigratedUpdateConfirm by remember { mutableStateOf(false) }
    var showBackupScopeDialog by remember { mutableStateOf(false) }
    var backupCreating by remember { mutableStateOf(false) }
    var backupProgressText by remember { mutableStateOf("") }
    val guideHost = LocalSetupGuideHost.current
    val coroutineScope = rememberCoroutineScope()

    LaunchedEffect(Unit) {
        if (!operations.recoveryChecked && !operations.busy && operations.recoveryError.isBlank()) {
            operations.busy = true
            operations.recoveryChecking = true
            try {
                withContext(Dispatchers.IO) { manager.store.recoverInterrupted() }
                operations.recoveryChecked = true
            } catch (error: CancellationException) {
                throw error
            } catch (error: Exception) {
                operations.recoveryError = error.message?.takeIf { it.isNotBlank() } ?: "无法读取安装记录。"
            } finally {
                operations.recoveryChecking = false
                operations.busy = false
            }
        }
        while (true) {
            try {
                val snapshot = withContext(Dispatchers.IO) { EmbeddedHost.snapshot(context) }
                val recoveryNeeded = withContext(Dispatchers.IO) { manager.needsSourceSwitchRecovery() }
                instance = snapshot
                sourceSwitchRecoveryNeeded = recoveryNeeded
            } catch (error: CancellationException) {
                throw error
            } catch (_: Exception) {
            }
            delay(if (operations.busy) 350L else 1000L)
        }
    }

    fun startOnlineUpdate(keepRecoveryPoint: Boolean) {
        if (operations.busy || !operations.recoveryChecked) return
        localNotice = ""
        val task = try {
            manager.createGithubUpdate(
                mirror = preferences.githubMirror,
                npmRegistry = preferences.npmRegistry,
                keepRecoveryPoint = keepRecoveryPoint,
            )
        } catch (error: Exception) {
            localNotice = error.message ?: "无法创建更新任务，请重试。"
            return
        }
        operations.activeTaskId = task.id
        operations.busy = true
        operations.notice = ""
        operations.scope.launch {
            try {
                manager.run(task.id)
                val latest = manager.store.get(task.id)
                operations.notice = latest?.detail.orEmpty()
            } catch (error: CancellationException) {
                operations.notice = "任务已取消，已完成的文件仍保留。"
            } catch (error: Exception) {
                operations.notice = error.message ?: "任务未完成，可从最近任务继续。"
            } finally {
                operations.busy = false
                operations.activeTaskId = ""
                runCatching {
                    instance = withContext(Dispatchers.IO) { EmbeddedHost.snapshot(context) }
                }
            }
        }
        onOpenUpdateProgress(task.id)
    }

    val currentInstance = instance
    val isManaged = currentInstance?.managed == true
    val displaySource = when (currentInstance?.source) {
        "github" -> "GitHub 下载"
        "computer", AndroidSetupManager.BOOTSTRAP_SOURCE -> "电脑迁移"
        "folder" -> "已有文件夹"
        "bundled" -> "随包版本"
        "archive" -> "备份包导入"
        else -> ""
    }
    val canUpdate = !operations.busy && operations.recoveryChecked &&
        (currentInstance?.source in AndroidSetupManager.UPDATEABLE_SOURCES)
    val canReplace = !operations.busy && operations.recoveryChecked && !sourceSwitchRecoveryNeeded

    val termuxSummary = when {
        !termuxStatus.installed -> "未安装"
        !termuxStatus.serviceAvailable -> "服务不可用"
        !termuxStatus.commandPermissionGranted -> "未授权"
        termuxProxyStatus.ready -> "已连接"
        else -> "已授权"
    }

    GlassScaffold(title = "管理") {
        SectionHeader("酒馆维护")
        ListGroup {
            if (isManaged) {
                val versionText = currentInstance?.version?.takeIf { it.isNotBlank() }?.let { "v$it" } ?: "已安装"
                ListRow(
                    title = "当前酒馆",
                    subtitle = versionText,
                    trailing = if (displaySource.isNotEmpty()) ({
                        Text(displaySource, style = MaterialTheme.typography.labelMedium, color = palette.textSecondary)
                    }) else null,
                )
                RowDivider()
                ListRow(
                    title = "酒馆配置（config.yaml）",
                    subtitle = "端口、插件扩展与性能选项",
                    onClick = onOpenTavernConfig,
                    trailing = { TrailingChevron() },
                )
                RowDivider()
                ListRow(
                    title = "检查更新",
                    subtitle = if (operations.busy) "正在处理任务…" else null,
                    onClick = if (!canUpdate) null else ({
                        localNotice = ""
                        if (manager.isAlreadyAtVerifiedRelease(currentInstance)) {
                            val ver = currentInstance?.version?.takeIf { it.isNotBlank() }
                            localNotice = if (ver != null) {
                                "当前已是最新版本（$ver），无需更新。"
                            } else {
                                "当前已是最新版本，无需更新。"
                            }
                        } else if (currentInstance?.source in AndroidSetupManager.MIGRATED_SOURCES) {
                            pendingMigratedUpdateConfirm = true
                        } else {
                            startOnlineUpdate(keepRecoveryPoint = false)
                        }
                    }),
                    trailing = { TrailingChevron() },
                )
                RowDivider()
                ListRow(
                    title = "创建备份",
                    subtitle = if (backupCreating) backupProgressText.ifEmpty { "正在创建备份…" } else null,
                    onClick = if (operations.busy || backupCreating) null else ({
                        localNotice = ""
                        if (!SetupGuideStore.isDismissed(context.applicationContext, "backup") && guideHost != null) {
                            guideHost.show("backup", replacing = false) {
                                showBackupScopeDialog = true
                            }
                        } else {
                            showBackupScopeDialog = true
                        }
                    }),
                    trailing = { TrailingChevron() },
                )
                RowDivider()
                ListRow(
                    title = "更换酒馆",
                    onClick = if (!canReplace) null else ({
                        localNotice = ""
                        onReplaceTavern()
                    }),
                    trailing = { TrailingChevron() },
                )
            } else {
                ListRow(
                    title = "尚未配置酒馆",
                    subtitle = "前往主页选择来源并完成初始化",
                    onClick = onGoHome,
                    trailing = { TrailingChevron() },
                )
            }
            if (operations.busy && operations.activeTaskId.isNotEmpty()) {
                RowDivider()
                ListRow(
                    title = "查看当前任务进度",
                    onClick = { onOpenUpdateProgress(operations.activeTaskId) },
                    trailing = { TrailingChevron() },
                )
            }
        }

        if (localNotice.isNotEmpty()) {
            SetupNotice(
                title = "提示",
                detail = localNotice,
                warning = localNotice.contains("失败") || localNotice.contains("无法"),
                onDismiss = { localNotice = "" },
            )
        }

        SectionHeader("运行环境")
        ListGroup {
            ListRow(
                title = "内置运行",
                subtitle = "应用内嵌运行",
                onClick = { onSelectRuntimeMode(AppPreferences.RUNTIME_EMBEDDED) },
                trailing = if (runtimeMode == AppPreferences.RUNTIME_EMBEDDED) ({
                    SelectionCheckmark(palette.accent)
                }) else null,
            )
            RowDivider()
            ListRow(
                title = "Termux",
                subtitle = termuxSummary,
                onClick = onOpenTermux,
                trailing = {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        if (runtimeMode == AppPreferences.RUNTIME_TERMUX) {
                            SelectionCheckmark(palette.accent)
                        }
                        TrailingChevron()
                    }
                },
            )
            RowDivider()
            ListRow(
                title = "Shizuku",
                trailing = { Text("即将支持", style = MaterialTheme.typography.labelMedium, color = palette.textSecondary) },
            )
            RowDivider()
            ListRow(
                title = "Root",
                trailing = { Text("即将支持", style = MaterialTheme.typography.labelMedium, color = palette.textSecondary) },
            )
            RowDivider()
            ListRow(
                title = "Node.js",
                subtitle = if (termuxProxyStatus.ready && termuxProxyStatus.runtime.isNotBlank()) {
                    "内置引擎（Termux ${termuxProxyStatus.runtime}）"
                } else {
                    "内置引擎"
                },
            )
        }
        Spacer(Modifier.height(8.dp))
    }

    if (showBackupScopeDialog) {
        AlertDialog(
            onDismissRequest = { showBackupScopeDialog = false },
            title = { Text("选择备份范围") },
            text = {
                Text(
                    "备份包（.stsync.zip）将保存到本地备份库，完成后可在「设置 › 数据与存储管理」中导出、分享或删除。",
                    color = palette.textSecondary,
                )
            },
            confirmButton = {
                Button(
                    onClick = {
                        showBackupScopeDialog = false
                        backupCreating = true
                        backupProgressText = "正在打包完整备份…"
                        localNotice = ""
                        coroutineScope.launch {
                            val result = runCatching {
                                withContext(Dispatchers.IO) {
                                    stsync.android.ArchivePackageManager.createLocalBackup(
                                        context.applicationContext,
                                        stsync.android.ArchivePackageManager.LAYOUT_FULL,
                                    ) { p -> backupProgressText = p.label }
                                }
                            }
                            backupCreating = false
                            backupProgressText = ""
                            localNotice = result.fold(
                                onSuccess = { (file, _) ->
                                    "备份创建完成（${file.name}），可在「设置 › 数据与存储管理」中导出或删除。"
                                },
                                onFailure = { err ->
                                    "创建备份失败：${err.message ?: "请重试"}"
                                },
                            )
                        }
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) { Text("完整备份") }
            },
            dismissButton = {
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    TextButton(onClick = {
                        showBackupScopeDialog = false
                        backupCreating = true
                        backupProgressText = "正在打包用户资料…"
                        localNotice = ""
                        coroutineScope.launch {
                            val result = runCatching {
                                withContext(Dispatchers.IO) {
                                    stsync.android.ArchivePackageManager.createLocalBackup(
                                        context.applicationContext,
                                        stsync.android.ArchivePackageManager.LAYOUT_DATA_ONLY,
                                    ) { p -> backupProgressText = p.label }
                                }
                            }
                            backupCreating = false
                            backupProgressText = ""
                            localNotice = result.fold(
                                onSuccess = { (file, _) ->
                                    "备份创建完成（${file.name}），可在「设置 › 数据与存储管理」中导出或删除。"
                                },
                                onFailure = { err ->
                                    "创建备份失败：${err.message ?: "请重试"}"
                                },
                            )
                        }
                    }) {
                        Text("仅用户资料", color = palette.accent)
                    }
                    TextButton(onClick = { showBackupScopeDialog = false }) {
                        Text("取消", color = palette.textSecondary)
                    }
                }
            },
        )
    }

    if (pendingMigratedUpdateConfirm) {
        AlertDialog(
            onDismissRequest = { pendingMigratedUpdateConfirm = false },
            title = { Text("确认检查更新") },
            text = {
                Text(
                    text = "当前酒馆迁移自其他设备，在线更新将拉取官方版本并自动保存还原点，是否继续？",
                    style = MaterialTheme.typography.bodyMedium,
                    color = palette.textSecondary,
                )
            },
            confirmButton = {
                Button(
                    onClick = {
                        pendingMigratedUpdateConfirm = false
                        startOnlineUpdate(keepRecoveryPoint = true)
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) { Text("继续更新") }
            },
            dismissButton = {
                TextButton(onClick = { pendingMigratedUpdateConfirm = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}

@Composable
fun TermuxModePage(
    activeMode: Boolean,
    onUseTermuxMode: () -> Unit,
    status: TermuxHost.Status,
    proxyStatus: TermuxProxyStatus,
    tavernStatus: TermuxTavernStatus,
    tavernLogs: List<String>,
    businessTasks: List<TermuxBusinessTask>,
    onRefresh: () -> Unit,
    onPrepareTavern: () -> Unit,
    onStartTavern: () -> Unit,
    onStopTavern: () -> Unit,
    onRefreshTavern: () -> Unit,
    onOpenTavern: () -> Unit,
    onRefreshTavernLogs: () -> Unit,
    onStopWaiting: () -> Unit,
    onRefreshTasks: () -> Unit,
    onCancelBusinessTask: (String) -> Unit,
    onOpenAppPermissions: () -> Unit,
    onRequestCommandPermission: () -> Unit,
    onOpenTermux: () -> Unit,
    onEnsureProxy: () -> Unit,
    onStopProxy: () -> Unit,
    onBack: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    val material = LocalUiMaterial.current
    val heroShape = RoundedCornerShape(22.dp)
    val heroBg = if (material == UiMaterial.Classic) palette.solidSurface else palette.contentTint

    LaunchedEffect(proxyStatus.ready, tavernStatus.state) {
        if (proxyStatus.ready) {
            onRefreshTavern()
            onRefreshTasks()
        }
    }

    val hostReady = status.installed && status.serviceAvailable && status.commandPermissionGranted
    val heroTitle = when {
        !status.installed -> "未检测到 Termux"
        !status.serviceAvailable -> "Termux 服务不可用"
        !status.commandPermissionGranted -> "需要命令权限"
        !proxyStatus.ready -> "未连接管理服务"
        tavernStatus.httpReady -> "酒馆运行中"
        tavernStatus.state == "starting" -> "酒馆启动中"
        tavernStatus.managed -> "酒馆已停止"
        else -> "Termux 已就绪"
    }
    val heroChipText = when {
        !hostReady -> "待配置"
        !proxyStatus.ready -> "未连接"
        tavernStatus.httpReady -> "运行中"
        tavernStatus.state == "starting" -> "启动中"
        else -> "已就绪"
    }
    val heroChipTone = when {
        !hostReady -> StatusTone.Waiting
        tavernStatus.httpReady || proxyStatus.ready -> StatusTone.Connected
        tavernStatus.state == "starting" -> StatusTone.Waiting
        else -> StatusTone.Idle
    }

    GlassScaffold(
        title = "Termux",
        onBack = onBack,
        actions = { GlassTextButton(text = "刷新", onClick = onRefresh) },
    ) {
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
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                    Text(
                        text = heroTitle,
                        style = MaterialTheme.typography.titleLarge,
                        color = palette.textPrimary,
                    )
                    val meta = buildString {
                        if (status.installed && !status.versionName.isNullOrBlank()) {
                            append("Termux ${status.versionName}")
                        }
                        if (tavernStatus.version.isNotBlank()) {
                            if (isNotEmpty()) append("  ")
                            append("v${tavernStatus.version}")
                        }
                    }
                    if (meta.isNotEmpty()) {
                        Text(
                            text = meta,
                            style = MaterialTheme.typography.bodySmall,
                            color = palette.textSecondary,
                        )
                    }
                }
                if (heroChipText != "已就绪") {
                    StateChip(heroChipText, heroChipTone)
                }
            }

            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                when {
                    !status.installed || !status.serviceAvailable -> {
                        GlassSecondaryButton(
                            text = "重新检测",
                            onClick = onRefresh,
                            modifier = Modifier.weight(1f),
                        )
                    }
                    !status.commandPermissionGranted -> {
                        GlassPrimaryButton(
                            text = "授予命令权限",
                            onClick = onRequestCommandPermission,
                            modifier = Modifier.weight(1f),
                        )
                    }
                    !proxyStatus.ready -> {
                        GlassPrimaryButton(
                            text = "连接管理服务",
                            onClick = onEnsureProxy,
                            modifier = Modifier.weight(1f),
                        )
                    }
                    !tavernStatus.managed -> {
                        GlassPrimaryButton(
                            text = "准备酒馆",
                            onClick = onPrepareTavern,
                            modifier = Modifier.weight(1f),
                        )
                    }
                    tavernStatus.httpReady -> {
                        GlassPrimaryButton(
                            text = "打开酒馆",
                            onClick = onOpenTavern,
                            modifier = Modifier.weight(1f),
                        )
                        GlassSecondaryButton(
                            text = "停止",
                            onClick = onStopTavern,
                        )
                    }
                    else -> {
                        GlassPrimaryButton(
                            text = if (tavernStatus.state == "starting") "启动中…" else "启动酒馆",
                            enabled = tavernStatus.state != "starting",
                            onClick = onStartTavern,
                            modifier = Modifier.weight(1f),
                        )
                    }
                }
            }
        }

        SectionHeader("环境与授权")
        ListGroup {
            ListRow(
                title = "设为当前运行模式",
                subtitle = if (activeMode) "当前正在使用 Termux 模式" else "切换后将优先使用 Termux 环境",
                onClick = if (hostReady && !activeMode) onUseTermuxMode else null,
                trailing = if (activeMode) ({ SelectionCheckmark(palette.accent) }) else null,
            )
            RowDivider()
            ListRow(
                title = "命令权限",
                subtitle = if (status.commandPermissionGranted) "已授权" else "未授权",
                onClick = if (status.installed) {
                    if (status.commandPermissionGranted) onOpenAppPermissions else onRequestCommandPermission
                } else null,
                trailing = {
                    if (status.installed) TrailingChevron()
                    else StateChip("未安装", StatusTone.Idle)
                },
            )
            if (status.installed) {
                RowDivider()
                ListRow(
                    title = "打开 Termux",
                    onClick = onOpenTermux,
                    trailing = { TrailingChevron() },
                )
            }
            if (hostReady) {
                RowDivider()
                ListRow(
                    title = if (proxyStatus.ready) "停止管理服务" else "连接管理服务",
                    subtitle = if (proxyStatus.ready) proxyStatus.runtime.ifBlank { "已连接" } else "未连接",
                    onClick = if (proxyStatus.ready) onStopProxy else onEnsureProxy,
                    danger = proxyStatus.ready,
                )
            }
        }

        if (tavernStatus.managed) {
            SectionHeader("酒馆管理")
            ListGroup {
                ListRow(
                    title = "读取运行日志",
                    onClick = onRefreshTavernLogs,
                    trailing = { TrailingChevron() },
                )
                if (tavernLogs.isNotEmpty()) {
                    RowDivider()
                    ListRow(
                        title = "最近日志",
                        subtitle = tavernLogs.takeLast(10).joinToString("\n"),
                    )
                }
            }
        }

        val activeTask = businessTasks.lastOrNull { it.state == "submitted" || it.state == "running" }
        if (activeTask != null) {
            ListGroup {
                ListRow(
                    title = "取消等待",
                    onClick = onStopWaiting,
                    danger = true,
                )
            }
        }

        if (businessTasks.isNotEmpty()) {
            SetupDetails("任务记录（${businessTasks.size}）") {
                ListGroup {
                    businessTasks.takeLast(6).asReversed().forEachIndexed { index, task ->
                        if (index > 0) RowDivider()
                        ListRow(
                            title = "${taskOperationLabel(task.operation)}（${termuxTaskStateLabel(task.state)}）",
                            subtitle = task.detail.ifBlank { null },
                            trailing = if (task.state == "submitted" || task.state == "running") ({
                                GlassTextButton(text = "取消", danger = true, onClick = { onCancelBusinessTask(task.id) })
                            }) else null,
                        )
                    }
                }
            }
        }
        Spacer(Modifier.height(8.dp))
    }
}

private fun termuxTaskStateLabel(state: String): String = when (state) {
    "submitted" -> "已提交"
    "running" -> "运行中"
    "succeeded" -> "已完成"
    "failed" -> "失败"
    "cancelled" -> "已取消"
    "waiting_recovery" -> "待核对"
    else -> "未知"
}

private fun taskOperationLabel(operation: String): String = when (operation) {
    "runtime.inspect" -> "检查环境"
    "tavern.prepare" -> "准备酒馆"
    "tavern.start" -> "启动酒馆"
    "tavern.stop" -> "停止酒馆"
    "tavern.status" -> "检查状态"
    "tavern.logs" -> "读取日志"
    else -> "运行任务"
}

@Composable
internal fun SelectionCheckmark(color: Color) {
    Canvas(Modifier.size(20.dp)) {
        val stroke = Stroke(
            width = size.minDimension * 0.13f,
            cap = StrokeCap.Round,
            join = StrokeJoin.Round,
        )
        val path = Path().apply {
            moveTo(size.width * 0.18f, size.height * 0.52f)
            lineTo(size.width * 0.42f, size.height * 0.76f)
            lineTo(size.width * 0.84f, size.height * 0.26f)
        }
        drawPath(path, color = color, style = stroke)
    }
}
