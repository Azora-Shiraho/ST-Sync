package stsync.android.ui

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
import stsync.android.TermuxHost

// Preferences: material choice, accessibility notes and the diagnostics entry.
@Composable
fun SettingsPage(
    material: UiMaterial,
    onMaterialChange: (UiMaterial) -> Unit,
    onDiagnostics: () -> Unit,
    termuxStatus: TermuxHost.Status,
    onRefreshTermux: () -> Unit,
    onOpenAppPermissions: () -> Unit,
    onBack: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    val fontScale = LocalDensity.current.fontScale
    val reducedMotion = LocalReducedMotion.current
    val currentLabel = if (material == UiMaterial.Glass) "液态玻璃" else "经典实色"
    GlassScaffold(title = "设置", onBack = onBack) {
        SectionHeader("外观")
        SectionCaption("界面材质")
        ListGroup {
            ListRow(
                title = "经典实色",
                subtitle = "实色界面，不使用模糊与渐变。",
                onClick = { onMaterialChange(UiMaterial.Classic) },
                trailing = {
                    RadioButton(
                        selected = material == UiMaterial.Classic,
                        onClick = { onMaterialChange(UiMaterial.Classic) },
                        colors = RadioButtonDefaults.colors(
                            selectedColor = palette.accent,
                            unselectedColor = palette.textSecondary,
                        ),
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "液态玻璃",
                subtitle = "实验性：半透明材质、柔和背景与高光边。",
                onClick = { onMaterialChange(UiMaterial.Glass) },
                trailing = {
                    RadioButton(
                        selected = material == UiMaterial.Glass,
                        onClick = { onMaterialChange(UiMaterial.Glass) },
                        colors = RadioButtonDefaults.colors(
                            selectedColor = palette.accent,
                            unselectedColor = palette.textSecondary,
                        ),
                    )
                },
            )
        }
        Text(
            text = "当前材质：" + currentLabel + "。重启后保持当前选择。",
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
            modifier = Modifier.padding(horizontal = 4.dp),
        )

        SectionHeader("Termux 运行环境", "重新检查", onRefreshTermux)
        ListGroup {
            ListRow(
                title = termuxStatus.title,
                subtitle = termuxStatus.description +
                    (termuxStatus.versionName?.let { "\n版本 $it" } ?: ""),
            )
            if (termuxStatus.canRequestAuthorization) {
                RowDivider()
                ListRow(
                    title = "打开 ST-Sync 应用信息",
                    subtitle = "在系统页面检查并授予 Termux 命令权限。",
                    onClick = onOpenAppPermissions,
                    trailing = { TrailingChevron() },
                )
            }
        }
        SectionCaption(
            "首次使用还需在 Termux 中允许外部应用调用。检查过程只读取安装、命令服务和权限状态，不会向 Termux 发送命令。",
        )

        SectionHeader("辅助功能")
        ListGroup {
            ListRow(
                title = "系统字体大小",
                subtitle = "跟随系统设置，界面文字随系统缩放并可滚动。",
                trailing = {
                    Text(
                        text = (fontScale * 100).toInt().toString() + "%",
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textSecondary,
                    )
                },
            )
            RowDivider()
            ListRow(
                title = "减少动态效果",
                subtitle = if (reducedMotion) {
                    "已开启：材质入场使用静态变化或短淡入。"
                } else {
                    "跟随系统设置；开启后使用静态变化或短淡入。"
                },
            )
            RowDivider()
            ListRow(
                title = "深浅色与对比度",
                subtitle = "跟随系统深浅色设置，文字保持足够对比度。",
            )
        }

        SectionHeader("开发诊断")
        ListGroup {
            ListRow(
                title = "开发诊断",
                subtitle = "完整指纹、端口、能力、原始错误与样本核对。",
                onClick = onDiagnostics,
                trailing = { TrailingChevron() },
            )
        }
        Spacer(Modifier.height(8.dp))
    }
}
