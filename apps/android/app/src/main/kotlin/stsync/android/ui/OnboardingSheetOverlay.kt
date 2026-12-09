package stsync.android.ui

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
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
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
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.rotate
import androidx.compose.ui.graphics.drawscope.scale
import androidx.compose.ui.graphics.drawscope.translate
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.pow
import kotlin.math.sin
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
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
                        .padding(top = 20.dp, bottom = 16.dp),
                ) {
                    // Clean Apple-style top navigation row (no clunky full-width top bar)
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .height(40.dp)
                            .padding(horizontal = 12.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween,
                    ) {
                        if (step > 0) {
                            GlassTextButton(
                                text = "返回",
                                onClick = { step-- },
                            )
                        } else {
                            Spacer(Modifier.width(1.dp))
                        }
                        if (step > 0) {
                            GlassTextButton(text = "跳过", onClick = onDismiss)
                        } else {
                            Spacer(Modifier.width(1.dp))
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
                        Column(
                            modifier = Modifier
                                .fillMaxSize()
                                .verticalScroll(rememberScrollState())
                                .padding(horizontal = 24.dp),
                            verticalArrangement = Arrangement.spacedBy(18.dp),
                        ) {
                            when (currentStep) {
                                0 -> WelcomeStepBody()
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

@Composable
private fun WelcomeStepBody() {
    val palette = LocalGlassPalette.current
    val reducedMotion = LocalReducedMotion.current
    var activeStage by remember { mutableIntStateOf(0) }

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = 8.dp, bottom = 4.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        WelcomeHeroStage(
            reducedMotion = reducedMotion,
            onStageChanged = { activeStage = it },
        )
        Spacer(Modifier.height(10.dp))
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
    }

    Spacer(Modifier.height(8.dp))

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 4.dp),
        verticalArrangement = Arrangement.spacedBy(20.dp),
    ) {
        WelcomeFeatureRow(
            icon = SharedIconId.Play,
            title = "随时随地打开酒馆",
            subtitle = "手机独立运行 SillyTavern，出门离线也能畅聊，还能可视化修改酒馆配置",
            highlighted = !reducedMotion && activeStage == 1,
        )
        WelcomeFeatureRow(
            icon = SharedIconId.Sync,
            title = "电脑手机无缝同步",
            subtitle = "局域网加密直连，角色卡、聊天记录与附加目录双向同步，换设备不断片",
            highlighted = !reducedMotion && activeStage == 2,
        )
        WelcomeFeatureRow(
            icon = SharedIconId.Package,
            title = "备份迁移安心无忧",
            subtitle = "标准 .stsync.zip 备份包双端互通，更新或更换酒馆前自动保留还原点",
            highlighted = !reducedMotion && activeStage == 3,
        )
    }
}

private data class WelcomeHeroParticle(
    val baseAngle: Float,
    val orbitRx: Float,
    val orbitRy: Float,
    val speed: Float,
    val size: Float,
    val phase: Float,
    val kind: Int,
    val warm: Boolean,
)

@Composable
private fun WelcomeHeroStage(
    reducedMotion: Boolean,
    onStageChanged: (Int) -> Unit,
) {
    val palette = LocalGlassPalette.current
    val particles = remember {
        List(20) { i ->
            WelcomeHeroParticle(
                baseAngle = (2.0 * PI * i / 20.0 + (i % 3) * 0.17).toFloat(),
                orbitRx = 52f + (i % 5) * 15f,
                orbitRy = 30f + ((i * 7) % 4) * 7.5f,
                speed = (if (i % 2 == 0) 1f else -1f) * (0.22f + (i % 4) * 0.08f),
                size = 2.1f + (i % 3) * 1.15f,
                phase = i * 0.73f,
                kind = i % 3,
                warm = i % 4 == 0,
            )
        }
    }
    var elapsedSec by remember { mutableFloatStateOf(0f) }
    var dwellSec by remember { mutableFloatStateOf(0f) }
    var morphT by remember { mutableFloatStateOf(0f) }
    var burstProgress by remember { mutableFloatStateOf(if (reducedMotion) 1f else 0f) }
    var morphing by remember { mutableStateOf(false) }
    var currentIdx by remember { mutableIntStateOf(0) }
    var nextIdx by remember { mutableIntStateOf(0) }

    fun triggerNext() {
        currentIdx = if (morphing) nextIdx else currentIdx
        nextIdx = (currentIdx + 1) % 4
        morphing = true
        morphT = 0f
        dwellSec = 0f
        burstProgress = 0f
        onStageChanged(nextIdx)
    }

    LaunchedEffect(reducedMotion) {
        if (reducedMotion) {
            morphing = false
            currentIdx = 0
            nextIdx = 0
            burstProgress = 1f
            onStageChanged(0)
            return@LaunchedEffect
        }
        var lastNanos = 0L
        while (true) {
            withFrameNanos { now ->
                val dt = if (lastNanos == 0L) 0f else ((now - lastNanos) / 1_000_000_000f).coerceIn(0f, 0.05f)
                lastNanos = now
                elapsedSec += dt
                if (burstProgress < 1f) {
                    burstProgress = (burstProgress + dt / 0.78f).coerceAtMost(1f)
                }
                if (morphing) {
                    morphT += dt / 0.56f
                    if (morphT >= 1f) {
                        morphT = 0f
                        morphing = false
                        currentIdx = nextIdx
                        dwellSec = 0f
                    }
                } else {
                    dwellSec += dt
                    if (dwellSec >= 2.35f) {
                        triggerNext()
                    }
                }
            }
        }
    }

    Canvas(
        modifier = Modifier
            .width(268.dp)
            .height(118.dp)
            .clickable(
                interactionSource = remember { MutableInteractionSource() },
                indication = null,
            ) {
                if (!reducedMotion) triggerNext()
            },
    ) {
        val c = Offset(size.width * 0.5f, size.height * 0.5f)
        val dpPx = density
        val dark = palette.dark
        val accent = palette.accent
        val breathe = if (reducedMotion) 0.5f else (0.5f + 0.5f * sin(elapsedSec * 1.45f))

        // 1. Ambient breathing dual-tone radial glow
        val haloR = (58f + 6f * breathe) * dpPx
        drawCircle(
            brush = Brush.radialGradient(
                colors = listOf(
                    accent.copy(alpha = if (dark) (0.26f + 0.08f * breathe) else (0.14f + 0.06f * breathe)),
                    Color.Transparent,
                ),
                center = c + Offset(-10f * dpPx * cos(elapsedSec * 0.7f), 0f),
                radius = haloR,
            ),
            radius = haloR,
            center = c,
        )
        val warmColor = if (dark) Color(0xFF9A7BFF) else Color(0xFF638FFF)
        drawCircle(
            brush = Brush.radialGradient(
                colors = listOf(warmColor.copy(alpha = if (dark) 0.16f else 0.09f), Color.Transparent),
                center = c + Offset(14f * dpPx * sin(elapsedSec * 0.6f), -4f * dpPx),
                radius = 46f * dpPx,
            ),
            radius = 46f * dpPx,
            center = c + Offset(10f * dpPx, -2f * dpPx),
        )

        // 2. Expanding spring ring ripple on morph burst
        if (!reducedMotion && burstProgress < 1f) {
            val ease = 1f - (1f - burstProgress).pow(3)
            val ringR = (36f + 38f * ease) * dpPx
            drawCircle(
                color = accent.copy(alpha = (1f - ease) * if (dark) 0.45f else 0.34f),
                radius = ringR,
                center = c,
                style = Stroke(width = ((2.2f - 1.2f * ease).coerceAtLeast(1f)) * dpPx),
            )
        }

        // 3. Orbital luminous micro-particles
        if (!reducedMotion) {
            val burstBoost = if (burstProgress < 1f) sin(burstProgress * PI.toFloat()) * 10f else 0f
            for (pt in particles) {
                val angle = pt.baseAngle + elapsedSec * pt.speed
                val wobble = 1f + 0.08f * sin(elapsedSec * 1.9f + pt.phase)
                val rx = (pt.orbitRx + burstBoost) * wobble * dpPx
                val ry = (pt.orbitRy + burstBoost * 0.55f) * wobble * dpPx
                val pos = Offset(c.x + cos(angle) * rx, c.y + sin(angle) * ry)
                val twinkle = 0.42f + 0.58f * (0.5f + 0.5f * sin(elapsedSec * 2.6f + pt.phase))
                val baseCol = if (pt.warm) (if (dark) Color(0xFFB8A8FF) else Color(0xFF5E5CE6)) else accent
                val col = baseCol.copy(alpha = twinkle * if (dark) 0.65f else 0.50f)
                val r = pt.size * dpPx * (0.85f + 0.25f * twinkle)
                when (pt.kind) {
                    0 -> drawCircle(color = col, radius = r, center = pos)
                    1 -> drawWelcomeSparkle(pos, r * 1.65f, col)
                    else -> {
                        rotate(degrees = angle * 180f / PI.toFloat(), pivot = pos) {
                            drawRoundRect(
                                color = col,
                                topLeft = Offset(pos.x - r * 1.6f, pos.y - r * 0.55f),
                                size = Size(r * 3.2f, r * 1.1f),
                                cornerRadius = CornerRadius(r * 0.55f, r * 0.55f),
                            )
                        }
                    }
                }
            }
        }

        // 4. Central Apple-style rounded squircle tile
        val morphPulse = if (!reducedMotion && morphing) 1f + 0.055f * sin(morphT * PI.toFloat()) else 1f
        val tileSize = 72f * dpPx * morphPulse
        val tileTopLeft = Offset(c.x - tileSize * 0.5f, c.y - tileSize * 0.5f)
        val corner = CornerRadius(20f * dpPx, 20f * dpPx)

        // Soft drop shadow
        drawRoundRect(
            color = Color.Black.copy(alpha = if (dark) 0.28f else 0.10f),
            topLeft = tileTopLeft + Offset(0f, 4f * dpPx),
            size = Size(tileSize, tileSize),
            cornerRadius = corner,
        )
        val showingBrand = (!morphing && currentIdx == 0) ||
            (morphing && ((morphT < 0.5f && currentIdx == 0) || (morphT >= 0.5f && nextIdx == 0)))
        val tileBg = if (dark) {
            if (showingBrand) Color(0xFF232838) else Color(0xFF1E2536)
        } else {
            if (showingBrand) Color(0xFFF4EFE6) else Color(0xFFF3F7FF)
        }
        drawRoundRect(
            color = tileBg,
            topLeft = tileTopLeft,
            size = Size(tileSize, tileSize),
            cornerRadius = corner,
        )
        drawRoundRect(
            color = accent.copy(alpha = if (dark) (0.30f + 0.12f * breathe) else (0.18f + 0.10f * breathe)),
            topLeft = tileTopLeft,
            size = Size(tileSize, tileSize),
            cornerRadius = corner,
            style = Stroke(width = 1.1f * dpPx),
        )

        // 5. Kinetic pure-vector emblem morph
        val boxPx = 38f * dpPx
        if (reducedMotion || !morphing) {
            drawWelcomeEmblem(currentIdx, c, boxPx, 1f, 1f, 0f, dark, accent)
        } else {
            if (morphT < 0.46f) {
                val u = (morphT / 0.46f).coerceIn(0f, 1f)
                val ease = u * u
                drawWelcomeEmblem(currentIdx, c, boxPx, 1f - 0.42f * ease, 1f - ease, -22f * ease, dark, accent)
            }
            if (morphT > 0.28f) {
                val u = ((morphT - 0.28f) / 0.72f).coerceIn(0f, 1f)
                val overshoot = 1f + 0.12f * sin(u * PI.toFloat()) * (1f - u * 0.45f)
                val easeOut = 1f - (1f - u).pow(3)
                val sc = (0.48f + 0.52f * easeOut) * overshoot
                drawWelcomeEmblem(nextIdx, c, boxPx, sc, (u * 1.45f).coerceIn(0f, 1f), 26f * (1f - easeOut), dark, accent)
            }
        }
    }
}

private fun DrawScope.drawWelcomeSparkle(center: Offset, radius: Float, color: Color) {
    val inner = radius * 0.28f
    val path = Path().apply {
        moveTo(center.x, center.y - radius)
        quadraticTo(center.x + inner * 0.4f, center.y - inner * 0.4f, center.x + radius, center.y)
        quadraticTo(center.x + inner * 0.4f, center.y + inner * 0.4f, center.x, center.y + radius)
        quadraticTo(center.x - inner * 0.4f, center.y + inner * 0.4f, center.x - radius, center.y)
        quadraticTo(center.x - inner * 0.4f, center.y - inner * 0.4f, center.x, center.y - radius)
        close()
    }
    drawPath(path, color = color)
}

private fun DrawScope.drawWelcomeEmblem(
    index: Int,
    center: Offset,
    boxSize: Float,
    emblemScale: Float,
    alpha: Float,
    rotDeg: Float,
    dark: Boolean,
    accent: Color,
) {
    val a = alpha.coerceIn(0f, 1f)
    if (a <= 0.01f) return
    val u = boxSize / 24f
    translate(left = center.x, top = center.y) {
        rotate(degrees = rotDeg, pivot = Offset.Zero) {
            scale(scaleX = emblemScale, scaleY = emblemScale, pivot = Offset.Zero) {
                when (index) {
                    0 -> {
                        val ink = (if (dark) Color(0xFFF0F3FA) else Color(0xFF182544)).copy(alpha = a)
                        val stroke = Stroke(width = 3.1f * u, cap = StrokeCap.Round, join = StrokeJoin.Round)
                        val topLink = Path().apply {
                            moveTo(2.5f * u, -7.2f * u)
                            lineTo(-4.0f * u, -7.2f * u)
                            quadraticTo(-8.2f * u, -7.2f * u, -8.2f * u, -3.0f * u)
                            lineTo(-8.2f * u, 0.6f * u)
                            quadraticTo(-8.2f * u, 3.8f * u, -4.5f * u, 3.8f * u)
                            lineTo(-1.2f * u, 3.8f * u)
                        }
                        val botLink = Path().apply {
                            moveTo(-2.5f * u, 7.2f * u)
                            lineTo(4.0f * u, 7.2f * u)
                            quadraticTo(8.2f * u, 7.2f * u, 8.2f * u, 3.0f * u)
                            lineTo(8.2f * u, -0.6f * u)
                            quadraticTo(8.2f * u, -3.8f * u, 4.5f * u, -3.8f * u)
                            lineTo(1.2f * u, -3.8f * u)
                        }
                        drawPath(topLink, color = ink, style = stroke)
                        drawPath(botLink, color = ink, style = stroke)
                    }
                    1 -> {
                        val col = accent.copy(alpha = a)
                        val tri = Path().apply {
                            moveTo(-5.5f * u, -7.2f * u)
                            lineTo(7.5f * u, 0f)
                            lineTo(-5.5f * u, 7.2f * u)
                            close()
                        }
                        drawPath(tri, color = accent.copy(alpha = a * if (dark) 0.25f else 0.14f))
                        drawPath(tri, color = col, style = Stroke(width = 2.2f * u, cap = StrokeCap.Round, join = StrokeJoin.Round))
                    }
                    2 -> {
                        val col = accent.copy(alpha = a)
                        val stroke = Stroke(width = 2.2f * u, cap = StrokeCap.Round, join = StrokeJoin.Round)
                        drawArc(
                            color = col,
                            startAngle = -165f,
                            sweepAngle = 140f,
                            useCenter = false,
                            topLeft = Offset(-7.8f * u, -7.8f * u),
                            size = Size(15.6f * u, 15.6f * u),
                            style = stroke,
                        )
                        drawArc(
                            color = col,
                            startAngle = 15f,
                            sweepAngle = 140f,
                            useCenter = false,
                            topLeft = Offset(-7.8f * u, -7.8f * u),
                            size = Size(15.6f * u, 15.6f * u),
                            style = stroke,
                        )
                        val a1 = Path().apply {
                            moveTo(4.6f * u, -6.5f * u)
                            lineTo(7.6f * u, -3.6f * u)
                            lineTo(3.8f * u, -2.5f * u)
                        }
                        val a2 = Path().apply {
                            moveTo(-4.6f * u, 6.5f * u)
                            lineTo(-7.6f * u, 3.6f * u)
                            lineTo(-3.8f * u, 2.5f * u)
                        }
                        drawPath(a1, color = col, style = stroke)
                        drawPath(a2, color = col, style = stroke)
                    }
                    else -> {
                        val col = accent.copy(alpha = a)
                        val stroke = Stroke(width = 2.0f * u, cap = StrokeCap.Round, join = StrokeJoin.Round)
                        val hex = Path().apply {
                            moveTo(0f, -8.5f * u)
                            lineTo(7.8f * u, -4.2f * u)
                            lineTo(7.8f * u, 4.2f * u)
                            lineTo(0f, 8.5f * u)
                            lineTo(-7.8f * u, 4.2f * u)
                            lineTo(-7.8f * u, -4.2f * u)
                            close()
                        }
                        drawPath(hex, color = accent.copy(alpha = a * if (dark) 0.22f else 0.12f))
                        drawPath(hex, color = col, style = stroke)
                        drawLine(col, Offset(-7.8f * u, -4.2f * u), Offset(0f, 0.2f * u), strokeWidth = 2.0f * u, cap = StrokeCap.Round)
                        drawLine(col, Offset(7.8f * u, -4.2f * u), Offset(0f, 0.2f * u), strokeWidth = 2.0f * u, cap = StrokeCap.Round)
                        drawLine(col, Offset(0f, 0.2f * u), Offset(0f, 8.5f * u), strokeWidth = 2.0f * u, cap = StrokeCap.Round)
                    }
                }
            }
        }
    }
}

@Composable
private fun WelcomeFeatureRow(
    icon: SharedIconId,
    title: String,
    subtitle: String,
    highlighted: Boolean = false,
) {
    val palette = LocalGlassPalette.current
    val badgeBg by animateColorAsState(
        targetValue = if (highlighted) {
            palette.accent.copy(alpha = if (palette.dark) 0.30f else 0.19f)
        } else {
            palette.accent.copy(alpha = if (palette.dark) 0.20f else 0.11f)
        },
        animationSpec = tween(260),
        label = "welcomeBadgeBg",
    )
    val badgeBorder by animateColorAsState(
        targetValue = if (highlighted) palette.accent.copy(alpha = 0.55f) else Color.Transparent,
        animationSpec = tween(260),
        label = "welcomeBadgeBorder",
    )
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.Top,
        horizontalArrangement = Arrangement.spacedBy(16.dp),
    ) {
        Box(
            modifier = Modifier
                .size(44.dp)
                .clip(RoundedCornerShape(13.dp))
                .background(badgeBg)
                .border(1.5.dp, badgeBorder, RoundedCornerShape(13.dp)),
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
