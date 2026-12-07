package stsync.android.ui

import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInHorizontally
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutHorizontally
import androidx.compose.animation.slideOutVertically
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import stsync.android.AppPreferences

enum class OnboardingSource {
    Computer,
    Network,
    Folder,
    Archive,
}

private const val CHINA_GITHUB_MIRROR = "https://ghfast.top/https://github.com"
private const val CHINA_NPM_REGISTRY = "https://registry.npmmirror.com"
private const val OFFICIAL_NPM_REGISTRY = "https://registry.npmjs.org"

@Composable
fun OnboardingSheetOverlay(
    visible: Boolean,
    themeMode: ThemeMode,
    onThemeModeChange: (ThemeMode) -> Unit,
    liquidGlassEnabled: Boolean,
    onLiquidGlassChange: (Boolean) -> Unit,
    colorPreset: ColorPreset,
    onColorPresetChange: (ColorPreset) -> Unit,
    onSelectSource: (OnboardingSource) -> Unit,
    onDismiss: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    val context = LocalContext.current.applicationContext
    val preferences = remember(context) { AppPreferences(context) }

    var step by remember { mutableIntStateOf(0) }
    var useChinaMirror by remember {
        mutableStateOf(
            preferences.githubMirror.isNotBlank() ||
                preferences.npmRegistry.contains("npmmirror", ignoreCase = true),
        )
    }

    LaunchedEffect(visible) {
        if (visible) {
            step = 0
            useChinaMirror = preferences.githubMirror.isNotBlank() ||
                preferences.npmRegistry.contains("npmmirror", ignoreCase = true)
        }
    }

    BackHandler(enabled = visible) {
        if (step > 0) step-- else onDismiss()
    }

    Box(modifier = Modifier.fillMaxSize()) {
        AnimatedVisibility(
            visible = visible,
            enter = fadeIn(tween(220)),
            exit = fadeOut(tween(180)),
        ) {
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .background(Color.Black.copy(alpha = 0.42f))
                    .clickable(
                        interactionSource = remember { MutableInteractionSource() },
                        indication = null,
                        onClick = onDismiss,
                    ),
            )
        }

        AnimatedVisibility(
            visible = visible,
            modifier = Modifier.align(Alignment.BottomCenter),
            enter = slideInVertically(
                animationSpec = spring(
                    dampingRatio = Spring.DampingRatioNoBouncy,
                    stiffness = Spring.StiffnessMediumLow,
                ),
                initialOffsetY = { it },
            ) + fadeIn(tween(160)),
            exit = slideOutVertically(
                animationSpec = tween(220),
                targetOffsetY = { it },
            ) + fadeOut(tween(180)),
        ) {
            val sheetShape = RoundedCornerShape(topStart = 28.dp, topEnd = 28.dp)
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .fillMaxHeight(0.9f)
                    .statusBarsPadding()
                    .clip(sheetShape)
                    .background(palette.solidSurface)
                    .clickable(
                        interactionSource = remember { MutableInteractionSource() },
                        indication = null,
                        onClick = {},
                    )
                    .navigationBarsPadding(),
            ) {
                Column(
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(top = 24.dp, bottom = 16.dp),
                ) {
                    // Header with step progress bar + skip
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 20.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(12.dp),
                    ) {
                        Row(
                            modifier = Modifier.weight(1f),
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            repeat(3) { idx ->
                                val barColor by animateColorAsState(
                                    targetValue = if (idx <= step) palette.accent else palette.hairline,
                                    animationSpec = tween(240),
                                    label = "oobeStepBar$idx",
                                )
                                Box(
                                    modifier = Modifier
                                        .weight(1f)
                                        .height(4.dp)
                                        .clip(RoundedCornerShape(2.dp))
                                        .background(barColor),
                                )
                            }
                        }
                        if (step > 0) {
                            GlassTextButton(text = "跳过", onClick = onDismiss)
                        }
                    }

                    Spacer(Modifier.height(12.dp))

                    // Animated directional page transition between OOBE steps
                    val reducedMotion = LocalReducedMotion.current
                    AnimatedContent(
                        targetState = step,
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxWidth(),
                        transitionSpec = {
                            if (reducedMotion) {
                                fadeIn(tween(180)) togetherWith fadeOut(tween(140))
                            } else {
                                val forward = targetState >= initialState
                                val slideEnter = slideInHorizontally(
                                    animationSpec = tween(260, easing = FastOutSlowInEasing),
                                    initialOffsetX = { fullWidth -> if (forward) fullWidth / 4 else -fullWidth / 4 },
                                ) + fadeIn(tween(240))
                                val slideExit = slideOutHorizontally(
                                    animationSpec = tween(200, easing = FastOutSlowInEasing),
                                    targetOffsetX = { fullWidth -> if (forward) -fullWidth / 5 else fullWidth / 5 },
                                ) + fadeOut(tween(160))
                                slideEnter togetherWith slideExit
                            }
                        },
                        label = "oobeStepContent",
                    ) { currentStep ->
                        Column(
                            modifier = Modifier
                                .fillMaxSize()
                                .verticalScroll(rememberScrollState())
                                .padding(horizontal = 24.dp),
                            verticalArrangement = Arrangement.spacedBy(16.dp),
                        ) {
                            when (currentStep) {
                                0 -> WelcomeStepBody()
                                1 -> QuickPreferencesStepBody(
                                    themeMode = themeMode,
                                    onThemeModeChange = onThemeModeChange,
                                    liquidGlassEnabled = liquidGlassEnabled,
                                    onLiquidGlassChange = onLiquidGlassChange,
                                    colorPreset = colorPreset,
                                    onColorPresetChange = onColorPresetChange,
                                    useChinaMirror = useChinaMirror,
                                    onMirrorPresetChange = { china ->
                                        useChinaMirror = china
                                        if (china) {
                                            preferences.githubMirror = CHINA_GITHUB_MIRROR
                                            preferences.npmRegistry = CHINA_NPM_REGISTRY
                                        } else {
                                            preferences.githubMirror = ""
                                            preferences.npmRegistry = OFFICIAL_NPM_REGISTRY
                                        }
                                    },
                                )
                                else -> SourceSelectionStepBody(
                                    onSelectSource = onSelectSource,
                                )
                            }
                            Spacer(Modifier.height(8.dp))
                        }
                    }

                    // Pinned bottom action bar
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 20.dp, vertical = 8.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        when (step) {
                            0 -> {
                                GlassPrimaryButton(
                                    text = "开始设置",
                                    onClick = { step = 1 },
                                    modifier = Modifier.fillMaxWidth(),
                                )
                                GlassTextButton(
                                    text = "先逛逛（跳过）",
                                    onClick = onDismiss,
                                    modifier = Modifier.fillMaxWidth(),
                                )
                            }
                            1 -> {
                                Row(
                                    modifier = Modifier.fillMaxWidth(),
                                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                                ) {
                                    GlassSecondaryButton(
                                        text = "上一步",
                                        onClick = { step = 0 },
                                    )
                                    GlassPrimaryButton(
                                        text = "下一步",
                                        onClick = { step = 2 },
                                        modifier = Modifier.weight(1f),
                                    )
                                }
                            }
                            else -> {
                                Row(
                                    modifier = Modifier.fillMaxWidth(),
                                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                                    verticalAlignment = Alignment.CenterVertically,
                                ) {
                                    GlassSecondaryButton(
                                        text = "上一步",
                                        onClick = { step = 1 },
                                    )
                                    GlassTextButton(
                                        text = "稍后在主页配置",
                                        onClick = onDismiss,
                                        modifier = Modifier.weight(1f),
                                    )
                                }
                            }
                        }
                    }
                }

                // Drag handle
                Box(
                    modifier = Modifier
                        .align(Alignment.TopCenter)
                        .padding(top = 10.dp)
                        .width(36.dp)
                        .height(4.dp)
                        .clip(RoundedCornerShape(2.dp))
                        .background(palette.hairline),
                )
            }
        }
    }
}

