package stsync.android.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.RadioButton
import androidx.compose.material3.RadioButtonDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import stsync.android.AppPreferences
import stsync.android.BuildConfig

@Composable
fun SettingsHomePage(
    colorPreset: ColorPreset,
    themeMode: ThemeMode,
    liquidGlassEnabled: Boolean,
    onOpen: (String) -> Unit,
    onOpenSystemPermissions: () -> Unit = {},
    onOpenSystemAccessibility: () -> Unit = {},
) {
    val context = LocalContext.current
    val palette = LocalGlassPalette.current
    val preferences = remember(context) { AppPreferences(context.applicationContext) }
    var showNetworkDialog by remember { mutableStateOf(false) }
    var githubMirror by remember { mutableStateOf(preferences.githubMirror) }
    var mirrorDraft by remember { mutableStateOf(preferences.githubMirror) }
    var npmDraft by remember { mutableStateOf(preferences.npmRegistry) }
    var showTransferLimitDialog by remember { mutableStateOf(false) }
    var transferLimitGb by remember { mutableStateOf(preferences.bootstrapMaxGb) }
    var transferLimitInput by remember { mutableStateOf(if (transferLimitGb > 0) transferLimitGb.toString() else "") }
    var loggingEnabled by remember { mutableStateOf(preferences.loggingEnabled) }
    var fullUnfilteredSync by remember { mutableStateOf(preferences.fullUnfilteredSync) }
    var logLevel by remember { mutableStateOf(preferences.logLevel) }
    var showLogLevelDialog by remember { mutableStateOf(false) }

    val appearanceSummary = buildString {
        append(colorPreset.label)
        append("  ")
        append(themeMode.label)
        if (liquidGlassEnabled) append("  液态玻璃")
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
                subtitle = if (githubMirror.isBlank()) "官方源" else githubMirror,
                onClick = {
                    githubMirror = preferences.githubMirror
                    mirrorDraft = githubMirror
                    npmDraft = preferences.npmRegistry
                    showNetworkDialog = true
                },
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "传输上限",
                subtitle = if (transferLimitGb <= 0) "自动（按手机可用空间）" else "$transferLimitGb GB",
                onClick = {
                    transferLimitInput = if (transferLimitGb > 0) transferLimitGb.toString() else ""
                    showTransferLimitDialog = true
                },
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "无排除完整同步",
                onClick = {
                    fullUnfilteredSync = !fullUnfilteredSync
                    preferences.fullUnfilteredSync = fullUnfilteredSync
                },
                trailing = {
                    Switch(
                        checked = fullUnfilteredSync,
                        onCheckedChange = { enabled ->
                            fullUnfilteredSync = enabled
                            preferences.fullUnfilteredSync = enabled
                        },
                        colors = SwitchDefaults.colors(checkedTrackColor = palette.accent),
                    )
                },
            )
        }

        SectionHeader("记录与日志")
        ListGroup {
            ListRow(
                title = "安装记录",
                onClick = { onOpen("install_history") },
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "运行记录",
                onClick = { onOpen("runtime_history") },
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "记录日志",
                onClick = {
                    loggingEnabled = !loggingEnabled
                    preferences.loggingEnabled = loggingEnabled
                },
                trailing = {
                    Switch(
                        checked = loggingEnabled,
                        onCheckedChange = { enabled ->
                            loggingEnabled = enabled
                            preferences.loggingEnabled = enabled
                        },
                        colors = SwitchDefaults.colors(checkedTrackColor = palette.accent),
                    )
                },
            )
            if (loggingEnabled) {
                RowDivider()
                val logLevelLabel = when (logLevel) {
                    AppPreferences.LOG_LEVEL_WARNING -> "警告与错误"
                    AppPreferences.LOG_LEVEL_INFO -> "全部运行信息"
                    else -> "仅错误"
                }
                ListRow(
                    title = "日志级别",
                    subtitle = logLevelLabel,
                    onClick = { showLogLevelDialog = true },
                    trailing = { TrailingChevron() },
                )
            }
        }

        SectionHeader("系统")
        ListGroup {
            ListRow(
                title = "应用权限",
                onClick = onOpenSystemPermissions,
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "辅助功能",
                onClick = onOpenSystemAccessibility,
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

    if (showLogLevelDialog) {
        AlertDialog(
            onDismissRequest = { showLogLevelDialog = false },
            title = { Text("日志级别") },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    listOf(
                        Triple(AppPreferences.LOG_LEVEL_ERROR, "仅错误（默认）", "只记录异常和失败信息"),
                        Triple(AppPreferences.LOG_LEVEL_WARNING, "警告与错误", "额外记录需要注意的警告"),
                        Triple(AppPreferences.LOG_LEVEL_INFO, "全部运行信息", "记录完整的运行与同步过程"),
                    ).forEach { (level, title, desc) ->
                        Row(
                            verticalAlignment = Alignment.CenterVertically,
                            modifier = Modifier
                                .fillMaxWidth()
                                .clickable {
                                    logLevel = level
                                    preferences.logLevel = level
                                    showLogLevelDialog = false
                                }
                                .padding(vertical = 8.dp),
                        ) {
                            RadioButton(
                                selected = logLevel == level,
                                onClick = {
                                    logLevel = level
                                    preferences.logLevel = level
                                    showLogLevelDialog = false
                                },
                                colors = RadioButtonDefaults.colors(selectedColor = palette.accent),
                            )
                            Column(modifier = Modifier.padding(start = 8.dp)) {
                                Text(title, style = MaterialTheme.typography.bodyLarge, color = palette.textPrimary)
                                Text(desc, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                            }
                        }
                    }
                }
            },
            confirmButton = {
                TextButton(onClick = { showLogLevelDialog = false }) { Text("关闭") }
            },
        )
    }

    if (showTransferLimitDialog) {
        AlertDialog(
            onDismissRequest = { showTransferLimitDialog = false },
            title = { Text("最大传输限制") },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    OutlinedTextField(
                        value = transferLimitInput,
                        onValueChange = { next ->
                            transferLimitInput = next.filter { it.isDigit() }.take(2)
                        },
                        label = { Text("上限（GB，留空自动按可用空间）") },
                        placeholder = { Text("1 ~ 64") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        listOf(0 to "自动", 4 to "4 GB", 8 to "8 GB", 16 to "16 GB", 32 to "32 GB").forEach { (gb, label) ->
                            GlassTextButton(label, onClick = {
                                transferLimitInput = if (gb == 0) "" else gb.toString()
                            })
                        }
                    }
                }
            },
            confirmButton = {
                androidx.compose.material3.Button(
                    onClick = {
                        val parsed = transferLimitInput.toIntOrNull()?.coerceIn(1, 64) ?: 0
                        transferLimitGb = parsed
                        preferences.bootstrapMaxGb = parsed
                        showTransferLimitDialog = false
                    },
                    colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = androidx.compose.ui.graphics.Color.White,
                    ),
                ) { Text("保存") }
            },
            dismissButton = {
                TextButton(onClick = { showTransferLimitDialog = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }

    if (showNetworkDialog) {
        AlertDialog(
            onDismissRequest = { showNetworkDialog = false },
            title = { Text("下载源与镜像") },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    OutlinedTextField(
                        value = mirrorDraft,
                        onValueChange = { mirrorDraft = it },
                        label = { Text("GitHub 镜像（留空用官方源）") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                    OutlinedTextField(
                        value = npmDraft,
                        onValueChange = { npmDraft = it },
                        label = { Text("npm 源") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            },
            confirmButton = {
                androidx.compose.material3.Button(
                    onClick = {
                        githubMirror = mirrorDraft.trim()
                        preferences.githubMirror = githubMirror
                        preferences.npmRegistry = npmDraft.trim()
                        showNetworkDialog = false
                    },
                    colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = Color.White,
                    ),
                ) { Text("保存") }
            },
            dismissButton = {
                TextButton(onClick = { showNetworkDialog = false }) { Text("取消") }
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
    onBack: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    var showThemeDialog by remember { mutableStateOf(false) }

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
                    Switch(
                        checked = liquidGlassEnabled,
                        onCheckedChange = onLiquidGlassChange,
                        colors = SwitchDefaults.colors(
                            checkedThumbColor = palette.switchThumb,
                            checkedTrackColor = palette.switchOnTrack,
                            uncheckedThumbColor = palette.switchThumb,
                            uncheckedTrackColor = palette.switchOffTrack,
                            uncheckedBorderColor = Color.Transparent,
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
                    trailing = if (selected) ({ SelectionCheckmark(palette.accent) }) else null,
                )
            }
        }
    }

    if (showThemeDialog) {
        AlertDialog(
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
                TextButton(onClick = { showThemeDialog = false }) { Text("关闭") }
            },
        )
    }
}

@Composable
fun HelpSettingsPage(
    developerModeEnabled: Boolean,
    onDeveloperModeChange: (Boolean) -> Unit,
    strictLanOnly: Boolean = true,
    onStrictLanOnlyChange: (Boolean) -> Unit = {},
    onBack: () -> Unit,
    onDiagnostics: () -> Unit,
    onDeleteTavernInstance: (() -> String)? = null,
    onDeleteAllSyncFiles: (() -> String)? = null,
) {
    val palette = LocalGlassPalette.current
    var versionTapCount by remember { mutableIntStateOf(0) }
    val remaining = (7 - versionTapCount).coerceAtLeast(0)
    var confirmAction by remember { mutableStateOf<String?>(null) }
    var showStrictLanWarning by remember { mutableStateOf(false) }
    var actionNotice by remember { mutableStateOf("") }

    GlassScaffold(title = "关于", onBack = onBack) {
        ListGroup {
            ListRow(
                title = "ST-Sync",
                subtitle = when {
                    developerModeEnabled -> "版本 ${BuildConfig.VERSION_NAME}"
                    versionTapCount in 4..6 -> "版本 ${BuildConfig.VERSION_NAME}  再点 $remaining 次开启开发者选项"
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

        if (onDeleteTavernInstance != null || onDeleteAllSyncFiles != null) {
            SectionHeader("数据管理")
            ListGroup {
                if (onDeleteTavernInstance != null) {
                    ListRow(
                        title = "删除手机酒馆",
                        subtitle = "移除手机上的酒馆程序与本地资料",
                        danger = true,
                        onClick = { confirmAction = "tavern" },
                    )
                }
                if (onDeleteTavernInstance != null && onDeleteAllSyncFiles != null) {
                    RowDivider()
                }
                if (onDeleteAllSyncFiles != null) {
                    ListRow(
                        title = "清除所有同步文件",
                        subtitle = "删除迁移暂存包、同步缓存与历史记录",
                        danger = true,
                        onClick = { confirmAction = "sync" },
                    )
                }
            }
        }

        if (actionNotice.isNotBlank()) {
            SetupNotice("已完成", actionNotice)
        }

        if (developerModeEnabled) {
            SectionHeader("开发者选项")
            ListGroup {
                ListRow(
                    title = "严格限制仅局域网",
                    onClick = {
                        if (strictLanOnly) showStrictLanWarning = true
                        else onStrictLanOnlyChange(true)
                    },
                    trailing = {
                        androidx.compose.material3.Switch(
                            checked = strictLanOnly,
                            onCheckedChange = { enabled ->
                                if (!enabled && strictLanOnly) showStrictLanWarning = true
                                else onStrictLanOnlyChange(enabled)
                            },
                            colors = SwitchDefaults.colors(checkedTrackColor = palette.accent),
                        )
                    },
                )
                RowDivider()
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

    if (showStrictLanWarning) {
        AlertDialog(
            onDismissRequest = { showStrictLanWarning = false },
            title = { Text("关闭严格局域网限制？") },
            text = {
                Text(
                    "关闭后手机端将允许接受来自非局域网地址（如 VPN 或公网）的同步连接。虽然通道仍受 TLS 证书指纹与配对保护，请仅在信任当前网络环境时关闭此防护。",
                    color = palette.textSecondary,
                )
            },
            confirmButton = {
                androidx.compose.material3.Button(
                    onClick = {
                        showStrictLanWarning = false
                        onStrictLanOnlyChange(false)
                    },
                    colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                        containerColor = palette.danger,
                        contentColor = Color.White,
                    ),
                ) { Text("仍然关闭") }
            },
            dismissButton = {
                TextButton(onClick = { showStrictLanWarning = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }

    confirmAction?.let { action ->
        val isTavern = action == "tavern"
        AlertDialog(
            onDismissRequest = { confirmAction = null },
            title = { Text(if (isTavern) "删除手机酒馆？" else "清除所有同步文件？") },
            text = {
                Text(
                    if (isTavern) "将停止运行中的酒馆并永久删除手机上的酒馆程序、角色卡与配置，无法恢复。"
                    else "将永久删除手机上所有未导入的迁移文件、同步暂存与传输记录，无法恢复。",
                    color = palette.textSecondary,
                )
            },
            confirmButton = {
                androidx.compose.material3.Button(
                    onClick = {
                        confirmAction = null
                        actionNotice = if (isTavern) {
                            onDeleteTavernInstance?.invoke().orEmpty()
                        } else {
                            onDeleteAllSyncFiles?.invoke().orEmpty()
                        }
                    },
                    colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                        containerColor = palette.danger,
                        contentColor = Color.White,
                    ),
                ) { Text("确认删除") }
            },
            dismissButton = {
                TextButton(onClick = { confirmAction = null }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }
}
