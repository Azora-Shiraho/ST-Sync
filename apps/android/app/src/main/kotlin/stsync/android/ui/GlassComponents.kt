package stsync.android.ui

import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsPressedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CheckboxDefaults
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationBarItemDefaults
import androidx.compose.material3.Badge
import androidx.compose.material3.BadgedBox
import androidx.compose.material3.NavigationBarDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.zIndex
import androidx.compose.ui.draw.blur
import androidx.compose.ui.draw.BlurredEdgeTreatment
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.TransformOrigin
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.rotate
import androidx.compose.ui.graphics.drawscope.translate
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.paneTitle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.graphics.Shape as FoundationShape
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// Reusable translucent material. Three tiers encode hierarchy: structure bars,
// content cards and floating surfaces. API 31+ blurs a sampled copy of the
// aurora background through RenderEffect; older versions fall back to the same
// gradient plus a stronger tint and highlight edge.
@Composable
fun GlassSurface(
    tier: GlassTier,
    modifier: Modifier = Modifier,
    shape: FoundationShape = RoundedCornerShape(tier.corner.dp),
    contentPadding: PaddingValues = PaddingValues(horizontal = 20.dp, vertical = 18.dp),
    content: @Composable ColumnScope.() -> Unit,
) {
    val palette = LocalGlassPalette.current
    val material = LocalUiMaterial.current
    if (material == UiMaterial.Classic) {
        // Classic solid material: no background sampling, no blur, no highlight.
        val classicShape = shape
        Box(
            modifier
                .shadow(
                    elevation = 3.dp,
                    shape = classicShape,
                    clip = false,
                    ambientColor = palette.shadow,
                    spotColor = palette.shadow,
                )
                .clip(classicShape)
                .background(palette.solidSurface)
                .border(1.dp, palette.hairline, classicShape),
        ) {
            Column(modifier = Modifier.padding(contentPadding), content = content)
        }
        return
    }
    val blurSupported = LocalBlurSupported.current
    val rootSize = LocalAuroraSize.current
    var position by remember { mutableStateOf(Offset.Zero) }
    Box(
        modifier
            .onGloballyPositioned { position = it.localToRoot(Offset.Zero) }
            .shadow(
                elevation = tier.elevation.dp,
                shape = shape,
                clip = false,
                ambientColor = palette.shadow,
                spotColor = palette.shadow,
            )
            .clip(shape),
    ) {
        val backdrop = Modifier.matchParentSize()
        val blurred = if (blurSupported) {
            backdrop.blur(tier.blur.dp, BlurredEdgeTreatment.Unbounded)
        } else {
            backdrop
        }
        Box(blurred) {
            Canvas(Modifier.fillMaxSize()) {
                translate(-position.x, -position.y) {
                    drawAuroraBackground(rootSize, palette)
                }
            }
        }
        val tint = when (tier) {
            GlassTier.Structure -> palette.structureTint
            GlassTier.Content -> palette.contentTint
            GlassTier.Floating -> palette.floatingTint
        }
        Box(Modifier.matchParentSize().background(tint))
        Box(
            Modifier.matchParentSize().background(
                Brush.verticalGradient(
                    0f to Color.White.copy(alpha = if (palette.dark) 0.10f else 0.24f),
                    0.32f to Color.Transparent,
                    1f to if (palette.dark) Color.Black.copy(alpha = 0.16f) else Color(0x0D1B3355),
                ),
            ),
        )
        Box(
            Modifier.matchParentSize().border(
                width = 1.dp,
                brush = Brush.verticalGradient(listOf(palette.borderTop, palette.borderBottom)),
                shape = shape,
            ),
        )
        Column(modifier = Modifier.padding(contentPadding), content = content)
    }
}

@Composable
fun AuroraBackground(modifier: Modifier = Modifier, content: @Composable BoxScope.() -> Unit) {
    val palette = LocalGlassPalette.current
    val material = LocalUiMaterial.current
    if (material == UiMaterial.Classic) {
        Box(modifier.fillMaxSize().background(palette.solidBackground)) { content() }
        return
    }
    val density = LocalDensity.current
    BoxWithConstraints(modifier.fillMaxSize()) {
        val size = with(density) { Size(maxWidth.toPx(), maxHeight.toPx()) }
        CompositionLocalProvider(LocalAuroraSize provides size) {
            Box(
                Modifier
                    .fillMaxSize()
                    .background(Brush.verticalGradient(listOf(palette.backgroundTop, palette.backgroundBottom))),
            ) {
                Canvas(Modifier.fillMaxSize()) { drawAuroraGlow(size, palette) }
                content()
            }
        }
    }
}

private fun DrawScope.drawAuroraGlow(size: Size, palette: GlassPalette) {
    drawRect(Brush.verticalGradient(listOf(palette.backgroundTop, palette.backgroundBottom), endY = size.height))
    fun glow(color: Color, x: Float, y: Float, radius: Float) {
        if (radius <= 0f) return
        drawRect(Brush.radialGradient(listOf(color, Color.Transparent), center = Offset(x, y), radius = radius))
    }
    val extent = maxOf(size.width, size.height)
    glow(palette.auroraA, size.width * 0.16f, size.height * 0.08f, extent * 0.85f)
    glow(palette.auroraB, size.width * 0.98f, size.height * 0.28f, extent * 0.72f)
    glow(palette.auroraC, size.width * 0.28f, size.height * 0.98f, extent * 0.80f)
}