@Composable
private fun WelcomeStepBody() {
    val palette = LocalGlassPalette.current
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = 24.dp, bottom = 8.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Box(
            modifier = Modifier
                .size(72.dp)
                .clip(RoundedCornerShape(22.dp))
                .background(
                    Brush.linearGradient(
                        colors = listOf(
                            palette.accent,
                            palette.accent.copy(alpha = 0.78f),
                        ),
                    ),
                ),
            contentAlignment = Alignment.Center,
        ) {
            SharedIcon(id = SharedIconId.Tavern, tint = palette.onAccent, size = 36.dp)
        }
        Spacer(Modifier.height(20.dp))
        Text(
            text = "欢迎使用 ST-Sync",
            style = MaterialTheme.typography.headlineMedium,
            fontWeight = FontWeight.Bold,
            color = palette.textPrimary,
            textAlign = TextAlign.Center,
        )
        Spacer(Modifier.height(8.dp))
        Text(
            text = "跨设备托管、配置与同步你的 SillyTavern",
            style = MaterialTheme.typography.bodyMedium,
            color = palette.textSecondary,
            textAlign = TextAlign.Center,
        )
    }

    Spacer(Modifier.height(12.dp))

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 4.dp),
        verticalArrangement = Arrangement.spacedBy(22.dp),
    ) {
        WelcomeFeatureRow(
            icon = SharedIconId.Tavern,
            title = "手机本地托管运行",
            subtitle = "内置 Node.js 引擎，随时离线启动并可视化修改酒馆配置",
        )
        WelcomeFeatureRow(
            icon = SharedIconId.Sync,
            title = "局域网安全双向同步",
            subtitle = "与已配对设备加密直连，角色卡、聊天记录与附加目录对等同步",
        )
        WelcomeFeatureRow(
            icon = SharedIconId.Package,
            title = "标准备份包互通",
            subtitle = "支持 .stsync.zip 备份包一键导出、导入与完整还原点",
        )
    }
}

