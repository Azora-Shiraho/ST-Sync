package stsync.android.ui

import android.graphics.ImageDecoder
import android.graphics.drawable.Animatable2
import android.graphics.drawable.AnimatedImageDrawable
import android.graphics.drawable.Drawable
import android.os.Build
import android.widget.ImageView
import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateDpAsState
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInHorizontally
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutHorizontally
import androidx.compose.animation.slideOutVertically
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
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
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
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
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import stsync.android.AppPreferences
import stsync.android.R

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
                        .padding(top = if (step == 0) 0.dp else 20.dp, bottom = 16.dp),
                ) {
                    // Clean Apple-style top navigation row (hidden on full-bleed welcome step)
                    if (step > 0) {
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .height(40.dp)
                                .padding(horizontal = 12.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.SpaceBetween,
                        ) {
                            GlassTextButton(
                                text = "返回",
                                onClick = { step-- },
                            )
                            GlassTextButton(text = "跳过", onClick = onDismiss)
                        }
                    }

                    // Animated directional page transition between OOBE steps (4 calm pages)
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
                        if (currentStep == 0) {
                            Column(
                                modifier = Modifier
                                    .fillMaxSize()
                                    .verticalScroll(rememberScrollState()),
                            ) {
                                WelcomeStepBody()
                                Spacer(Modifier.height(8.dp))
                            }
                        } else {
                            Column(
                                modifier = Modifier
                                    .fillMaxSize()
                                    .verticalScroll(rememberScrollState())
                                    .padding(horizontal = 24.dp),
                                verticalArrangement = Arrangement.spacedBy(18.dp),
                            ) {
                                when (currentStep) {
                                    1 -> AppearanceStepBody(
                                        themeMode = themeMode,
                                        onThemeModeChange = onThemeModeChange,
                                        liquidGlassEnabled = liquidGlassEnabled,
                                        onLiquidGlassChange = onLiquidGlassChange,
                                        colorPreset = colorPreset,
                                        onColorPresetChange = onColorPresetChange,
                                    )
                                    2 -> NetworkStepBody(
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
                    }

                    // Apple-style centered expanding-capsule page indicator above bottom CTA
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(top = 8.dp, bottom = 12.dp),
                        horizontalArrangement = Arrangement.spacedBy(7.dp, Alignment.CenterHorizontally),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        repeat(4) { idx ->
                            val active = idx == step
                            val pillWidth by animateDpAsState(
                                targetValue = if (active) 22.dp else 6.dp,
                                animationSpec = spring(
                                    dampingRatio = Spring.DampingRatioNoBouncy,
                                    stiffness = Spring.StiffnessMedium,
                                ),
                                label = "oobeIndicatorWidth$idx",
                            )
                            val pillColor by animateColorAsState(
                                targetValue = if (active) palette.accent else palette.hairline,
                                animationSpec = tween(220),
                                label = "oobeIndicatorColor$idx",
                            )
                            Box(
                                modifier = Modifier
                                    .width(pillWidth)
                                    .height(6.dp)
                                    .clip(RoundedCornerShape(3.dp))
                                    .background(pillColor),
                            )
                        }
                    }

                    // Pinned bottom action bar with fixed secondary slot height so
                    // the page indicator and primary button never jump between steps.
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 24.dp, vertical = 4.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        when (step) {
                            0 -> {
                                GlassPrimaryButton(
                                    text = "开始设置",
                                    onClick = { step = 1 },
                                    modifier = Modifier.fillMaxWidth(),
                                )
                                Box(
                                    modifier = Modifier
                                        .fillMaxWidth()
                                        .height(44.dp),
                                    contentAlignment = Alignment.Center,
                                ) {
                                    GlassTextButton(
                                        text = "先逛逛（跳过）",
                                        onClick = onDismiss,
                                    )
                                }
                            }
                            1, 2 -> {
                                GlassPrimaryButton(
                                    text = "继续",
                                    onClick = { step++ },
                                    modifier = Modifier.fillMaxWidth(),
                                )
                                Spacer(Modifier.height(44.dp))
                            }
                            else -> {
                                Spacer(Modifier.height(50.dp))
                                Box(
                                    modifier = Modifier
                                        .fillMaxWidth()
                                        .height(44.dp),
                                    contentAlignment = Alignment.Center,
                                ) {
                                    GlassTextButton(
                                        text = "稍后在主页配置",
                                        onClick = onDismiss,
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

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun WelcomeStepBody() {
    val palette = LocalGlassPalette.current
    val reducedMotion = LocalReducedMotion.current

    // Top immersive studio animation stage with seamless 4-edge blend into sheet surface
    Box(
        modifier = Modifier
            .fillMaxWidth()
            .height(292.dp)
            .background(palette.solidSurface),
    ) {
        WelcomeHeroAnimationStage(
            dark = palette.dark,
            reducedMotion = reducedMotion,
            modifier = Modifier.fillMaxSize(),
        )
        Box(
            modifier = Modifier
                .align(Alignment.TopCenter)
                .fillMaxWidth()
                .height(34.dp)
                .background(
                    Brush.verticalGradient(
                        colors = listOf(palette.solidSurface, Color.Transparent),
                    ),
                ),
        )
        Box(
            modifier = Modifier
                .align(Alignment.BottomCenter)
                .fillMaxWidth()
                .height(64.dp)
                .background(
                    Brush.verticalGradient(
                        colors = listOf(Color.Transparent, palette.solidSurface),
                    ),
                ),
        )
        Box(
            modifier = Modifier
                .align(Alignment.CenterStart)
                .fillMaxHeight()
                .width(36.dp)
                .background(
                    Brush.horizontalGradient(
                        colors = listOf(palette.solidSurface, Color.Transparent),
                    ),
                ),
        )
        Box(
            modifier = Modifier
                .align(Alignment.CenterEnd)
                .fillMaxHeight()
                .width(36.dp)
                .background(
                    Brush.horizontalGradient(
                        colors = listOf(Color.Transparent, palette.solidSurface),
                    ),
                ),
        )
    }

    // Minimalist bottom editorial section: title, one-line subtitle, 3 concise capability pills
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 24.dp)
            .padding(top = 10.dp, bottom = 12.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(
            text = "欢迎使用 ST-Sync",
            style = MaterialTheme.typography.headlineMedium,
            fontWeight = FontWeight.Bold,
            color = palette.textPrimary,
            textAlign = TextAlign.Center,
        )
        Spacer(Modifier.height(8.dp))
        Text(
            text = "把你的 SillyTavern 装进口袋，双端随时接力",
            style = MaterialTheme.typography.bodyMedium,
            color = palette.textSecondary,
            textAlign = TextAlign.Center,
        )
        Spacer(Modifier.height(24.dp))
        FlowRow(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(10.dp, Alignment.CenterHorizontally),
            verticalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            WelcomeCapabilityPill(icon = SharedIconId.Play, label = "一键托管酒馆")
            WelcomeCapabilityPill(icon = SharedIconId.Sync, label = "双端加密同步")
            WelcomeCapabilityPill(icon = SharedIconId.Package, label = "标准备份互通")
        }
    }
}

@Composable
private fun WelcomeHeroAnimationStage(
    dark: Boolean,
    reducedMotion: Boolean,
    modifier: Modifier = Modifier,
) {
    val context = LocalContext.current
    val staticRes = if (dark) R.drawable.welcome_hero_static_dark else R.drawable.welcome_hero_static_light
    if (reducedMotion || Build.VERSION.SDK_INT < Build.VERSION_CODES.P) {
        Image(
            painter = painterResource(staticRes),
            contentDescription = "ST-Sync 欢迎动画",
            contentScale = ContentScale.Crop,
            modifier = modifier,
        )
        return
    }

    val introRes = if (dark) R.raw.welcome_hero_dark else R.raw.welcome_hero_light
    val idleRes = if (dark) R.raw.welcome_hero_idle_dark else R.raw.welcome_hero_idle_light
    val introDrawable = remember(introRes) {
        runCatching {
            val source = ImageDecoder.createSource(context.resources, introRes)
            ImageDecoder.decodeDrawable(source)
        }.getOrNull()
    }
    val idleDrawable = remember(idleRes) {
        runCatching {
            val source = ImageDecoder.createSource(context.resources, idleRes)
            ImageDecoder.decodeDrawable(source)
        }.getOrNull()
    }
    var showingIdle by remember(introRes) { mutableStateOf(false) }

    DisposableEffect(introDrawable, idleDrawable) {
        showingIdle = false
        val callback = object : Animatable2.AnimationCallback() {
            override fun onAnimationEnd(drawable: Drawable?) {
                if (idleDrawable is AnimatedImageDrawable) {
                    idleDrawable.repeatCount = AnimatedImageDrawable.REPEAT_INFINITE
                    showingIdle = true
                    idleDrawable.start()
                }
            }
        }
        if (introDrawable is AnimatedImageDrawable) {
            introDrawable.repeatCount = 0
            introDrawable.registerAnimationCallback(callback)
            introDrawable.start()
        } else if (idleDrawable is AnimatedImageDrawable) {
            idleDrawable.repeatCount = AnimatedImageDrawable.REPEAT_INFINITE
            showingIdle = true
            idleDrawable.start()
        }
        onDispose {
            if (introDrawable is AnimatedImageDrawable) {
                introDrawable.unregisterAnimationCallback(callback)
                introDrawable.stop()
            }
            if (idleDrawable is AnimatedImageDrawable) {
                idleDrawable.stop()
            }
        }
    }

    val activeDrawable = if (showingIdle && idleDrawable != null) idleDrawable else introDrawable
    if (activeDrawable == null) {
        Image(
            painter = painterResource(staticRes),
            contentDescription = "ST-Sync 欢迎动画",
            contentScale = ContentScale.Crop,
            modifier = modifier,
        )
        return
    }

    AndroidView(
        factory = { ctx ->
            ImageView(ctx).apply {
                scaleType = ImageView.ScaleType.CENTER_CROP
                contentDescription = "ST-Sync 欢迎动画"
                setImageDrawable(activeDrawable)
            }
        },
        update = { view ->
            if (view.drawable !== activeDrawable) {
                view.setImageDrawable(activeDrawable)
            }
        },
        modifier = modifier,
    )
}

@Composable
private fun WelcomeCapabilityPill(
    icon: SharedIconId,
    label: String,
) {
    val palette = LocalGlassPalette.current
    val pillBg = palette.accent.copy(alpha = if (palette.dark) 0.15f else 0.08f)
    val pillBorder = if (palette.dark) {
        palette.accent.copy(alpha = 0.28f)
    } else {
        palette.accent.copy(alpha = 0.16f)
    }
    Row(
        modifier = Modifier
            .clip(RoundedCornerShape(16.dp))
            .background(pillBg)
            .border(1.dp, pillBorder, RoundedCornerShape(16.dp))
            .padding(horizontal = 13.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(7.dp),
    ) {
        SharedIcon(id = icon, tint = palette.accent, size = 16.dp)
        Text(
            text = label,
            style = MaterialTheme.typography.labelMedium,
            fontWeight = FontWeight.Medium,
            color = palette.textPrimary,
        )
    }
}

@Composable
private fun AppearanceStepBody(
    themeMode: ThemeMode,
    onThemeModeChange: (ThemeMode) -> Unit,
    liquidGlassEnabled: Boolean,
    onLiquidGlassChange: (Boolean) -> Unit,
    colorPreset: ColorPreset,
    onColorPresetChange: (ColorPreset) -> Unit,
) {
    val palette = LocalGlassPalette.current

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = 12.dp, bottom = 4.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Text(
            text = "选择外观",
            style = MaterialTheme.typography.headlineMedium,
            fontWeight = FontWeight.Bold,
            color = palette.textPrimary,
            textAlign = TextAlign.Center,
        )
        Text(
            text = "挑选你喜欢的深浅模式与主题配色",
            style = MaterialTheme.typography.bodyMedium,
            color = palette.textSecondary,
            textAlign = TextAlign.Center,
        )
    }

    // 1. Theme mode (Liquid Glass adaptive segmented control)
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(
            text = "深浅模式",
            style = MaterialTheme.typography.labelLarge,
            color = palette.textSecondary,
        )
        val modes = ThemeMode.entries
        GlassSegmentedControl(
            options = modes.map { it.label },
            selectedIndex = modes.indexOf(themeMode).coerceAtLeast(0),
            onSelect = { idx -> onThemeModeChange(modes[idx]) },
        )
    }

    // 2. Color preset (single compact horizontal swatch row)
    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                text = "配色方案",
                style = MaterialTheme.typography.labelLarge,
                color = palette.textSecondary,
            )
            Text(
                text = colorPreset.label,
                style = MaterialTheme.typography.bodySmall,
                color = palette.accent,
            )
        }
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(16.dp))
                .background(palette.solidBackground)
                .padding(horizontal = 16.dp, vertical = 16.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            ColorPreset.entries.forEach { preset ->
                val selected = preset == colorPreset
                val swatch = if (palette.dark) preset.previewDark else preset.previewLight
                Box(
                    modifier = Modifier
                        .size(42.dp)
                        .clip(CircleShape)
                        .then(
                            if (selected) Modifier.border(2.5.dp, palette.accent, CircleShape)
                            else Modifier,
                        )
                        .clickable { onColorPresetChange(preset) }
                        .padding(4.dp),
                    contentAlignment = Alignment.Center,
                ) {
                    Box(
                        modifier = Modifier
                            .fillMaxSize()
                            .clip(CircleShape)
                            .background(swatch)
                            .border(1.dp, palette.hairline, CircleShape),
                    )
                }
            }
        }
    }

    // 3. Liquid Glass toggle (single clean row)
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(16.dp))
            .background(palette.solidBackground)
            .clickable { onLiquidGlassChange(!liquidGlassEnabled) }
            .padding(horizontal = 16.dp, vertical = 14.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween,
    ) {
        Text(
            text = "液态玻璃外观",
            style = MaterialTheme.typography.bodyLarge,
            fontWeight = FontWeight.Medium,
            color = palette.textPrimary,
        )
        GlassSwitch(
            checked = liquidGlassEnabled,
            onCheckedChange = onLiquidGlassChange,
        )
    }
}