private fun DrawScope.drawAuroraBackground(size: Size, palette: GlassPalette) {
    if (size.width <= 0f || size.height <= 0f) return
    drawRect(Brush.verticalGradient(listOf(palette.backgroundTop, palette.backgroundBottom), endY = size.height))
    fun glow(color: Color, x: Float, y: Float, radius: Float) {
        if (radius <= 0f) return
        drawRect(Brush.radialGradient(listOf(color, Color.Transparent), center = Offset(x, y), radius = radius))
    }
    val extent = maxOf(size.width, size.height)
    glow(palette.auroraA, size.width * 0.16f, size.height * 0.08f, extent * 0.85f)
    glow(palette.auroraB, size.width * 0.98f, size.height * 0.28f, extent * 0.72f)
    glow(palette.auroraC, size.width * 0.28f, size.height * 0.98f, extent * 0.80f)
}

enum class StatusTone { Connected, Waiting, Idle, Error }

@Composable
fun StatusPill(text: String, tone: StatusTone) {
    val palette = LocalGlassPalette.current
    val color = when (tone) {
        StatusTone.Connected -> palette.success
        StatusTone.Waiting -> palette.warning
        StatusTone.Idle -> palette.textSecondary
        StatusTone.Error -> palette.danger
    }
    Surface(
        shape = CircleShape,
        color = if (LocalUiMaterial.current == UiMaterial.Classic) palette.solidSurface else palette.pillBackground,
        border = androidx.compose.foundation.BorderStroke(1.dp, palette.hairline),
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 12.dp, vertical = 7.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Box(Modifier.size(8.dp).background(color, CircleShape))
            Spacer(Modifier.width(7.dp))
            Text(text, style = MaterialTheme.typography.labelMedium, color = palette.textPrimary)
        }
    }
}

@Composable
fun GlassHeader(
    title: String,
    subtitle: String? = null,
    statusText: String? = null,
    statusTone: StatusTone = StatusTone.Idle,
    onBack: (() -> Unit)? = null,
) {
    val palette = LocalGlassPalette.current
    GlassSurface(
        tier = GlassTier.Structure,
        modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 8.dp),
        contentPadding = PaddingValues(horizontal = 16.dp, vertical = 14.dp),
    ) {
        if (onBack != null) {
            TextButton(
                onClick = onBack,
                modifier = Modifier.heightIn(min = 48.dp),
                contentPadding = PaddingValues(horizontal = 4.dp),
            ) {
                Text("返回", style = MaterialTheme.typography.labelLarge, color = palette.accent)
            }
        }
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(
                text = title,
                style = MaterialTheme.typography.headlineSmall,
                color = palette.textPrimary,
                modifier = Modifier.weight(1f, fill = false),
            )
            if (statusText != null) {
                Spacer(Modifier.width(10.dp))
                StatusPill(statusText, statusTone)
            }
        }
        if (subtitle != null) {
            Spacer(Modifier.height(4.dp))
            Text(subtitle, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
        }
    }
}

@Composable
fun GlassScaffold(
    title: String,
    onBack: (() -> Unit)? = null,
    actions: @Composable RowScope.() -> Unit = {},
    pageActions: (@Composable () -> Unit)? = null,
    content: @Composable ColumnScope.() -> Unit,
) {
    val isGlass = LocalUiMaterial.current == UiMaterial.Glass
    if (isGlass) {
        val scaffoldBackdrop = rememberLiquidBackdropState()
        Box(Modifier.fillMaxSize().semantics { paneTitle = title }) {
            AuroraBackground(Modifier.fillMaxSize().liquidBackdropSource(scaffoldBackdrop)) {
                Column(
                    modifier = Modifier
                        .fillMaxSize()
                        .verticalScroll(rememberScrollState())
                        .statusBarsPadding()
                        .padding(start = 20.dp, end = 20.dp, top = 76.dp, bottom = if (onBack == null) 104.dp else 20.dp),
                    verticalArrangement = Arrangement.spacedBy(18.dp),
                ) {
                    content()
                    if (pageActions != null) {
                        Column(
                            Modifier.fillMaxWidth().imePadding(),
                            verticalArrangement = Arrangement.spacedBy(12.dp),
                        ) {
                            pageActions()
                        }
                    }
                    Spacer(Modifier.height(8.dp))
                }
            }
            CompositionLocalProvider(LocalLiquidBackdrop provides scaffoldBackdrop) {
                GlassTopAppBar(
                    title = title,
                    onBack = onBack,
                    actions = actions,
                    modifier = Modifier
                        .align(Alignment.TopCenter)
                        .fillMaxWidth()
                        .statusBarsPadding()
                        .zIndex(2f),
                )
            }
        }
        return
    }

    AuroraBackground {
        Column(Modifier.fillMaxSize().semantics { paneTitle = title }) {
            // Keep scrolled row semantics below the fixed app bar.
            GlassTopAppBar(
                title = title,
                onBack = onBack,
                actions = actions,
                modifier = Modifier.fillMaxWidth().statusBarsPadding().zIndex(1f),
            )
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f)
                    .verticalScroll(rememberScrollState())
                    .padding(horizontal = 20.dp, vertical = 12.dp),
                verticalArrangement = Arrangement.spacedBy(18.dp),
            ) {
                content()
                // Page actions scroll with their context; only navigation stays at the bottom.
                if (pageActions != null) {
                    Column(Modifier.fillMaxWidth().imePadding(),
                        verticalArrangement = Arrangement.spacedBy(12.dp)) {
                        pageActions()
                    }
                }
                Spacer(Modifier.height(8.dp))
            }
        }
    }
}

