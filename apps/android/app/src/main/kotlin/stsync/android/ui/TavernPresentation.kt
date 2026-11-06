package stsync.android.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp

internal enum class SetupGlyph { Download, Folder, Tavern }

/** A small, decorative line icon. The adjacent label owns the accessible name. */
@Composable
internal fun SetupLineIcon(glyph: SetupGlyph, modifier: Modifier = Modifier) {
    val color = LocalGlassPalette.current.accent
    Canvas(modifier.size(24.dp)) {
        val u = size.minDimension
        val stroke = u * .075f
        when (glyph) {
            SetupGlyph.Download -> {
                drawLine(color, Offset(u * .5f, u * .16f), Offset(u * .5f, u * .65f), stroke)
                drawLine(color, Offset(u * .29f, u * .45f), Offset(u * .5f, u * .66f), stroke)
                drawLine(color, Offset(u * .71f, u * .45f), Offset(u * .5f, u * .66f), stroke)
                drawLine(color, Offset(u * .18f, u * .73f), Offset(u * .18f, u * .86f), stroke)
                drawLine(color, Offset(u * .18f, u * .86f), Offset(u * .82f, u * .86f), stroke)
                drawLine(color, Offset(u * .82f, u * .73f), Offset(u * .82f, u * .86f), stroke)
            }
            SetupGlyph.Folder -> {
                drawRoundRect(color, Offset(u * .12f, u * .32f), Size(u * .76f, u * .49f), CornerRadius(u * .06f), style = Stroke(stroke))
                drawLine(color, Offset(u * .14f, u * .32f), Offset(u * .14f, u * .2f), stroke)
                drawLine(color, Offset(u * .14f, u * .2f), Offset(u * .42f, u * .2f), stroke)
                drawLine(color, Offset(u * .42f, u * .2f), Offset(u * .55f, u * .32f), stroke)
            }
            SetupGlyph.Tavern -> {
                drawRoundRect(color, Offset(u * .18f, u * .18f), Size(u * .64f, u * .65f), CornerRadius(u * .06f), style = Stroke(stroke))
                drawLine(color, Offset(u * .18f, u * .4f), Offset(u * .82f, u * .4f), stroke)
                drawLine(color, Offset(u * .5f, u * .4f), Offset(u * .5f, u * .83f), stroke)
            }
        }
    }
}

@Composable
internal fun SetupChoice(
    title: String,
    description: String,
    glyph: SetupGlyph,
    enabled: Boolean,
    onClick: () -> Unit,
    recommended: Boolean = false,
) {
    val palette = LocalGlassPalette.current
    val shape = RoundedCornerShape(18.dp)
    Row(
        Modifier.fillMaxWidth().clip(shape)
            .background(if (recommended) palette.accent.copy(alpha = .06f) else palette.solidSurface)
            .border(1.dp, if (recommended) palette.accent.copy(alpha = .28f) else palette.hairline, shape)
            .clickable(enabled = enabled, role = Role.Button, onClickLabel = title, onClick = onClick)
            .heightIn(min = 88.dp).padding(16.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        SetupLineIcon(glyph)
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(5.dp)) {
            if (recommended) Text("推荐首次使用", style = MaterialTheme.typography.labelSmall, color = palette.accent)
            Text(title, style = MaterialTheme.typography.titleMedium, color = palette.textPrimary)
            Text(description, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
        }
        TrailingChevron()
    }
}

/** Facts remain fully wrap-capable; a long path must never squeeze a control. */
@Composable
internal fun SetupFact(label: String, value: String, modifier: Modifier = Modifier) {
    val palette = LocalGlassPalette.current
    Column(modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(label, style = MaterialTheme.typography.labelMedium, color = palette.textSecondary)
        Text(value, style = MaterialTheme.typography.bodyLarge, color = palette.textPrimary)
    }
}

@Composable
internal fun SetupNotice(title: String, detail: String, warning: Boolean = false, modifier: Modifier = Modifier) {
    val palette = LocalGlassPalette.current
    val tint = if (warning) palette.warning else palette.textSecondary
    Column(
        modifier.fillMaxWidth().background(tint.copy(alpha = .06f), RoundedCornerShape(12.dp)).padding(14.dp),
        verticalArrangement = Arrangement.spacedBy(5.dp),
    ) {
        Text(title, style = MaterialTheme.typography.labelLarge, color = if (warning) palette.warning else palette.textPrimary)
        Text(detail, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
    }
}

@Composable
internal fun SetupDetails(title: String, content: @Composable ColumnScope.() -> Unit) {
    var expanded by rememberSaveable { mutableStateOf(false) }
    val palette = LocalGlassPalette.current
    Column(Modifier.fillMaxWidth()) {
        TextButton(
            onClick = { expanded = !expanded },
            modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp).testTag("setup-details")
                .semantics { stateDescription = if (expanded) "已展开" else "已收起" },
        ) {
            Text(if (expanded) "收起详情" else title, Modifier.weight(1f), color = palette.accent)
            Text(if (expanded) "−" else "+", color = palette.accent)
        }
        if (expanded) Column(
            Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 8.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp), content = content,
        )
    }
}

