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

@Composable
fun SettingsHomePage(
    material: UiMaterial,
    onOpen: (String) -> Unit,
) {
    val palette = LocalGlassPalette.current
    val fontScale = LocalDensity.current.fontScale
    val materialName = if (material == UiMaterial.Glass) "液态玻璃" else "经典实色"

    GlassScaffold(title = "设置") {
        SectionHeader("外观")
        ListGroup {
            ListRow(
                title = "界面材质",
                subtitle = materialName,
                onClick = { onOpen("appearance") },
                trailing = { TrailingChevron() },
            )
        }

        SectionHeader("辅助功能")
        ListGroup {
            ListRow(
                title = "文字与动态效果",
                subtitle = "系统字号 ${(fontScale * 100).toInt()}% · 跟随系统辅助功能设置",
                onClick = { onOpen("accessibility") },
                trailing = { TrailingChevron() },
            )
        }

        SectionHeader("运行环境")
        ListGroup {
            ListRow(
                title = "Termux 与酒馆状态",
                subtitle = "查看安装、授权、命令入口和运行状态",
                onClick = { onOpen("runtime") },
                trailing = { TrailingChevron() },
            )
        }

        SectionHeader("帮助与关于")
        ListGroup {
            ListRow(
                title = "帮助与关于",
                subtitle = "应用版本、文件暂存说明和开发诊断入口",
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
    businessTasks: List<TermuxBusinessTask>,
    onRefresh: () -> Unit,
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
    LaunchedEffect(proxyStatus.ready) {
        if (proxyStatus.ready) onRefreshTasks()
    }
    GlassScaffold(
        title = "运行环境",
        onBack = onBack,
        actions = { GlassTextButton(text = "重新检查", onClick = onRefresh) },
    ) {
        SectionHeader("Termux")
        ListGroup {
            ListRow(
                title = "安装状态",
                subtitle = if (status.installed) "已安装" + (status.versionName?.let { " · 版本 $it" } ?: "") else "未安装",
                trailing = { StateChip(if (status.installed) "已安装" else "未安装", if (status.installed) StatusTone.Connected else StatusTone.Idle) },
            )
            RowDivider()
            ListRow(
                title = "命令权限",
                subtitle = if (status.commandPermissionGranted) "已授予 ST-Sync 调用权限" else "尚未授予 ST-Sync 调用权限",
                trailing = {
                    StateChip(
                        if (status.commandPermissionGranted) "已授予" else "未授予",
                        if (status.commandPermissionGranted) StatusTone.Connected else StatusTone.Waiting,
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "命令入口",
                subtitle = if (status.serviceAvailable) "已发现 Termux 命令服务" else "当前没有可用的命令服务",
                trailing = {
                    StateChip(
                        if (status.serviceAvailable) "可用" else "不可用",
                        if (status.serviceAvailable) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
            if (status.canRequestAuthorization) {
                RowDivider()
                ListRow(
                    title = "请求 Termux 命令权限",
                    subtitle = "由 Android 系统显示授权确认。",
                    onClick = onRequestCommandPermission,
                    trailing = { TrailingChevron() },
                )
            }
        }
        Text(
            text = when {
                !status.installed -> "下一步：安装 Termux 后重新检查。"
                !status.serviceAvailable -> "下一步：安装提供受支持命令服务的 Termux 版本。"
                !status.commandPermissionGranted -> "下一步：在系统应用权限页面授予 ST-Sync 命令权限。"
                else -> "命令权限已就绪。代理可按需启动；酒馆运行管理尚未接入。"
            },
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
            modifier = Modifier.padding(horizontal = 16.dp),
        )

        SectionHeader("外部应用调用")
        ListGroup {
            ListRow(
                title = "在 Termux 中允许外部调用",
                subtitle = "打开 Termux 后，在设置文件中启用 allow-external-apps。ST-Sync 不会修改此设置。",
                onClick = onOpenTermux,
                trailing = { TrailingChevron() },
            )
        }
        Text(
            text = "完成设置后，可发送一个只输出固定文本的短命令检查参数与回执。命令位于 Termux 私有目录，不读取用户文件。",
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
            modifier = Modifier.padding(horizontal = 16.dp),
        )
        ListGroup {
            ListRow(
                title = "验证中文参数与成功回执",
                subtitle = "使用 Termux printf 接收固定中文文本和独立参数。",
                onClick = if (status.installed && status.serviceAvailable && status.commandPermissionGranted) {
                    { onRunProbe(TermuxHost.Probe.RECEIPT) }
                } else null,
                trailing = { StateChip(if (status.commandPermissionGranted) "可提交" else "未授权", if (status.commandPermissionGranted) StatusTone.Connected else StatusTone.Idle) },
            )
            if (status.commandPermissionGranted) {
                RowDivider()
                ListRow(
                    title = "准备中文测试路径",
                    subtitle = "只在 Termux 专用测试目录创建子目录。",
                    onClick = { onRunProbe(TermuxHost.Probe.PREPARE_PATH) },
                )
                RowDivider()
                ListRow(
                    title = "验证非零退出状态",
                    subtitle = "执行固定的 false 命令并读取退出状态。",
                    onClick = { onRunProbe(TermuxHost.Probe.NONZERO) },
                )
                RowDivider()
                ListRow(
                    title = "验证命令启动错误",
                    subtitle = "请求一个固定的不存在入口并显示 Termux 返回原因。",
                    onClick = { onRunProbe(TermuxHost.Probe.MISSING_EXECUTABLE) },
                )
                RowDivider()
                ListRow(
                    title = "验证超时与取消等待",
                    subtitle = "超时测试进程由 Termux 在 3 秒后自行结束。",
                    onClick = { onRunProbe(TermuxHost.Probe.BOUNDED_TIMEOUT) },
                )
                RowDivider()
                ListRow(
                    title = "检查 Node.js",
                    subtitle = "读取 Termux 中 Node.js 的版本，不启动酒馆。",
                    onClick = { onRunProbe(TermuxHost.Probe.NODE_VERSION) },
                )
                RowDivider()
                ListRow(
                    title = "检查 Git",
                    subtitle = "读取 Termux 中 Git 的版本。",
                    onClick = { onRunProbe(TermuxHost.Probe.GIT_VERSION) },
                )
                RowDivider()
                ListRow(
                    title = "检查 npm",
                    subtitle = "读取 Termux 中 npm 的版本。",
                    onClick = { onRunProbe(TermuxHost.Probe.NPM_VERSION) },
                )
                RowDivider()
                ListRow(
                    title = "停止等待回执",
                    subtitle = "仅取消本机等待；受限测试命令仍会自行结束。",
                    onClick = onCancelProbe,
                )
            }
            if (!status.commandPermissionGranted && status.installed) {
                RowDivider()
                ListRow(
                    title = "打开系统权限页面",
                    subtitle = "检查或撤销 ST-Sync 的 Termux 命令权限。",
                    onClick = onOpenAppPermissions,
                    trailing = { TrailingChevron() },
                )
            }
        }
        Text(
            text = "最近回执：$commandText",
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
            modifier = Modifier.padding(horizontal = 16.dp),
        )

        SectionHeader("本机代理")
        ListGroup {
            ListRow(
                title = if (proxyStatus.ready) "代理已就绪" else "代理尚未就绪",
                subtitle = proxyStatus.message,
                trailing = {
                    StateChip(
                        if (proxyStatus.ready) "已连接" else "未连接",
                        if (proxyStatus.ready) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
            if (proxyStatus.ready) {
                RowDivider()
                ListRow(
                    title = "当前能力",
                    subtitle = "检查运行环境、认证关闭代理。",
                )
                RowDivider()
                ListRow(
                    title = "停止本机代理",
                    subtitle = "通过认证的本机操作结束该代理进程。",
                    onClick = onStopProxy,
                )
            }
            RowDivider()
            ListRow(
                title = if (proxyStatus.ready) "重新检查代理" else "启动或复用本机代理",
                subtitle = "只在 Termux 私有工作目录运行固定代理服务。",
                onClick = if (status.installed && status.serviceAvailable && status.commandPermissionGranted) onEnsureProxy else null,
            )
            if (BuildConfig.APPLICATION_ID.endsWith(".layoutqa")) {
                RowDivider()
                ListRow(
                    title = "读取专用代理日志",
                    subtitle = "只读取 layoutQa 专用目录中的受限日志。",
                    onClick = if (status.installed && status.serviceAvailable && status.commandPermissionGranted) {
                        { onRunProbe(TermuxHost.Probe.PROXY_LOG) }
                    } else null,
                )
                RowDivider()
                ListRow(
                    title = "核验代理文件权限",
                    subtitle = "仅读取 layoutQa 专用目录的 Unix 访问权限。",
                    onClick = if (status.installed && status.serviceAvailable && status.commandPermissionGranted) {
                        { onRunProbe(TermuxHost.Probe.PROXY_PERMISSIONS) }
                    } else null,
                )
            }
        }

        SectionHeader("酒馆运行状态")
        ListGroup {
            ListRow(
                title = "未检测",
                subtitle = "当前应用没有读取或启动酒馆进程的运行接口。文件暂存不能表示酒馆已运行或同步完成。",
                trailing = { StateChip("未接入", StatusTone.Idle) },
            )
        }
        if (BuildConfig.APPLICATION_ID.endsWith(".layoutqa")) {
            SectionHeader("宿主任务")
            ListGroup {
                ListRow(
                    title = "提交运行环境检查",
                    subtitle = "提交后由 Termux 返回独立任务回执。",
                    onClick = if (proxyStatus.ready) onSubmitRuntimeInspection else null,
                )
                RowDivider()
                ListRow(
                    title = "刷新任务记录",
                    subtitle = if (businessTasks.isEmpty()) "当前没有可显示的任务记录。" else "已记录 ${businessTasks.size} 项任务。",
                    onClick = if (proxyStatus.ready) onRefreshTasks else null,
                )
                businessTasks.forEach { task ->
                    RowDivider()
                    ListRow(
                        title = "${termuxTaskStateLabel(task.state)} · ${taskOperationLabel(task.operation)}",
                        subtitle = task.detail + if (task.nodeVersion.isNotEmpty()) "\nNode.js ${task.nodeVersion}" else "",
                        trailing = if (task.state == "submitted") ({
                            GlassTextButton(text = "取消任务", onClick = { onCancelBusinessTask(task.id) })
                        }) else null,
                    )
                }
            }
        }
        Spacer(Modifier.height(8.dp))
    }
}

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