@Composable
fun GlassTopAppBar(
    title: String,
    onBack: (() -> Unit)? = null,
    actions: @Composable RowScope.() -> Unit = {},
    modifier: Modifier = Modifier,
) {
    val palette = LocalGlassPalette.current
    val isGlass = LocalUiMaterial.current == UiMaterial.Glass
    if (isGlass) {
        Row(
            modifier = modifier.padding(horizontal = 16.dp, vertical = 8.dp).heightIn(min = 52.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            if (onBack != null) {
                val interaction = remember { MutableInteractionSource() }
                val pressed by interaction.collectIsPressedAsState()
                val pressScale by animateFloatAsState(
                    targetValue = if (pressed) 1.14f else 1f,
                    animationSpec = spring(dampingRatio = 0.62f, stiffness = 460f),
                    label = "back-glass-scale",
                )
                LiquidGlassContainer(
                    shape = CircleShape,
                    cornerRadius = 24.dp,
                    blurRadius = 3.dp,
                    refractionHeight = 16.dp,
                    refractionAmount = if (pressed) 32.dp else 24.dp,
                    magnification = if (pressed) 0.16f else 0.06f,
                    elevation = 10.dp,
                    modifier = Modifier
                        .size(48.dp)
                        .graphicsLayer {
                            scaleX = pressScale
                            scaleY = pressScale
                        },
                ) {
                    Box(
                        modifier = Modifier
                            .fillMaxSize()
                            .clickable(
                                interactionSource = interaction,
                                indication = null,
                                role = Role.Button,
                                onClickLabel = "返回",
                                onClick = onBack,
                            )
                            .semantics { contentDescription = "返回" },
                        contentAlignment = Alignment.Center,
                    ) {
                        Canvas(Modifier.size(22.dp)) { drawChevron(palette.textPrimary, forward = false) }
                    }
                }
            }
            Text(
                text = title,
                style = if (onBack == null) MaterialTheme.typography.headlineMedium
                else MaterialTheme.typography.titleLarge,
                color = palette.textPrimary,
                modifier = Modifier
                    .weight(1f)
                    .padding(start = if (onBack == null) 4.dp else 0.dp)
                    .semantics { heading() },
            )
            Row(verticalAlignment = Alignment.CenterVertically, content = actions)
        }
        return
    }
    Row(
        modifier = modifier.padding(horizontal = 20.dp, vertical = 8.dp).heightIn(min = 56.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (onBack != null) {
            Box(
                modifier = Modifier
                    .size(48.dp)
                    .clip(CircleShape)
                    .clickable(role = Role.Button, onClickLabel = "返回", onClick = onBack)
                    .semantics { contentDescription = "返回" },
                contentAlignment = Alignment.Center,
            ) {
                Canvas(Modifier.size(22.dp)) { drawChevron(palette.textPrimary, forward = false) }
            }
        }
        Text(
            text = title,
            style = if (onBack == null) MaterialTheme.typography.headlineMedium
            else MaterialTheme.typography.titleLarge,
            color = palette.textPrimary,
            modifier = Modifier.weight(1f).padding(start = if (onBack == null) 0.dp else 4.dp, end = 8.dp).semantics { heading() },
        )
        Row(verticalAlignment = Alignment.CenterVertically, content = actions)
    }
}

@Composable
fun SettingsAction(onClick: () -> Unit) {
    val palette = LocalGlassPalette.current
    Box(
        modifier = Modifier
            .size(48.dp)
            .clip(CircleShape)
            .clickable(role = Role.Button, onClickLabel = "设置", onClick = onClick)
            .semantics { contentDescription = "设置" },
        contentAlignment = Alignment.Center,
    ) {
        Canvas(Modifier.size(24.dp)) { drawSettingsGlyph(palette.textPrimary) }
    }
}

@Composable
fun AppBottomNavigation(
    selected: String,
    attentionCount: Int,
    onSelect: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    val palette = LocalGlassPalette.current
    val material = LocalUiMaterial.current
    val items = listOf("tavern" to "酒馆", "devices" to "同步", "runtime" to "环境", "settings" to "设置")

    if (material == UiMaterial.Glass) {
        val inSettings = selected == "settings" || selected == "activity"
        val reducedMotion = LocalReducedMotion.current
        val activeItems = if (inSettings) items else listOf("tavern" to "酒馆", "devices" to "同步", "runtime" to "环境")
        val selectedIndex = items.indexOfFirst { (key, _) ->
            selected == key || (key == "settings" && selected == "activity")
        }.coerceIn(0, activeItems.lastIndex)

        val mergeProgress by animateFloatAsState(
            targetValue = if (inSettings) 1f else 0f,
            animationSpec = if (reducedMotion) {
                androidx.compose.animation.core.snap()
            } else {
                spring(dampingRatio = 0.86f, stiffness = 340f)
            },
            label = "liquid-nav-merge",
        )
        val clampedMerge = mergeProgress.coerceIn(0f, 1f)

        var isInteracting by remember { mutableStateOf(false) }
        var dragIndex by remember { mutableStateOf(selectedIndex.toFloat()) }
        LaunchedEffect(selectedIndex, activeItems.size, isInteracting) {
            if (!isInteracting) {
                dragIndex = selectedIndex.toFloat()
            }
        }
        val animatedIndex by animateFloatAsState(
            targetValue = dragIndex.coerceIn(0f, (activeItems.size - 1).toFloat()),
            animationSpec = if (reducedMotion) {
                androidx.compose.animation.core.snap()
            } else if (isInteracting) {
                spring(dampingRatio = 0.85f, stiffness = 1200f)
            } else {
                spring(dampingRatio = 0.76f, stiffness = 400f)
            },
            label = "liquid-tab-index",
        )
        val lensProgress by animateFloatAsState(
            targetValue = if (isInteracting) 1f else 0f,
            animationSpec = if (reducedMotion) {
                androidx.compose.animation.core.snap()
            } else {
                spring(dampingRatio = 0.78f, stiffness = 380f)
            },
            label = "liquid-lens-progress",
        )
        val clampedLens = lensProgress.coerceIn(0f, 1f)
        val lensScale = 1f + 0.18f * clampedLens
        val lensMagnification = 0.18f * clampedLens
        val barBackdrop = rememberLiquidBackdropState()

        val settingsInteraction = remember { MutableInteractionSource() }
        val settingsPressed by settingsInteraction.collectIsPressedAsState()
        val settingsScale by animateFloatAsState(
            targetValue = if (settingsPressed) 1.16f else 1.0f,
            animationSpec = spring(dampingRatio = 0.68f, stiffness = 460f),
            label = "liquid-settings-scale",
        )

        BoxWithConstraints(
            modifier = modifier
                .fillMaxWidth()
                .padding(horizontal = 20.dp, vertical = 12.dp),
        ) {
            val splitWidth = minOf(236.dp, (maxWidth - 72.dp).coerceAtLeast(180.dp))
            val mergedWidth = minOf(284.dp, maxWidth)
            val pillWidth = androidx.compose.ui.unit.lerp(splitWidth, mergedWidth, clampedMerge)
            val centerX = ((maxWidth - pillWidth) / 2f).coerceAtLeast(0.dp)
            val pillX = androidx.compose.ui.unit.lerp(0.dp, centerX, clampedMerge)

            // Primary pill: left-aligned (3 tabs) in 酒馆/同步/环境, smoothly glides to center (4 tabs) in 设置
            LiquidGlassContainer(
                shape = CircleShape,
                cornerRadius = 30.dp,
                blurRadius = 3.5.dp,
                refractionHeight = 18.dp,
                refractionAmount = 30.dp,
                magnification = 0.04f,
                elevation = 14.dp,
                modifier = Modifier
                    .align(Alignment.CenterStart)
                    .offset { androidx.compose.ui.unit.IntOffset(pillX.roundToPx(), 0) }
                    .width(pillWidth),
            ) {
                BoxWithConstraints(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(60.dp)
                        .padding(horizontal = 5.dp)
                        .pointerInput(activeItems.size) {
                            awaitPointerEventScope {
                                while (true) {
                                    val down = awaitPointerEvent(PointerEventPass.Initial)
                                        .changes.firstOrNull { it.pressed } ?: continue
                                    val tabWidth = (size.width.toFloat() / activeItems.size).coerceAtLeast(1f)
                                    isInteracting = true
                                    dragIndex = ((down.position.x / tabWidth) - 0.5f)
                                        .coerceIn(0f, (activeItems.size - 1).toFloat())
                                    while (true) {
                                        val event = awaitPointerEvent(PointerEventPass.Initial)
                                        val change = event.changes.firstOrNull() ?: break
                                        if (!change.pressed) {
                                            val target = kotlin.math.round(dragIndex)
                                                .toInt()
                                                .coerceIn(0, activeItems.lastIndex)
                                            isInteracting = false
                                            dragIndex = target.toFloat()
                                            onSelect(activeItems[target].first)
                                            break
                                        }
                                        dragIndex = ((change.position.x / tabWidth) - 0.5f)
                                            .coerceIn(0f, (activeItems.size - 1).toFloat())
                                        change.consume()
                                    }
                                }
                            }
                        },
                ) {
                    val totalSlots = 3f + clampedMerge
                    val slotWidth = maxWidth / totalSlots
                    val clampedIndex = animatedIndex.coerceIn(0f, (totalSlots - 1f).coerceAtLeast(0f))
                    val indicatorOffsetX = slotWidth * clampedIndex
                    val activeIndex = kotlin.math.round(clampedIndex).toInt().coerceIn(0, activeItems.lastIndex)

                    // Resting translucent glass capsule sits BEHIND icons & labels and smoothly hands off to the active lens
                    Box(
                        modifier = Modifier
                            .align(Alignment.CenterStart)
                            .offset {
                                androidx.compose.ui.unit.IntOffset(indicatorOffsetX.roundToPx(), 0)
                            }
                            .graphicsLayer {
                                alpha = (1f - clampedLens * 0.65f).coerceIn(0.35f, 1f)
                                scaleX = 1f + 0.08f * clampedLens
                                scaleY = 1f + 0.08f * clampedLens
                            }
                            .width(slotWidth)
                            .height(50.dp)
                            .clip(CircleShape)
                            .background(
                                Brush.verticalGradient(
                                    if (palette.dark) {
                                        listOf(
                                            Color.White.copy(alpha = 0.20f),
                                            palette.accent.copy(alpha = 0.22f),
                                        )
                                    } else {
                                        listOf(
                                            Color.White.copy(alpha = 0.58f),
                                            palette.accent.copy(alpha = 0.14f),
                                        )
                                    },
                                ),
                            )
                            .border(
                                width = 0.5.dp,
                                color = Color.White.copy(alpha = if (palette.dark) 0.18f else 0.48f),
                                shape = CircleShape,
                            ),
                    )

                    Row(
                        modifier = Modifier
                            .fillMaxSize()
                            .liquidBackdropSource(barBackdrop),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        items.forEachIndexed { idx, (key, label) ->
                            val isSettingsSlot = idx == 3
                            if (isSettingsSlot && clampedMerge <= 0.02f) return@forEachIndexed
                            val slotWeight = if (isSettingsSlot) clampedMerge.coerceAtLeast(0.01f) else 1f
                            val slotAlpha = if (isSettingsSlot) ((clampedMerge - 0.30f) / 0.70f).coerceIn(0f, 1f) else 1f
                            val slotScale = if (isSettingsSlot) 0.68f + 0.32f * clampedMerge else 1f
                            val isSelected = idx == activeIndex
                            Box(
                                modifier = Modifier
                                    .weight(slotWeight)
                                    .fillMaxSize()
                                    .graphicsLayer {
                                        alpha = slotAlpha
                                        scaleX = slotScale
                                        scaleY = slotScale
                                    },
                                contentAlignment = Alignment.Center,
                            ) {
                                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                                    if (key == "devices" && attentionCount > 0) {
                                        BadgedBox(badge = {
                                            Badge { Text(if (attentionCount > 9) "9+" else attentionCount.toString()) }
                                        }) {
                                            TabGlyph(key, isSelected)
                                        }
                                    } else {
                                        TabGlyph(key, isSelected)
                                    }
                                    Spacer(Modifier.height(2.dp))
                                    Text(
                                        text = label,
                                        style = MaterialTheme.typography.labelSmall,
                                        maxLines = 1,
                                        softWrap = false,
                                        color = if (isSelected) palette.accent else palette.textSecondary,
                                    )
                                }
                            }
                        }
                    }

                    // Crystal-clear zero-blur magnifying lens droplet smoothly swells in on press/drag and melts back on release
                    if (clampedLens > 0.01f) {
                        LiquidGlassContainer(
                            shape = CircleShape,
                            cornerRadius = 25.dp,
                            blurRadius = 0.dp,
                            refractionHeight = (16f * clampedLens).dp,
                            refractionAmount = (34f * clampedLens).dp,
                            magnification = lensMagnification,
                            tintColor = Color.White.copy(alpha = (if (palette.dark) 0.12f else 0.08f) * clampedLens),
                            elevation = 0.dp,
                            backdropOverride = barBackdrop,
                            modifier = Modifier
                                .align(Alignment.CenterStart)
                                .offset {
                                    androidx.compose.ui.unit.IntOffset(indicatorOffsetX.roundToPx(), 0)
                                }
                                .graphicsLayer {
                                    alpha = clampedLens
                                    scaleX = lensScale
                                    scaleY = lensScale
                                }
                                .width(slotWidth)
                                .height(50.dp),
                        ) {}
                    }
                }
            }

            // Detached right-edge Settings orb: physically glides into/out of the 4th slot of the main pill
            val orbAlpha = (1f - clampedMerge * 1.45f).coerceIn(0f, 1f)
            if (orbAlpha > 0.01f) {
                val orbRestX = (maxWidth - 60.dp).coerceAtLeast(0.dp)
                val orbMergedX = (pillX + pillWidth - 60.dp).coerceAtLeast(0.dp)
                val orbX = androidx.compose.ui.unit.lerp(orbRestX, orbMergedX, clampedMerge)
                val orbScale = settingsScale * (1f - clampedMerge * 0.18f)
                LiquidGlassContainer(
                    shape = CircleShape,
                    cornerRadius = 30.dp,
                    blurRadius = 3.dp,
                    refractionHeight = 18.dp,
                    refractionAmount = if (settingsPressed) 34.dp else 26.dp,
                    magnification = if (settingsPressed) 0.18f else 0.06f,
                    elevation = 14.dp,
                    modifier = Modifier
                        .align(Alignment.CenterStart)
                        .offset { androidx.compose.ui.unit.IntOffset(orbX.roundToPx(), 0) }
                        .size(60.dp)
                        .graphicsLayer {
                            alpha = orbAlpha
                            scaleX = orbScale
                            scaleY = orbScale
                        },
                ) {
                    Box(
                        modifier = Modifier
                            .fillMaxSize()
                            .clickable(
                                enabled = !inSettings,
                                interactionSource = settingsInteraction,
                                indication = null,
                                role = Role.Tab,
                                onClickLabel = "设置",
                                onClick = { onSelect("settings") },
                            ),
                        contentAlignment = Alignment.Center,
                    ) {
                        TabGlyph("settings", false)
                    }
                }
            }
        }
        return
    }

    // Classic edge-to-edge bar anchors the destinations without a floating card.
    Surface(modifier = modifier, color = palette.solidSurface, tonalElevation = 0.dp) {
      Column {
        HorizontalDivider(color = palette.hairline)
        NavigationBar(
            containerColor = Color.Transparent,
            contentColor = palette.textPrimary,
            tonalElevation = 0.dp,
            windowInsets = NavigationBarDefaults.windowInsets,
        ) {
            items.forEach { (key, label) ->
                val isSelected = selected == key || (key == "settings" && selected == "activity")
                NavigationBarItem(
                    selected = isSelected,
                    onClick = { onSelect(key) },
                    icon = {
                        if (key == "devices" && attentionCount > 0) {
                            BadgedBox(badge = {
                                Badge { Text(if (attentionCount > 9) "9+" else attentionCount.toString()) }
                            }) {
                                TabGlyph(key, isSelected)
                            }
                        } else {
                            TabGlyph(key, isSelected)
                        }
                    },
                    label = { Text(label) },
                    alwaysShowLabel = true,
                    colors = NavigationBarItemDefaults.colors(
                        selectedIconColor = palette.accent,
                        selectedTextColor = palette.accent,
                        indicatorColor = palette.accent.copy(alpha = 0.14f),
                        unselectedIconColor = palette.textSecondary,
                        unselectedTextColor = palette.textSecondary,
                    ),
                )
            }
        }
    }
  }
}

@Composable
private fun TabGlyph(section: String, selected: Boolean) {
    val palette = LocalGlassPalette.current
    val color = if (selected) palette.accent else palette.textSecondary
    Canvas(Modifier.size(24.dp)) {
        when (section) {
            "devices" -> {
                val stroke = size.minDimension * 0.09f
                drawRoundRect(
                    color = color,
                    topLeft = Offset(size.width * 0.16f, size.height * 0.14f),
                    size = Size(size.width * 0.68f, size.height * 0.57f),
                    cornerRadius = androidx.compose.ui.geometry.CornerRadius(size.minDimension * 0.08f),
                    style = Stroke(stroke),
                )
                drawLine(color, Offset(size.width * 0.5f, size.height * 0.72f), Offset(size.width * 0.5f, size.height * 0.84f), stroke)
                drawLine(color, Offset(size.width * 0.32f, size.height * 0.87f), Offset(size.width * 0.68f, size.height * 0.87f), stroke)
            }
            "activity" -> {
                val points = listOf(
                    Offset(size.width * 0.10f, size.height * 0.56f),
                    Offset(size.width * 0.31f, size.height * 0.56f),
                    Offset(size.width * 0.43f, size.height * 0.28f),
                    Offset(size.width * 0.58f, size.height * 0.75f),
                    Offset(size.width * 0.72f, size.height * 0.43f),
                    Offset(size.width * 0.90f, size.height * 0.43f),
                )
                points.zipWithNext().forEach { (from, to) ->
                    drawLine(color, from, to, strokeWidth = size.minDimension * 0.10f)
                }
            }
            "tavern" -> {
                val stroke = size.minDimension * 0.09f
                drawRoundRect(
                    color = color,
                    topLeft = Offset(size.width * 0.18f, size.height * 0.24f),
                    size = Size(size.width * 0.64f, size.height * 0.61f),
                    cornerRadius = androidx.compose.ui.geometry.CornerRadius(size.minDimension * 0.08f),
                    style = Stroke(stroke),
                )
                drawLine(color, Offset(size.width * 0.18f, size.height * 0.45f), Offset(size.width * 0.82f, size.height * 0.45f), stroke)
                drawLine(color, Offset(size.width * 0.5f, size.height * 0.45f), Offset(size.width * 0.5f, size.height * 0.85f), stroke)
            }
            "runtime" -> {
                val stroke = size.minDimension * 0.09f
                drawRoundRect(
                    color = color,
                    topLeft = Offset(size.width * 0.16f, size.height * 0.18f),
                    size = Size(size.width * 0.68f, size.height * 0.64f),
                    cornerRadius = androidx.compose.ui.geometry.CornerRadius(size.minDimension * 0.10f),
                    style = Stroke(stroke),
                )
                drawLine(color, Offset(size.width * 0.30f, size.height * 0.38f), Offset(size.width * 0.44f, size.height * 0.50f), stroke, cap = androidx.compose.ui.graphics.StrokeCap.Round)
                drawLine(color, Offset(size.width * 0.44f, size.height * 0.50f), Offset(size.width * 0.30f, size.height * 0.62f), stroke, cap = androidx.compose.ui.graphics.StrokeCap.Round)
                drawLine(color, Offset(size.width * 0.50f, size.height * 0.62f), Offset(size.width * 0.68f, size.height * 0.62f), stroke, cap = androidx.compose.ui.graphics.StrokeCap.Round)
            }
            else -> drawSettingsGlyph(color)
        }
    }
}

@Composable
fun SectionHeader(title: String, actionText: String? = null, onAction: (() -> Unit)? = null) {
    val palette = LocalGlassPalette.current
    Row(
        modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            text = title,
            style = MaterialTheme.typography.titleMedium.copy(fontWeight = FontWeight.SemiBold),
            color = palette.textPrimary,
            modifier = Modifier.weight(1f),
        )
        if (actionText != null && onAction != null) {
            GlassTextButton(text = actionText, onClick = onAction)
        }
    }
}