/** Kept beside file selection, before any potentially large file list. */
@Composable
internal fun ReceiveSelectionActions(
    selectedCount: Int,
    stagedCount: Int,
    receiving: Boolean,
    canRetry: Boolean,
    enabled: Boolean,
    onReceive: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    Column(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Text("已选 $selectedCount 项", style = MaterialTheme.typography.titleSmall, color = palette.textPrimary)
        Text(if (stagedCount > 0) "已校验暂存 $stagedCount 项" else "选择要接收的文件",
            style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
        GlassPrimaryButton(
            text = when { receiving -> "正在接收"; canRetry -> "重试失败项"; else -> "接收" },
            enabled = enabled && !receiving,
            onClick = onReceive,
            modifier = Modifier.fillMaxWidth(),
        )
    }
}

/** One status area, one primary action; controls do not infer runtime success. */
@Composable
internal fun TavernHomeSummary(
    status: String,
    managed: Boolean,
    version: String,
    source: String,
    action: String,
    enabled: Boolean,
    onAction: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    Column(
        Modifier.fillMaxWidth().background(palette.solidSurface, RoundedCornerShape(20.dp))
            .border(1.dp, palette.hairline, RoundedCornerShape(20.dp)).padding(20.dp).testTag("tavern-home-summary"),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            Box(Modifier.size(40.dp).background(palette.accent.copy(alpha = .09f), RoundedCornerShape(12.dp)), contentAlignment = Alignment.Center) {
                SetupLineIcon(SetupGlyph.Tavern)
            }
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                Text(status, style = MaterialTheme.typography.titleLarge, color = palette.textPrimary,
                    modifier = Modifier.semantics { heading() })
                if (managed) Text(listOf(version.takeIf { it.isNotBlank() }?.let { "版本 $it" }, source.takeIf { it.isNotBlank() }).filterNotNull().joinToString(" · "),
                    style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
            }
        }
        if (!managed) Text("从网络获取，或导入已有酒馆目录。原文件会保留。",
            style = MaterialTheme.typography.bodyMedium, color = palette.textSecondary)
        Spacer(Modifier.height(2.dp))
        GlassPrimaryButton(action, onAction, enabled = enabled, modifier = Modifier.fillMaxWidth())
    }
}

/** An unavailable capability is information, never a disabled imitation form. */
@Composable
internal fun ComputerInitializationOverview(
    connection: String,
    capabilityDetail: String,
    showJobs: Boolean,
    onOpenDevices: () -> Unit,
    onToggleJobs: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    SetupNotice("完整初始化暂不可用", "当前手机的正式初始化尚未开放。连接电脑不会自动传输或安装，也不会使用旧版逐文件接收代替。",
        modifier = Modifier.testTag("computer-initialization-unavailable"))
    SetupFact("当前电脑连接", connection)
    Text(capabilityDetail, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
    GlassTextButton("管理电脑连接", onOpenDevices)
    SetupFact("当前运行位置", "手机应用专属目录")
    Text("自选外部运行目录尚不支持。文件夹授权不能替代运行权限，普通文件接收也不能完成实例初始化。",
        style = MaterialTheme.typography.bodyMedium, color = palette.textSecondary)
    SetupDetails("了解迁移范围") {
        SetupFact("程序与依赖", "应识别完整酒馆实例，再为手机准备依赖；电脑端依赖不能直接复用。")
        SetupFact("资料与扩展", "角色、聊天、世界书、预设及关联文件需整体核对，插件另行检查手机兼容性。")
        SetupFact("确认范围", "开放后需先展示实例、容量和迁移内容；真实覆盖风险、无法识别的资料或不确定冲突才请求确认。当前不会提交任务。")
    }
    GlassSecondaryButton(if (showJobs) "收起作业核对" else "查看已有作业与恢复状态", onToggleJobs,
        modifier = Modifier.fillMaxWidth())
}
