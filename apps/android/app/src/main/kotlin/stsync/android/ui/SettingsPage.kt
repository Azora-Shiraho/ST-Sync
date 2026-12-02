package stsync.android.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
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
    val preferences = remember(context) { AppPreferences(context.applicationContext) }
    var showNetworkDialog by remember { mutableStateOf(false) }
    var mirrorDraft by remember { mutableStateOf(preferences.githubMirror) }
    var npmDraft by remember { mutableStateOf(preferences.npmRegistry) }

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
                TextButton(onClick = {
                    preferences.githubMirror = mirrorDraft
                    preferences.npmRegistry = npmDraft.ifBlank { "https://registry.npmjs.org" }
                    showNetworkDialog = false
                }) { Text("保存") }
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
    onBack: () -> Unit,
    onDiagnostics: () -> Unit,
) {
    var versionTapCount by remember { mutableIntStateOf(0) }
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