@Composable
fun SectionCaption(text: String) {
    val palette = LocalGlassPalette.current
    Text(
        text = text,
        style = MaterialTheme.typography.bodySmall,
        color = palette.textSecondary,
        modifier = Modifier.padding(horizontal = 16.dp),
    )
}

@Composable
fun ListGroup(modifier: Modifier = Modifier, content: @Composable ColumnScope.() -> Unit) {
    val palette = LocalGlassPalette.current
    val glass = LocalUiMaterial.current == UiMaterial.Glass
    val shape = RoundedCornerShape(if (glass) 18.dp else 12.dp)
    if (glass) {
        Column(
            modifier = modifier
                .fillMaxWidth()
                .clip(shape)
                .background(if (palette.dark) palette.solidSurface.copy(alpha = 0.68f) else Color.White.copy(alpha = 0.72f))
                .border(
                    width = 1.dp,
                    brush = Brush.verticalGradient(
                        listOf(
                            Color.White.copy(alpha = if (palette.dark) 0.22f else 0.85f),
                            palette.hairline,
                        ),
                    ),
                    shape = shape,
                ),
            content = content,
        )
    } else {
        Column(
            modifier = modifier
                .fillMaxWidth()
                .clip(shape)
                .background(palette.solidSurface)
                .border(1.dp, palette.hairline, shape),
            content = content,
        )
    }
}

