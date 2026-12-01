package stsync.android.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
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
    material: UiMaterial,
    onOpen: (String) -> Unit,
) {
    val palette = LocalGlassPalette.current
    val fontScale = LocalDensity.current.fontScale
    val materialName = if (material == UiMaterial.Glass) "液态玻璃" else "经典实色"

    GlassScaffold(title = "设置") {
        SectionHeader("外观与显示")
        ListGroup {
            ListRow(
                title = "界面材质",
                subtitle = "$materialName · 暖米白 / 深靛蓝主题",
                onClick = { onOpen("appearance") },
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "文字与动态效果",
                subtitle = "系统字号 ${(fontScale * 100).toInt()}% · 跟随系统辅助功能",
                onClick = { onOpen("accessibility") },
                trailing = { TrailingChevron() },
            )
        }

        SectionHeader("高级与维护")
        ListGroup {
            ListRow(
                title = "任务与活动记录",
                subtitle = "查看同步任务进度、失败原因与历史记录",
                onClick = { onOpen("activity") },
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "内置酒馆管理",
                subtitle = "版本更新、导入来源与恢复点",
                onClick = { onOpen("embedded") },
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "Termux 可选运行",
                subtitle = "面向高阶用户的可选宿主方式",
                onClick = { onOpen("runtime") },
                trailing = { TrailingChevron() },
            )
        }

        SectionHeader("帮助与关于")
        ListGroup {
            ListRow(
                title = "帮助与开发诊断",
                subtitle = "应用版本、使用说明与诊断工具",
                onClick = { onOpen("help") },
                trailing = { TrailingChevron() },
            )
        }
        Spacer(Modifier.height(8.dp))
    }
}

@Composable
fun AppearanceSettingsPage(
    material: UiMaterial,
    onMaterialChange: (UiMaterial) -> Unit,
    onBack: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    val materialName = if (material == UiMaterial.Glass) "液态玻璃" else "经典实色"
    GlassScaffold(title = "外观", onBack = onBack) {
        SectionHeader("界面材质")
        ListGroup {
            ListRow(
                title = "经典实色",
                subtitle = "内容使用清晰的不透明表面。",
                onClick = { onMaterialChange(UiMaterial.Classic) },
                trailing = {
                    RadioButton(
                        selected = material == UiMaterial.Classic,
                        onClick = { onMaterialChange(UiMaterial.Classic) },
                        colors = RadioButtonDefaults.colors(selectedColor = palette.accent),
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "液态玻璃",
                subtitle = "实验材质，用于导航与临时控制层。",
                onClick = { onMaterialChange(UiMaterial.Glass) },
                trailing = {
                    RadioButton(
                        selected = material == UiMaterial.Glass,
                        onClick = { onMaterialChange(UiMaterial.Glass) },
                        colors = RadioButtonDefaults.colors(selectedColor = palette.accent),
                    )
                },
            )
        }
        Text(
            text = "当前选择：$materialName。选择会保存在本机。",
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
            modifier = Modifier.padding(horizontal = 16.dp),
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
fun HelpSettingsPage(onBack: () -> Unit, onDiagnostics: () -> Unit) {
    val palette = LocalGlassPalette.current
    GlassScaffold(title = "帮助与关于", onBack = onBack) {
        SectionHeader("应用")
        ListGroup {
            ListRow(title = "ST-Sync", subtitle = "版本 ${BuildConfig.VERSION_NAME}")
            RowDivider()
            ListRow(
                title = "文件接收",
                subtitle = "手机接收文件后会保存到隔离暂存区。已校验文件尚未写入酒馆。",
            )
        }

        SectionHeader("开发支持")
        ListGroup {
            ListRow(
                title = "开发诊断",
                subtitle = "查看完整身份、端口、能力和原始错误。",
                onClick = onDiagnostics,
                trailing = { TrailingChevron() },
            )
        }
        Text(
            text = "版本信息来自当前安装包。运行能力以“运行环境”页实际检测到的状态为准。",
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
            modifier = Modifier.padding(horizontal = 16.dp),
        )
    }
}