@Composable
private fun WelcomeFeatureRow(
    icon: SharedIconId,
    title: String,
    subtitle: String,
) {
    val palette = LocalGlassPalette.current
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.Top,
        horizontalArrangement = Arrangement.spacedBy(16.dp),
    ) {
        Box(
            modifier = Modifier
                .size(44.dp)
                .clip(RoundedCornerShape(13.dp))
                .background(palette.accent.copy(alpha = if (palette.dark) 0.22f else 0.11f)),
            contentAlignment = Alignment.Center,
        ) {
            SharedIcon(id = icon, tint = palette.accent, size = 22.dp)
        }
        Column(
            modifier = Modifier.weight(1f),
            verticalArrangement = Arrangement.spacedBy(4.dp),
        ) {
            Text(
                text = title,
                style = MaterialTheme.typography.titleMedium,
                fontWeight = FontWeight.SemiBold,
                color = palette.textPrimary,
            )
            Text(
                text = subtitle,
                style = MaterialTheme.typography.bodySmall,
                color = palette.textSecondary,
            )
        }
    }
}

@Composable
private fun QuickPreferencesStepBody(
    themeMode: ThemeMode,
    onThemeModeChange: (ThemeMode) -> Unit,
    liquidGlassEnabled: Boolean,
    onLiquidGlassChange: (Boolean) -> Unit,
    colorPreset: ColorPreset,
    onColorPresetChange: (ColorPreset) -> Unit,
    useChinaMirror: Boolean,
    onMirrorPresetChange: (Boolean) -> Unit,
) {
    val palette = LocalGlassPalette.current
    val switchColors = SwitchDefaults.colors(
        checkedThumbColor = palette.switchThumb,
        checkedTrackColor = palette.switchOnTrack,
        uncheckedThumbColor = palette.switchThumb,
        uncheckedTrackColor = palette.switchOffTrack,
        uncheckedBorderColor = palette.hairline,
    )

    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(
            text = "快速偏好",
            style = MaterialTheme.typography.headlineSmall,
            color = palette.textPrimary,
        )
        Text(
            text = "所有选项实时生效，后续随时可在设置中调整",
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
        )
    }

    SectionHeader("深浅模式")
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        ThemeMode.entries.forEach { mode ->
            val selected = mode == themeMode
            val chipShape = RoundedCornerShape(14.dp)
            Box(
                modifier = Modifier
                    .weight(1f)
                    .clip(chipShape)
                    .background(
                        if (selected) palette.accent.copy(alpha = if (palette.dark) 0.24f else 0.14f)
                        else palette.solidBackground,
                    )
                    .border(
                        width = 1.dp,
                        color = if (selected) palette.accent else palette.hairline,
                        shape = chipShape,
                    )
                    .clickable { onThemeModeChange(mode) }
                    .padding(vertical = 11.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    text = mode.label,
                    style = MaterialTheme.typography.labelLarge,
                    color = if (selected) palette.accent else palette.textPrimary,
                )
            }
        }
    }

    SectionHeader("外观与配色")
    ListGroup {
        ListRow(
            title = "液态玻璃",
            subtitle = "开启悬浮液态玻璃导航与材质效果",
            onClick = { onLiquidGlassChange(!liquidGlassEnabled) },
            trailing = {
                Switch(
                    checked = liquidGlassEnabled,
                    onCheckedChange = onLiquidGlassChange,
                    colors = switchColors,
                )
            },
        )
        ColorPreset.entries.forEach { preset ->
            RowDivider()
            val swatch = if (palette.dark) preset.previewDark else preset.previewLight
            ListRow(
                title = preset.label,
                onClick = { onColorPresetChange(preset) },
                trailing = {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(10.dp),
                    ) {
                        Box(
                            modifier = Modifier
                                .size(18.dp)
                                .clip(CircleShape)
                                .background(swatch)
                                .border(1.dp, palette.hairline, CircleShape),
                        )
                        if (preset == colorPreset) {
                            SelectionCheckmark(palette.accent)
                        }
                    }
                },
            )
        }
    }

    SectionHeader("下载加速")
    ListGroup {
        ListRow(
            title = "GitHub 官方源",
            subtitle = "github.com 与 registry.npmjs.org",
            onClick = { onMirrorPresetChange(false) },
            trailing = if (!useChinaMirror) ({ SelectionCheckmark(palette.accent) }) else null,
        )
        RowDivider()
        ListRow(
            title = "国内镜像加速",
            subtitle = "GHFast 源码加速与阿里云 npmmirror",
            onClick = { onMirrorPresetChange(true) },
            trailing = if (useChinaMirror) ({ SelectionCheckmark(palette.accent) }) else null,
        )
    }
}