@Composable
fun RowDivider() {
    val palette = LocalGlassPalette.current
    Box(
        Modifier
            .fillMaxWidth()
            .padding(start = 16.dp, end = 16.dp)
            .height(1.dp)
            .background(palette.hairline),
    )
}

@Composable
fun ListRow(
    title: String,
    subtitle: String? = null,
    onClick: (() -> Unit)? = null,
    danger: Boolean = false,
    leading: (@Composable () -> Unit)? = null,
    trailing: (@Composable () -> Unit)? = null,
) {
    val palette = LocalGlassPalette.current
    val largeText = LocalDensity.current.fontScale >= 1.7f
    androidx.compose.foundation.layout.BoxWithConstraints(
        modifier = Modifier
            .fillMaxWidth()
            .heightIn(min = 56.dp)
            .then(
                if (onClick != null) {
                    Modifier.clickable(role = Role.Button, onClickLabel = title, onClick = onClick)
                } else Modifier,
            )
            .padding(horizontal = 16.dp, vertical = 10.dp),
    ) {
        val stackTrailing = largeText || maxWidth < 320.dp
        val rowContent: @Composable RowScope.() -> Unit = {
            if (leading != null) {
                leading()
                Spacer(Modifier.width(12.dp))
            }
            Column(Modifier.weight(1f)) {
                Text(
                    text = title,
                    style = MaterialTheme.typography.titleMedium,
                    color = if (danger) palette.danger else palette.textPrimary,
                )
                if (subtitle != null) {
                    Spacer(Modifier.height(2.dp))
                    Text(subtitle, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                }
            }
            if (!stackTrailing && trailing != null) {
                Spacer(Modifier.width(10.dp))
                trailing()
            }
        }
        if (stackTrailing && trailing != null) {
            Column(Modifier.fillMaxWidth()) {
                Row(verticalAlignment = Alignment.CenterVertically, content = rowContent)
                Spacer(Modifier.height(8.dp))
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.End) { trailing() }
            }
        } else {
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, content = rowContent)
        }
    }
}

