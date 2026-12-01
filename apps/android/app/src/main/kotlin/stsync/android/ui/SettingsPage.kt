package stsync.android.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.runtime.getValue
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.draw.clip
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.RadioButton
import androidx.compose.material3.RadioButtonDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.dp
import stsync.android.BuildConfig
import stsync.android.TermuxHost
import stsync.android.TermuxProxyStatus
import stsync.android.TermuxBusinessTask
import stsync.android.TermuxTavernStatus

@Composable
fun SettingsHomePage(
    colorPreset: ColorPreset,
    themeMode: ThemeMode,
    liquidGlassEnabled: Boolean,
    onOpen: (String) -> Unit,
    onOpenSystemPermissions: () -> Unit = {},
) {
    val context = androidx.compose.ui.platform.LocalContext.current
    val preferences = androidx.compose.runtime.remember(context) { stsync.android.AppPreferences(context.applicationContext) }
    var showNetworkDialog by androidx.compose.runtime.remember { androidx.compose.runtime.mutableStateOf(false) }
    var mirrorDraft by androidx.compose.runtime.remember { androidx.compose.runtime.mutableStateOf(preferences.githubMirror) }
    var npmDraft by androidx.compose.runtime.remember { androidx.compose.runtime.mutableStateOf(preferences.npmRegistry) }

    val appearanceSummary = buildString {
        append(colorPreset.label)
        append(" · ")
        append(themeMode.label)
        if (liquidGlassEnabled) append(" · 液态玻璃")
    }

    GlassScaffold(title = "设置") {
        ListGroup {
            ListRow(
                title = "外观",
                subtitle = appearanceSummary,
                onClick = { onOpen("appearance") },
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "下载源与镜像",
                subtitle = if (preferences.githubMirror.isBlank()) "官方源" else preferences.githubMirror,
                onClick = {
                    mirrorDraft = preferences.githubMirror
                    npmDraft = preferences.npmRegistry
                    showNetworkDialog = true
                },
                trailing = { TrailingChevron() },
            )
        }

        SectionHeader("运行与同步")
        ListGroup {
            ListRow(
                title = "Termux 模式",
                onClick = { onOpen("runtime") },
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "应用权限",
                onClick = onOpenSystemPermissions,
                trailing = { TrailingChevron() },
            )
        }

        SectionHeader("关于")
        ListGroup {
            ListRow(
                title = "关于 ST-Sync",
                subtitle = BuildConfig.VERSION_NAME,
                onClick = { onOpen("help") },
                trailing = { TrailingChevron() },
            )
        }
        Spacer(Modifier.height(8.dp))
    }

    if (showNetworkDialog) {
        androidx.compose.material3.AlertDialog(
            onDismissRequest = { showNetworkDialog = false },
            title = { Text("下载源与镜像") },
            text = {
                Column(verticalArrangement = androidx.compose.foundation.layout.Arrangement.spacedBy(12.dp)) {
                    androidx.compose.material3.OutlinedTextField(
                        value = mirrorDraft,
                        onValueChange = { mirrorDraft = it },
                        label = { Text("GitHub 镜像（留空用官方源）") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                    androidx.compose.material3.OutlinedTextField(
                        value = npmDraft,
                        onValueChange = { npmDraft = it },
                        label = { Text("npm 源") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            },
            confirmButton = {
                androidx.compose.material3.TextButton(onClick = {
                    preferences.githubMirror = mirrorDraft
                    preferences.npmRegistry = npmDraft.ifBlank { "https://registry.npmjs.org" }
                    showNetworkDialog = false
                }) { Text("保存") }
            },
            dismissButton = {
                androidx.compose.material3.TextButton(onClick = { showNetworkDialog = false }) { Text("取消") }
            },
        )
    }
}

@Composable
fun AppearanceSettingsPage(
    colorPreset: ColorPreset,
    onColorPresetChange: (ColorPreset) -> Unit,
    themeMode: ThemeMode,
    onThemeModeChange: (ThemeMode) -> Unit,
    liquidGlassEnabled: Boolean,
    onLiquidGlassChange: (Boolean) -> Unit,
    onOpenSystemAccessibility: () -> Unit,
    onBack: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    var showThemeDialog by androidx.compose.runtime.remember { androidx.compose.runtime.mutableStateOf(false) }

    GlassScaffold(title = "外观", onBack = onBack) {
        SectionHeader("主题与材质")
        ListGroup {
            ListRow(
                title = "深浅模式",
                subtitle = themeMode.label,
                onClick = { showThemeDialog = true },
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "液态玻璃",
                onClick = { onLiquidGlassChange(!liquidGlassEnabled) },
                trailing = {
                    androidx.compose.material3.Switch(
                        checked = liquidGlassEnabled,
                        onCheckedChange = onLiquidGlassChange,
                        colors = androidx.compose.material3.SwitchDefaults.colors(
                            checkedThumbColor = palette.switchThumb,
                            checkedTrackColor = palette.switchOnTrack,
                            uncheckedThumbColor = palette.switchThumb,
                            uncheckedTrackColor = palette.switchOffTrack,
                            uncheckedBorderColor = androidx.compose.ui.graphics.Color.Transparent,
                        ),
                    )
                },
            )
        }

        SectionHeader("配色方案")
        ListGroup {
            ColorPreset.entries.forEachIndexed { index, preset ->
                if (index > 0) RowDivider()
                val swatch = if (palette.dark) preset.previewDark else preset.previewLight
                val selected = colorPreset == preset
                ListRow(
                    title = preset.label,
                    onClick = { onColorPresetChange(preset) },
                    leading = {
                        Box(
                            modifier = Modifier
                                .size(24.dp)
                                .clip(CircleShape)
                                .background(swatch),
                        )
                    },
                    trailing = if (selected) ({
                        androidx.compose.foundation.Canvas(Modifier.size(20.dp)) {
                            val stroke = androidx.compose.ui.graphics.drawscope.Stroke(
                                width = size.minDimension * 0.13f,
                                cap = androidx.compose.ui.graphics.StrokeCap.Round,
                                join = androidx.compose.ui.graphics.StrokeJoin.Round,
                            )
                            val path = androidx.compose.ui.graphics.Path().apply {
                                moveTo(size.width * 0.18f, size.height * 0.52f)
                                lineTo(size.width * 0.42f, size.height * 0.76f)
                                lineTo(size.width * 0.84f, size.height * 0.26f)
                            }
                            drawPath(path, color = palette.accent, style = stroke)
                        }
                    }) else null,
                )
            }
        }

        SectionHeader("辅助功能")
        ListGroup {
            ListRow(
                title = "系统辅助功能",
                onClick = onOpenSystemAccessibility,
                trailing = { TrailingChevron() },
            )
        }
    }

    if (showThemeDialog) {
        androidx.compose.material3.AlertDialog(
            onDismissRequest = { showThemeDialog = false },
            title = { Text("深浅模式") },
            text = {
                Column {
                    ThemeMode.entries.forEach { mode ->
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clickable {
                                    onThemeModeChange(mode)
                                    showThemeDialog = false
                                }
                                .padding(vertical = 8.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            RadioButton(
                                selected = themeMode == mode,
                                onClick = {
                                    onThemeModeChange(mode)
                                    showThemeDialog = false
                                },
                                colors = RadioButtonDefaults.colors(selectedColor = palette.accent),
                            )
                            Text(
                                text = mode.label,
                                style = MaterialTheme.typography.bodyLarge,
                                color = palette.textPrimary,
                            )
                        }
                    }
                }
            },
            confirmButton = {
                androidx.compose.material3.TextButton(onClick = { showThemeDialog = false }) { Text("关闭") }
            },
        )
    }
}

@Composable
fun AccessibilitySettingsPage(onBack: () -> Unit, onOpenSystemSettings: () -> Unit) {
    val palette = LocalGlassPalette.current
    val fontScale = LocalDensity.current.fontScale
    val reducedMotion = LocalReducedMotion.current
    val dark = androidx.compose.foundation.isSystemInDarkTheme()
    GlassScaffold(title = "辅助功能", onBack = onBack) {
        SectionHeader("显示")
        ListGroup {
            ListRow(
                title = "系统字号",
                subtitle = "应用文字跟随系统缩放，可在大字号下滚动查看。",
                trailing = { Text("${(fontScale * 100).toInt()}%", color = palette.textSecondary) },
            )
            RowDivider()
            ListRow(
                title = "深浅色",
                subtitle = if (dark) "跟随系统深色模式" else "跟随系统浅色模式",
            )
            RowDivider()
            ListRow(
                title = "减少动态效果",
                subtitle = if (reducedMotion) "系统已减少动态效果" else "跟随系统动态效果设置",
            )
        }

        SectionHeader("系统辅助功能")
        ListGroup {
            ListRow(
                title = "打开系统辅助功能设置",
                subtitle = "调整显示、文字、对比度和动态效果。",
                onClick = onOpenSystemSettings,
                trailing = { TrailingChevron() },
            )
        }
        Text(
            text = "系统字号与辅助功能开关由 Android 管理。ST-Sync 会读取文字缩放和动态效果状态，并在布局中适配。",
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
            modifier = Modifier.padding(horizontal = 16.dp),
        )
    }
}

@Composable
fun RuntimeSettingsPage(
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
    onSubmitRuntimeInspection: () -> Unit,
    onCancelBusinessTask: (String) -> Unit,
    onOpenAppPermissions: () -> Unit,
    commandText: String,
    onRequestCommandPermission: () -> Unit,
    onOpenTermux: () -> Unit,
    onRunProbe: (TermuxHost.Probe) -> Unit,
    onCancelProbe: () -> Unit,
    onEnsureProxy: () -> Unit,
    onStopProxy: () -> Unit,
    onBack: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    LaunchedEffect(proxyStatus.ready, tavernStatus.state) {
        if (proxyStatus.ready) {
            onRefreshTavern()
            onRefreshTasks()
        }
    }
    GlassScaffold(
        title = "酒馆管理",
        onBack = onBack,
        actions = { GlassTextButton(text = "刷新状态", onClick = onRefresh) },
    ) {
        SectionHeader("我的酒馆")
        ListGroup {
            ListRow(
                title = tavernStatusLabel(tavernStatus),
                subtitle = buildString {
                    if (tavernStatus.version.isNotBlank()) append("版本 ${tavernStatus.version} · ")
                    append(tavernStatus.detail)
                },
                trailing = { StateChip(tavernStatusChip(tavernStatus), tavernStatusTone(tavernStatus)) },
            )
            if (!tavernStatus.managed) {
                RowDivider()
                ListRow(
                    title = "准备专用酒馆",
                    subtitle = "获取固定版本源码并在本机安装运行依赖。",
                    onClick = if (status.installed && status.serviceAvailable && status.commandPermissionGranted && proxyStatus.ready) onPrepareTavern else null,
                    trailing = { TrailingChevron() },
                )
            } else if (tavernStatus.httpReady) {
                RowDivider()
                ListRow(
                    title = "打开酒馆",
                    subtitle = "在浏览器中打开本机服务。",
                    onClick = onOpenTavern,
                    trailing = { TrailingChevron() },
                )
                RowDivider()
                ListRow(title = "停止酒馆", subtitle = "核验酒馆进程后安全停止。", onClick = onStopTavern)
            } else {
                RowDivider()
                ListRow(
                    title = "启动酒馆",
                    subtitle = if (tavernStatus.state == "starting") "正在等待网页服务就绪。" else "启动已准备的隔离实例。",
                    onClick = if (tavernStatus.state == "starting" || !status.commandPermissionGranted || !proxyStatus.ready) null else onStartTavern,
                    trailing = { TrailingChevron() },
                )
            }
            if (tavernStatus.managed) {
                RowDivider()
                ListRow(title = "刷新运行状态", subtitle = "重新核对进程身份、停止意图和网页服务。", onClick = onRefreshTavern)
                RowDivider()
                ListRow(title = "查看运行日志", subtitle = "读取此专用实例最近的服务记录。", onClick = onRefreshTavernLogs)
            }
        }

        if (!status.installed || !status.serviceAvailable || !status.commandPermissionGranted) {
            SectionHeader("需要完成的设置")
            ListGroup {
                when {
                    !status.installed -> ListRow(title = "未检测到 Termux", subtitle = "可使用内置运行，或安装后返回此页检查。", trailing = { StateChip("待检查", StatusTone.Waiting) })
                    !status.serviceAvailable -> ListRow(title = "Termux 命令服务不可用", subtitle = "请安装提供 RUN_COMMAND 服务的 Termux 版本。", trailing = { StateChip("不可用", StatusTone.Waiting) })
                    else -> ListRow(title = "需要授权", subtitle = "请按 Android 系统提示授予本应用命令权限。", onClick = onRequestCommandPermission, trailing = { TrailingChevron() })
                }
                if (status.installed && !status.commandPermissionGranted) {
                    RowDivider()
                    ListRow(title = "打开系统权限页面", subtitle = "检查本应用的 Termux 命令授权。", onClick = onOpenAppPermissions, trailing = { TrailingChevron() })
                }
                if (status.installed && status.commandPermissionGranted) {
                    RowDivider()
                    ListRow(title = "打开 Termux", subtitle = "检查 Termux 是否允许受控的外部应用调用。", onClick = onOpenTermux, trailing = { TrailingChevron() })
                }
            }
        }

        if (termuxTaskWaitLabel(businessTasks).isNotBlank()) {
            ListGroup {
                ListRow(title = "停止等待", subtitle = "只停止本页等待回执；Termux 中的宿主任务继续运行。", onClick = onStopWaiting)
            }
        }
        SectionHeader("任务记录")
        ListGroup {
            ListRow(title = "刷新任务记录", subtitle = "已记录 ${businessTasks.size} 项任务。", onClick = onRefreshTasks)
            businessTasks.takeLast(8).asReversed().forEach { task ->
                RowDivider()
                ListRow(
                    title = "${termuxTaskStateLabel(task.state)} · ${taskOperationLabel(task.operation)}",
                    subtitle = task.detail,
                    trailing = if (task.state == "submitted" || task.state == "running") ({
                        GlassTextButton(text = "取消宿主任务", onClick = { onCancelBusinessTask(task.id) })
                    }) else null,
                )
            }
        }
        if (BuildConfig.DEBUG) {
            SectionHeader("开发诊断")
            ListGroup {
                ListRow(
                    title = if (proxyStatus.ready) "本机服务已连接" else "本机服务未连接",
                    subtitle = if (status.installed) "${status.versionName ?: "Termux"} · ${proxyStatus.runtime}" else "未检测到 Termux。",
                    trailing = { StateChip(if (proxyStatus.ready) "就绪" else "未连接", if (proxyStatus.ready) StatusTone.Connected else StatusTone.Idle) },
                )
                if (proxyStatus.ready) {
                    RowDivider()
                    ListRow(title = "检查运行环境版本", subtitle = commandText, onClick = { onRunProbe(TermuxHost.Probe.NODE_VERSION) })
                    RowDivider()
                    ListRow(title = "停止本机管理服务", subtitle = "不会停止酒馆进程。", onClick = onStopProxy)
                } else {
                    RowDivider()
                    ListRow(title = "连接本机管理服务", subtitle = "只在应用专用目录启动受控服务。", onClick = if (status.commandPermissionGranted) onEnsureProxy else null)
                }
                if (tavernStatus.installPath.isNotBlank()) {
                    RowDivider()
                    ListRow(title = "隔离实例路径", subtitle = tavernStatus.installPath)
                    RowDivider()
                    ListRow(title = "独立资料与配置", subtitle = "${tavernStatus.dataRoot}\n${tavernStatus.logPath}\n端口 ${tavernStatus.port}")
                    RowDivider()
                    ListRow(
                        title = "进程与服务核验",
                        subtitle = "${if (tavernStatus.processId != null) "PID ${tavernStatus.processId} · 启动代次 ${tavernStatus.processStartTicks}" else "无已核验进程"}\nHTTP ${if (tavernStatus.httpReady) "就绪" else "未就绪"} · 用户意图 ${if (tavernStatus.desiredState == "running") "运行" else "停止"}",
                    )
                }
                if (tavernLogs.isNotEmpty()) {
                    RowDivider()
                    ListRow(title = "最近服务日志", subtitle = tavernLogs.takeLast(12).joinToString("\n"))
                }
            }
        }
        if (BuildConfig.APPLICATION_ID.endsWith(".layoutqa")) {
            ListGroup { ListRow(title = "验证受限环境回执", subtitle = "仅读取 Node.js 版本。", onClick = onSubmitRuntimeInspection) }
        }
        Spacer(Modifier.height(8.dp))
    }
}

private fun tavernStatusLabel(status: TermuxTavernStatus): String = when (status.state) {
    "environment_unavailable" -> "运行环境暂不可用"
    "ready" -> "酒馆正在运行"
    "starting" -> "酒馆正在启动"
    "not_prepared" -> "尚未准备专用酒馆"
    else -> if (status.managed) "酒馆已停止" else "尚未接管酒馆"
}

private fun tavernStatusChip(status: TermuxTavernStatus): String = when (status.state) {
    "environment_unavailable" -> "待检查"
    "ready" -> "运行中"
    "starting" -> "启动中"
    "not_prepared" -> "未准备"
    else -> "已停止"
}

private fun tavernStatusTone(status: TermuxTavernStatus): StatusTone = when (status.state) {
    "ready" -> StatusTone.Connected
    "starting" -> StatusTone.Waiting
    else -> StatusTone.Idle
}

private fun termuxTaskWaitLabel(tasks: List<TermuxBusinessTask>): String =
    tasks.lastOrNull { it.state == "submitted" || it.state == "running" }?.id.orEmpty()

private fun termuxTaskStateLabel(state: String): String = when (state) {
    "submitted" -> "已提交"
    "running" -> "正在运行"
    "succeeded" -> "已完成"
    "failed" -> "失败"
    "cancelled" -> "已取消"
    "waiting_recovery" -> "等待核对"
    else -> "状态未知"
}

private fun taskOperationLabel(operation: String): String = when (operation) {
    "runtime.inspect" -> "检查运行环境"
    "tavern.prepare" -> "准备专用酒馆"
    "tavern.start" -> "启动酒馆"
    "tavern.stop" -> "停止酒馆"
    "tavern.status" -> "检查酒馆状态"
    "tavern.logs" -> "读取酒馆日志"
    else -> "运行任务"
}

@Composable
fun HelpSettingsPage(
    developerModeEnabled: Boolean,
    onDeveloperModeChange: (Boolean) -> Unit,
    onBack: () -> Unit,
    onDiagnostics: () -> Unit,
) {
    var versionTapCount by androidx.compose.runtime.remember { androidx.compose.runtime.mutableIntStateOf(0) }
    val remaining = (7 - versionTapCount).coerceAtLeast(0)

    GlassScaffold(title = "关于", onBack = onBack) {
        ListGroup {
            ListRow(
                title = "ST-Sync",
                subtitle = when {
                    developerModeEnabled -> "版本 ${BuildConfig.VERSION_NAME}"
                    versionTapCount in 4..6 -> "版本 ${BuildConfig.VERSION_NAME} · 再点 $remaining 次开启开发者选项"
                    else -> "版本 ${BuildConfig.VERSION_NAME}"
                },
                onClick = {
                    if (!developerModeEnabled) {
                        val next = versionTapCount + 1
                        if (next >= 7) {
                            versionTapCount = 0
                            onDeveloperModeChange(true)
                        } else {
                            versionTapCount = next
                        }
                    }
                },
            )
        }

        if (developerModeEnabled) {
            SectionHeader("开发者选项")
            ListGroup {
                ListRow(
                    title = "开发诊断",
                    onClick = onDiagnostics,
                    trailing = { TrailingChevron() },
                )
                RowDivider()
                ListRow(
                    title = "关闭开发者选项",
                    onClick = {
                        versionTapCount = 0
                        onDeveloperModeChange(false)
                    },
                )
            }
        }
    }
}
