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

internal enum class SetupGlyph { Download, Folder, Tavern, Sync, History }

/** A small, decorative line icon. The adjacent label owns the accessible name. */
@Composable
internal fun SetupLineIcon(glyph: SetupGlyph, modifier: Modifier = Modifier, tint: androidx.compose.ui.graphics.Color? = null) {
    val color = tint ?: LocalGlassPalette.current.accent
    Canvas(modifier.size(24.dp)) {
        val u = size.minDimension
        val stroke = u * .08f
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
                drawRoundRect(color, Offset(u * .12f, u * .32f), Size(u * .76f, u * .49f), CornerRadius(u * .08f), style = Stroke(stroke))
                drawLine(color, Offset(u * .14f, u * .32f), Offset(u * .14f, u * .2f), stroke)
                drawLine(color, Offset(u * .14f, u * .2f), Offset(u * .42f, u * .2f), stroke)
                drawLine(color, Offset(u * .42f, u * .2f), Offset(u * .55f, u * .32f), stroke)
            }
            SetupGlyph.Tavern -> {
                drawRoundRect(color, Offset(u * .18f, u * .18f), Size(u * .64f, u * .65f), CornerRadius(u * .10f), style = Stroke(stroke))
                drawLine(color, Offset(u * .18f, u * .4f), Offset(u * .82f, u * .4f), stroke)
                drawLine(color, Offset(u * .5f, u * .4f), Offset(u * .5f, u * .83f), stroke)
            }
            SetupGlyph.Sync -> {
                drawArc(color, 210f, 140f, false, Offset(u * .18f, u * .18f), Size(u * .64f, u * .64f), style = Stroke(stroke))
                drawArc(color, 30f, 140f, false, Offset(u * .18f, u * .18f), Size(u * .64f, u * .64f), style = Stroke(stroke))
                drawLine(color, Offset(u * .76f, u * .26f), Offset(u * .82f, u * .42f), stroke)
                drawLine(color, Offset(u * .24f, u * .74f), Offset(u * .18f, u * .58f), stroke)
            }
            SetupGlyph.History -> {
                drawCircle(color, u * .34f, Offset(u * .5f, u * .5f), style = Stroke(stroke))
                drawLine(color, Offset(u * .5f, u * .30f), Offset(u * .5f, u * .52f), stroke)
                drawLine(color, Offset(u * .5f, u * .52f), Offset(u * .66f, u * .60f), stroke)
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
            .background(palette.solidSurface)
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
        transitioning -> StatusTone.Waiting
        running -> StatusTone.Connected
        managed -> StatusTone.Idle
        else -> StatusTone.Waiting
    }
    val badgeText = when {
        transitioning -> if (status.contains("停止")) "停止中" else "启动中"
        running -> "运行中"
        managed -> "已就绪"
        else -> "待配置"
    }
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
        val pulseTransition = androidx.compose.animation.core.rememberInfiniteTransition(label = "tavern-pulse")
        val pulseAlpha by pulseTransition.animateFloat(
            initialValue = if (palette.dark) 0.16f else 0.08f,
            targetValue = if (palette.dark) 0.36f else 0.22f,
            animationSpec = androidx.compose.animation.core.infiniteRepeatable(
                animation = androidx.compose.animation.core.tween(900),
                repeatMode = androidx.compose.animation.core.RepeatMode.Reverse,
            ),
            label = "tavern-pulse-alpha",
        )
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Box(
                Modifier
                    .size(52.dp)
                    .clip(RoundedCornerShape(16.dp))
                    .background(
                        palette.accent.copy(
                            alpha = if (transitioning) pulseAlpha else if (palette.dark) 0.22f else 0.10f,
                        ),
                    ),
                contentAlignment = Alignment.Center,
            ) {
                SetupLineIcon(SetupGlyph.Tavern, Modifier.size(28.dp))
            }
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    Text(
                        status,
                        style = MaterialTheme.typography.headlineSmall,
                        color = palette.textPrimary,
                        modifier = Modifier.semantics { heading() },
                    )
                }
                val meta = if (managed) {
                    listOfNotNull(
                        version.takeIf { it.isNotBlank() }?.let { "v$it" },
                        if (running) "端口 $port" else null,
                        source.takeIf { it.isNotBlank() },
                    ).joinToString("  ")
                } else {
                    "选择从电脑迁移、网络下载或本地目录导入"
                }
                Text(meta, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
            }
            if (transitioning || running || !managed) {
                StateChip(badgeText, badgeTone)
            }
        }
        if (transitioning) {
            val activeLabel = if (status.contains("停止")) "正在停止酒馆服务，请稍候…" else "正在启动酒馆服务，请稍候…"
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(14.dp))
                    .background(palette.accent.copy(alpha = if (palette.dark) 0.16f else 0.08f))
                    .padding(horizontal = 14.dp, vertical = 12.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    androidx.compose.material3.CircularProgressIndicator(
                        modifier = Modifier.size(18.dp),
                        strokeWidth = 2.2.dp,
                        color = palette.accent,
                    )
                    Text(
                        text = activeLabel,
                        style = MaterialTheme.typography.bodyMedium,
                        color = palette.textPrimary,
                    )
                }
                androidx.compose.material3.LinearProgressIndicator(
                    color = palette.accent,
                    trackColor = palette.accent.copy(alpha = 0.18f),
                    modifier = Modifier.fillMaxWidth().height(4.dp).clip(RoundedCornerShape(2.dp)),
                )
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
    Canvas(modifier) {
        val w = size.width
        val h = size.height
        val stroke = w * 0.13f
        val cap = androidx.compose.ui.graphics.StrokeCap.Round
        // Open box (left, bottom, partial top & right)
        drawLine(color, Offset(w * 0.46f, h * 0.22f), Offset(w * 0.20f, h * 0.22f), stroke, cap)
        drawLine(color, Offset(w * 0.20f, h * 0.22f), Offset(w * 0.20f, h * 0.80f), stroke, cap)
        drawLine(color, Offset(w * 0.20f, h * 0.80f), Offset(w * 0.78f, h * 0.80f), stroke, cap)
        drawLine(color, Offset(w * 0.78f, h * 0.80f), Offset(w * 0.78f, h * 0.54f), stroke, cap)
        // Diagonal arrow pointing top-right
        drawLine(color, Offset(w * 0.46f, h * 0.54f), Offset(w * 0.82f, h * 0.18f), stroke, cap)
        drawLine(color, Offset(w * 0.58f, h * 0.18f), Offset(w * 0.82f, h * 0.18f), stroke, cap)
        drawLine(color, Offset(w * 0.82f, h * 0.18f), Offset(w * 0.82f, h * 0.42f), stroke, cap)
    }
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