@Composable
fun TrailingChevron() {
    val palette = LocalGlassPalette.current
    Canvas(Modifier.size(16.dp)) { drawChevron(palette.textSecondary, forward = true) }
}

@Composable
fun StatusDot(tone: StatusTone, size: Dp = 10.dp) {
    val palette = LocalGlassPalette.current
    val color = when (tone) {
        StatusTone.Connected -> palette.success
        StatusTone.Waiting -> palette.warning
        StatusTone.Idle -> palette.textSecondary
        StatusTone.Error -> palette.danger
    }
    Box(Modifier.size(size).background(color, CircleShape))
}

@Composable
fun EmptyState(text: String, actionText: String? = null, onAction: (() -> Unit)? = null) {
    val palette = LocalGlassPalette.current
    Row(
        modifier = Modifier.fillMaxWidth().heightIn(min = 56.dp).padding(horizontal = 16.dp, vertical = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        StatusDot(StatusTone.Idle, 8.dp)
        Spacer(Modifier.width(10.dp))
        Text(
            text = text,
            style = MaterialTheme.typography.bodySmall,
            color = palette.textSecondary,
            modifier = Modifier.weight(1f),
        )
        if (actionText != null && onAction != null) {
            GlassTextButton(text = actionText, onClick = onAction)
        }
    }
}

@Composable
fun CodeGrid(code: String) {
    val palette = LocalGlassPalette.current
    Column(
        modifier = Modifier.fillMaxWidth(),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        code.filterNot { it.isWhitespace() }.chunked(4).forEach { group ->
            Text(
                text = group.map { it }.joinToString(" "),
                style = MaterialTheme.typography.headlineMedium.copy(letterSpacing = 4.sp),
                color = palette.textPrimary,
                modifier = Modifier.padding(vertical = 2.dp),
            )
        }
    }
}

private fun DrawScope.drawChevron(color: Color, forward: Boolean) {
    val stroke = size.minDimension * 0.12f
    val left = if (forward) size.width * 0.32f else size.width * 0.62f
    val right = if (forward) size.width * 0.66f else size.width * 0.38f
    val top = size.height * 0.30f
    val bottom = size.height * 0.70f
    drawLine(color, Offset(left, top), Offset(right, size.height / 2), strokeWidth = stroke)
    drawLine(color, Offset(right, size.height / 2), Offset(left, bottom), strokeWidth = stroke)
}

private fun DrawScope.drawSettingsGlyph(color: Color) {
    val center = Offset(size.width / 2, size.height / 2)
    val outer = size.minDimension * 0.30f
    val stroke = size.minDimension * 0.085f
    drawCircle(color, radius = outer, center = center, style = Stroke(stroke))
    drawCircle(color, radius = outer * 0.38f, center = center, style = Stroke(stroke))
    for (index in 0 until 8) {
        rotate(degrees = index * 45f, pivot = center) {
            drawLine(
                color,
                start = Offset(center.x, center.y - outer - stroke),
                end = Offset(center.x, center.y - outer * 0.75f),
                strokeWidth = stroke,
            )
        }
    }
}

@Composable
fun SectionTitle(text: String, subtitle: String? = null) {
    val palette = LocalGlassPalette.current
    Column {
        Text(text, style = MaterialTheme.typography.titleLarge, color = palette.textPrimary)
        if (subtitle != null) {
            Spacer(Modifier.height(2.dp))
            Text(subtitle, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
        }
    }
}

@Composable
fun GlassPrimaryButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    leadingIcon: (@Composable () -> Unit)? = null,
) {
    val palette = LocalGlassPalette.current
    Button(
        onClick = onClick,
        enabled = enabled,
        shape = RoundedCornerShape(16.dp),
        colors = ButtonDefaults.buttonColors(
            containerColor = palette.accent,
            contentColor = palette.onAccent,
            disabledContainerColor = palette.disabledBg,
            disabledContentColor = palette.disabledText,
        ),
        contentPadding = PaddingValues(horizontal = 20.dp, vertical = 12.dp),
        modifier = modifier.defaultMinSize(minHeight = 48.dp),
    ) {
        if (leadingIcon != null) {
            leadingIcon()
            Spacer(Modifier.width(8.dp))
        }
        Text(text, style = MaterialTheme.typography.labelLarge)
    }
}

@Composable
fun GlassSecondaryButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
) {
    val palette = LocalGlassPalette.current
    OutlinedButton(
        onClick = onClick,
        enabled = enabled,
        shape = RoundedCornerShape(16.dp),
        colors = ButtonDefaults.outlinedButtonColors(
            contentColor = palette.accent,
            disabledContainerColor = palette.disabledBg,
            disabledContentColor = palette.disabledText,
        ),
        border = androidx.compose.foundation.BorderStroke(1.dp, palette.hairline),
        contentPadding = PaddingValues(horizontal = 18.dp, vertical = 12.dp),
        modifier = modifier.defaultMinSize(minHeight = 48.dp),
    ) {
        Text(text, style = MaterialTheme.typography.labelLarge)
    }
}