@Composable
private fun NetworkStepBody(
    useChinaMirror: Boolean,
    onMirrorPresetChange: (Boolean) -> Unit,
) {
    val palette = LocalGlassPalette.current
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = 18.dp, bottom = 8.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        Box(
            modifier = Modifier
                .size(64.dp)
                .clip(RoundedCornerShape(20.dp))
                .background(palette.accent.copy(alpha = if (palette.dark) 0.22f else 0.11f)),
            contentAlignment = Alignment.Center,
        ) {
            SharedIcon(id = SharedIconId.Download, tint = palette.accent, size = 30.dp)
        }
        Spacer(Modifier.height(6.dp))
        Text(
            text = "下载加速",
            style = MaterialTheme.typography.headlineMedium,
            fontWeight = FontWeight.Bold,
            color = palette.textPrimary,
            textAlign = TextAlign.Center,
        )
        Text(
            text = "用于在线下载酒馆程序与安装依赖，稍后可在网络设置中精细切换",
            style = MaterialTheme.typography.bodyMedium,
            color = palette.textSecondary,
            textAlign = TextAlign.Center,
        )
    }

    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
        val options = listOf(
            false to "GitHub 官方源",
            true to "中国大陆镜像加速",
        )
        options.forEach { (china, title) ->
            val selected = useChinaMirror == china
            val cardShape = RoundedCornerShape(18.dp)
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(cardShape)
                    .background(
                        if (selected) palette.accent.copy(alpha = if (palette.dark) 0.20f else 0.09f)
                        else palette.solidBackground,
                    )
                    .border(
                        width = if (selected) 1.5.dp else 1.dp,
                        color = if (selected) palette.accent else Color.Transparent,
                        shape = cardShape,
                    )
                    .clickable { onMirrorPresetChange(china) }
                    .padding(horizontal = 18.dp, vertical = 18.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Text(
                    text = title,
                    modifier = Modifier.weight(1f),
                    style = MaterialTheme.typography.titleMedium,
                    fontWeight = FontWeight.SemiBold,
                    color = if (selected) palette.accent else palette.textPrimary,
                )
                if (selected) {
                    SelectionCheckmark(palette.accent)
                }
            }
        }
    }
}

@Composable
private fun SourceSelectionStepBody(
    onSelectSource: (OnboardingSource) -> Unit,
) {
    val palette = LocalGlassPalette.current
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = 12.dp, bottom = 4.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Text(
            text = "选择酒馆来源",
            style = MaterialTheme.typography.headlineMedium,
            fontWeight = FontWeight.Bold,
            color = palette.textPrimary,
            textAlign = TextAlign.Center,
        )
        Text(
            text = "选完后将立即进入对应配置",
            style = MaterialTheme.typography.bodyMedium,
            color = palette.textSecondary,
            textAlign = TextAlign.Center,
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
