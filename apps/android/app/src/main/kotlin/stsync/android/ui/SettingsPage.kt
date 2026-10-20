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
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.dp
import stsync.android.BuildConfig
import stsync.android.TermuxHost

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
    onRefresh: () -> Unit,
    onOpenAppPermissions: () -> Unit,
    onBack: () -> Unit,
) {
    val palette = LocalGlassPalette.current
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
                    title = "打开 ST-Sync 应用权限",
                    subtitle = "在 Android 系统页面授予 Termux 命令权限。",
                    onClick = onOpenAppPermissions,
                    trailing = { TrailingChevron() },
                )
            }
        }
        Text(
            text = when {
                !status.installed -> "下一步：安装 Termux 后重新检查。"
                !status.serviceAvailable -> "下一步：安装提供受支持命令服务的 Termux 版本。"
                !status.commandPermissionGranted -> "下一步：在系统应用权限页面授予 ST-Sync 命令权限。"
                else -> "Termux 外部调用设置、命令回执与酒馆启停尚未验证。"
            },
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
            modifier = Modifier.padding(horizontal = 16.dp),
        )

        SectionHeader("酒馆运行状态")
        ListGroup {
            ListRow(
                title = "未检测",
                subtitle = "当前应用没有读取或启动酒馆进程的运行接口。文件暂存不能表示酒馆已运行或同步完成。",
                trailing = { StateChip("未接入", StatusTone.Idle) },
            )
        }
        Spacer(Modifier.height(8.dp))
    }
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