@Composable
fun GlassTextButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    danger: Boolean = false,
) {
    val palette = LocalGlassPalette.current
    TextButton(
        onClick = onClick,
        enabled = enabled,
        modifier = modifier.defaultMinSize(minHeight = 48.dp),
        contentPadding = PaddingValues(horizontal = 12.dp, vertical = 10.dp),
    ) {
        Text(
            text,
            style = MaterialTheme.typography.labelLarge,
            color = when {
                !enabled -> palette.textSecondary
                danger -> palette.danger
                else -> palette.accent
            },
        )
    }
}

@Composable
fun StateChip(text: String, tone: StatusTone) {
    val palette = LocalGlassPalette.current
    val color = when (tone) {
        StatusTone.Connected -> palette.success
        StatusTone.Waiting -> palette.warning
        StatusTone.Idle -> palette.textSecondary
        StatusTone.Error -> palette.danger
    }
    Row(
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Box(
            Modifier
                .size(8.dp)
                .clip(CircleShape)
                .background(color),
        )
        Text(
            text,
            style = MaterialTheme.typography.labelMedium,
            color = if (tone == StatusTone.Idle) palette.textSecondary else color,
        )
    }
}

@Composable
fun GlassFileRow(
    title: String,
    subtitle: String,
    stateText: String,
    tone: StatusTone,
    selected: Boolean,
    enabled: Boolean,
    onToggle: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .heightIn(min = 48.dp)
            .clip(RoundedCornerShape(14.dp))
            .clickable(enabled = enabled, onClick = onToggle)
            .padding(vertical = 6.dp, horizontal = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Checkbox(
            checked = selected,
            onCheckedChange = { onToggle() },
            enabled = enabled,
            colors = CheckboxDefaults.colors(
                checkedColor = palette.accent,
                uncheckedColor = palette.textSecondary,
                checkmarkColor = palette.onAccent,
            ),
        )
        Spacer(Modifier.width(6.dp))
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.bodyMedium, color = palette.textPrimary)
            Text(subtitle, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
        }
        Spacer(Modifier.width(8.dp))
        StateChip(stateText, tone)
    }
}

