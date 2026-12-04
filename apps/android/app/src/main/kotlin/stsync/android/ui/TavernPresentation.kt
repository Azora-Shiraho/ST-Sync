package stsync.android.ui

import androidx.compose.animation.core.animateFloat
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

internal enum class SetupGlyph { Download, Folder, Tavern, Sync, History, Package }

/** A small, decorative line icon backed by the shared cross-platform icon library. */
@Composable
internal fun SetupLineIcon(glyph: SetupGlyph, modifier: Modifier = Modifier, tint: androidx.compose.ui.graphics.Color? = null) {
    val color = tint ?: LocalGlassPalette.current.accent
    val iconId = when (glyph) {
        SetupGlyph.Download -> SharedIconId.Download
        SetupGlyph.Folder -> SharedIconId.Folder
        SetupGlyph.Tavern -> SharedIconId.Tavern
        SetupGlyph.Sync -> SharedIconId.Sync
        SetupGlyph.History -> SharedIconId.Clock
        SetupGlyph.Package -> SharedIconId.Package
    }
    SharedIcon(id = iconId, tint = color, modifier = modifier, size = 24.dp)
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
    val isGlass = LocalUiMaterial.current == UiMaterial.Glass
    val shape = RoundedCornerShape(18.dp)
    Row(
        Modifier.fillMaxWidth().clip(shape)
            .background(if (isGlass) palette.contentTint else palette.solidSurface)
            .border(1.dp, if (recommended) palette.accent.copy(alpha = .35f) else palette.hairline, shape)
            .clickable(enabled = enabled, role = Role.Button, onClickLabel = title, onClick = onClick)
            .heightIn(min = 64.dp).padding(horizontal = 16.dp, vertical = 14.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        SetupLineIcon(glyph)
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text(title, style = MaterialTheme.typography.titleMedium, color = palette.textPrimary)
            if (description.isNotBlank()) {
                Text(description, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
            }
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
internal fun SetupNotice(
    title: String,
    detail: String,
    warning: Boolean = false,
    modifier: Modifier = Modifier,
    onDismiss: (() -> Unit)? = null,
) {
    val palette = LocalGlassPalette.current
    val tint = if (warning) palette.warning else palette.textSecondary
    val shape = RoundedCornerShape(14.dp)
    Row(
        modifier
            .fillMaxWidth()
            .clip(shape)
            .background(tint.copy(alpha = if (warning) .10f else .06f))
            .border(1.dp, tint.copy(alpha = if (warning) .22f else .10f), shape)
            .padding(start = 14.dp, top = 12.dp, bottom = 12.dp, end = if (onDismiss != null) 8.dp else 14.dp),
        verticalAlignment = Alignment.Top,
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        Column(
            Modifier.weight(1f),
            verticalArrangement = Arrangement.spacedBy(4.dp),
        ) {
            Text(title, style = MaterialTheme.typography.labelLarge, color = if (warning) palette.warning else palette.textPrimary)
            Text(detail, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
        }
        if (onDismiss != null) {
            androidx.compose.material3.IconButton(
                onClick = onDismiss,
                modifier = Modifier.size(32.dp),
            ) {
                SharedIcon(
                    id = SharedIconId.Close,
                    tint = palette.textSecondary,
                    size = 16.dp,
                )
            }
        }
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
            MorphChevronIcon(expanded = expanded, color = palette.accent)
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

/** Flagship hero status card with direct primary/secondary lifecycle actions. */
@Composable
internal fun TavernHomeSummary(
    status: String,
    managed: Boolean,
    running: Boolean = false,
    transitioning: Boolean = false,
    version: String,
    source: String,
    port: Int = 18884,
    action: String,
    enabled: Boolean,
    onAction: () -> Unit,
    secondaryAction: String? = null,
    secondaryEnabled: Boolean = true,
    onSecondaryAction: (() -> Unit)? = null,
) {
    val palette = LocalGlassPalette.current
    val shape = RoundedCornerShape(26.dp)
    val badgeTone = when {
        running -> StatusTone.Connected
        !managed -> StatusTone.Waiting
        else -> StatusTone.Idle
    }
    val badgeText = when {
        running -> "运行中"
        !managed -> "待配置"
        else -> ""
    }
    val cardTitle = if (managed) "SillyTavern" else status
    val material = LocalUiMaterial.current
    val cardColor = if (material == UiMaterial.Classic) palette.solidSurface else palette.contentTint
    Column(
        Modifier
            .fillMaxWidth()
            .clip(shape)
            .background(cardColor)
            .border(1.dp, palette.hairline, shape)
            .padding(22.dp)
            .testTag("tavern-home-summary"),
        verticalArrangement = Arrangement.spacedBy(16.dp),
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Box(
                Modifier
                    .size(52.dp)
                    .clip(RoundedCornerShape(16.dp))
                    .background(palette.accent.copy(alpha = if (palette.dark) 0.22f else 0.10f)),
                contentAlignment = Alignment.Center,
            ) {
                SetupLineIcon(SetupGlyph.Tavern, Modifier.size(28.dp))
            }
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text(
                    cardTitle,
                    style = MaterialTheme.typography.headlineSmall,
                    color = palette.textPrimary,
                    modifier = Modifier.semantics { heading() },
                )
                val meta = if (managed) {
                    listOfNotNull(
                        version.takeIf { it.isNotBlank() }?.let { "v$it" },
                        if (running && !transitioning) "端口 $port" else null,
                        source.takeIf { it.isNotBlank() },
                    ).joinToString("  ")
                } else {
                    "选择从电脑迁移、网络下载或本地目录导入"
                }
                Text(meta, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
            }
            if (!transitioning && badgeText.isNotEmpty()) {
                StateChip(badgeText, badgeTone)
            }
        }
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            GlassPrimaryButton(
                text = action,
                onClick = onAction,
                enabled = enabled,
                leadingIcon = if (managed) ({
                    if (transitioning) {
                        androidx.compose.material3.CircularProgressIndicator(
                            modifier = Modifier.size(16.dp),
                            strokeWidth = 2.dp,
                            color = palette.accent,
                        )
                    } else if (running) {
                        OpenExternalIcon(
                            color = if (enabled) palette.onAccent else palette.disabledText,
                        )
                    } else {
                        MorphPlayStopIcon(
                            running = false,
                            color = if (enabled) palette.onAccent else palette.disabledText,
                        )
                    }
                }) else null,
                modifier = Modifier.weight(1f),
            )
            if (secondaryAction != null && onSecondaryAction != null) {
                GlassSecondaryButton(
                    text = secondaryAction,
                    onClick = onSecondaryAction,
                    enabled = secondaryEnabled,
                )
            }
        }
    }
}

@Composable
private fun OpenExternalIcon(
    color: androidx.compose.ui.graphics.Color,
    modifier: Modifier = Modifier.size(16.dp),
) {
    SharedIcon(id = SharedIconId.External, tint = color, modifier = modifier, size = 16.dp)
}

@Composable
internal fun BentoActionTile(
    title: String,
    subtitle: String,
    glyph: SetupGlyph,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    accentHighlight: Boolean = false,
) {
    val palette = LocalGlassPalette.current
    val material = LocalUiMaterial.current
    val shape = RoundedCornerShape(20.dp)
    val tileBg = if (material == UiMaterial.Classic) palette.solidSurface else palette.contentTint
    Column(
        modifier = modifier
            .clip(shape)
            .background(tileBg)
            .border(1.dp, if (accentHighlight) palette.accent.copy(alpha = 0.32f) else palette.hairline, shape)
            .clickable(role = Role.Button, onClickLabel = title, onClick = onClick)
            .heightIn(min = 112.dp)
            .padding(16.dp),
        verticalArrangement = Arrangement.SpaceBetween,
    ) {
        Box(
            Modifier
                .size(38.dp)
                .clip(RoundedCornerShape(12.dp))
                .background(palette.accent.copy(alpha = if (palette.dark) 0.22f else 0.10f)),
            contentAlignment = Alignment.Center,
        ) {
            SetupLineIcon(glyph, Modifier.size(20.dp))
        }
        Spacer(Modifier.height(10.dp))
        Column(verticalArrangement = Arrangement.spacedBy(3.dp)) {
            Text(title, style = MaterialTheme.typography.titleSmall, color = palette.textPrimary, fontWeight = FontWeight.SemiBold)
            Text(subtitle, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
        }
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
    SetupNotice("暂不支持初始化", "当前版本暂不支持从电脑初始化。",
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