@Composable
private fun SourceSelectionStepBody(
    onSelectSource: (OnboardingSource) -> Unit,
) {
    val palette = LocalGlassPalette.current
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(
            text = "选择酒馆来源",
            style = MaterialTheme.typography.headlineSmall,
            color = palette.textPrimary,
        )
        Text(
            text = "选择一种方式准备手机上的 SillyTavern，选完后将立即进入配置",
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
        )
    }
    SetupChoice(
        title = "从电脑迁移",
        description = "局域网直连电脑端，保留角色卡与聊天记录",
        glyph = SetupGlyph.Sync,
        enabled = true,
        recommended = true,
        onClick = { onSelectSource(OnboardingSource.Computer) },
    )
    SetupChoice(
        title = "在线下载",
        description = "按所选镜像源下载官方酒馆并自动安装依赖",
        glyph = SetupGlyph.Download,
        enabled = true,
        onClick = { onSelectSource(OnboardingSource.Network) },
    )
    SetupChoice(
        title = "导入本地目录",
        description = "从手机存储中已有的 SillyTavern 目录导入",
        glyph = SetupGlyph.Folder,
        enabled = true,
        onClick = { onSelectSource(OnboardingSource.Folder) },
    )
    SetupChoice(
        title = "从备份包导入",
        description = "从 .stsync.zip 标准备份包一键恢复",
        glyph = SetupGlyph.Package,
        enabled = true,
        onClick = { onSelectSource(OnboardingSource.Archive) },
    )
}