@Composable
fun GlassTaskRow(title: String, detail: String, stateText: String, tone: StatusTone) {
    val palette = LocalGlassPalette.current
    Row(
        modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp).padding(vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.bodyMedium, color = palette.textPrimary)
            if (detail.isNotEmpty()) {
                Text(detail, style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
            }
        }
        Spacer(Modifier.width(8.dp))
        StateChip(stateText, tone)
    }
}

@Composable
fun GlassProgressBar(progress: Float, modifier: Modifier = Modifier) {
    val palette = LocalGlassPalette.current
    LinearProgressIndicator(
        progress = { progress.coerceIn(0f, 1f) },
        modifier = modifier.fillMaxWidth().height(8.dp).clip(CircleShape),
        color = palette.accent,
        trackColor = palette.hairline,
    )
}

@Composable
fun GlassDivider() {
    val palette = LocalGlassPalette.current
    HorizontalDivider(modifier = Modifier.padding(vertical = 4.dp), color = palette.hairline)
}

// Materialize entry: the surface scales and fades in from its current value.
// With reduced motion enabled only a short fade remains.
@Composable
fun GlassEnter(modifier: Modifier = Modifier, content: @Composable () -> Unit) {
    val palette = LocalGlassPalette.current
    val reducedMotion = LocalReducedMotion.current
    var visible by remember { mutableStateOf(false) }
    val progress by animateFloatAsState(
        targetValue = if (visible) 1f else 0f,
        animationSpec = if (reducedMotion) {
            tween(durationMillis = 140)
        } else {
            spring(dampingRatio = Spring.DampingRatioNoBouncy, stiffness = Spring.StiffnessMediumLow)
        },
        label = "glass-materialize",
    )
    LaunchedEffect(Unit) { visible = true }
    Box(
        modifier.graphicsLayer {
            alpha = progress
            val scale = if (reducedMotion) 1f else 0.985f + 0.015f * progress
            scaleX = scale
            scaleY = scale
            transformOrigin = TransformOrigin(0.5f, 0f)
        },
    ) {
        content()
    }
}

@Composable
fun KeyValueRow(label: String, value: String, selectable: Boolean = false) {
    val palette = LocalGlassPalette.current
    Column(Modifier.fillMaxWidth().padding(vertical = 4.dp)) {
        Text(label, style = MaterialTheme.typography.labelMedium, color = palette.textSecondary)
        if (selectable) {
            androidx.compose.foundation.text.selection.SelectionContainer {
                Text(value, style = MaterialTheme.typography.bodySmall, color = palette.textPrimary)
            }
        } else {
            Text(value, style = MaterialTheme.typography.bodySmall, color = palette.textPrimary)
        }
    }
}
