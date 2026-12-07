package stsync.android.ui

import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateDpAsState
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.lerp
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.positionChange
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Adaptive switch that renders an interactive draggable iOS 26 / AndroidLiquidGlass
 * toggle (press & horizontal drag with live track color lerp + zero-blur AGSL
 * refractive droplet lens) when [UiMaterial.Glass] is active, and a crisp native
 * Material3 [Switch] in [UiMaterial.Classic] mode.
 */
@Composable
fun GlassSwitch(
    checked: Boolean,
    onCheckedChange: (Boolean) -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
) {
    val palette = LocalGlassPalette.current
    val isGlass = LocalUiMaterial.current == UiMaterial.Glass
    val reducedMotion = LocalReducedMotion.current

    if (!isGlass) {
        // Clean Classic iOS-style solid toggle (fixed thumb size, smooth spring slide,
        // no Material3 press-jump quirk).
        val classicTrackW = 52.dp
        val classicTrackH = 30.dp
        val classicThumbSize = 24.dp
        val classicPad = 3.dp
        val classicThumbOffset by animateDpAsState(
            targetValue = if (checked) (classicTrackW - classicThumbSize - classicPad) else classicPad,
            animationSpec = if (reducedMotion) {
                tween(120)
            } else {
                spring(
                    dampingRatio = Spring.DampingRatioNoBouncy,
                    stiffness = Spring.StiffnessMedium,
                )
            },
            label = "classicSwitchOffset",
        )
        val classicTrackColor by animateColorAsState(
            targetValue = when {
                !enabled -> palette.switchOffTrack.copy(alpha = 0.5f)
                checked -> palette.switchOnTrack
                else -> palette.switchOffTrack
            },
            animationSpec = tween(180),
            label = "classicSwitchTrack",
        )
        val classicTrackShape = RoundedCornerShape(classicTrackH / 2)
        val classicThumbShape = RoundedCornerShape(classicThumbSize / 2)
        Box(
            modifier = modifier
                .size(width = classicTrackW, height = classicTrackH)
                .clip(classicTrackShape)
                .background(classicTrackColor)
                .clickable(
                    interactionSource = remember { MutableInteractionSource() },
                    indication = null,
                    enabled = enabled,
                    onClick = { onCheckedChange(!checked) },
                ),
            contentAlignment = Alignment.CenterStart,
        ) {
            Box(
                modifier = Modifier
                    .offset(x = classicThumbOffset)
                    .size(classicThumbSize)
                    .shadow(
                        elevation = 2.dp,
                        shape = classicThumbShape,
                        ambientColor = Color.Black.copy(alpha = 0.14f),
                        spotColor = Color.Black.copy(alpha = 0.18f),
                    )
                    .clip(classicThumbShape)
                    .background(palette.switchThumb),
            )
        }
        return
    }

    val density = LocalDensity.current
    val haptic = LocalHapticFeedback.current
    val latestChecked by rememberUpdatedState(checked)
    val latestOnCheckedChange by rememberUpdatedState(onCheckedChange)

    val trackWidth = 58.dp
    val trackHeight = 32.dp
    val restThumbW = 28.dp
    val restThumbH = 24.dp
    val pad = 4.dp

    var isPressed by remember { mutableStateOf(false) }
    var dragFraction by remember { mutableStateOf<Float?>(null) }

    val targetFraction = dragFraction ?: if (checked) 1f else 0f
    val visualFraction by animateFloatAsState(
        targetValue = targetFraction,
        animationSpec = if (dragFraction != null || reducedMotion) {
            tween(16)
        } else {
            spring(
                dampingRatio = Spring.DampingRatioNoBouncy,
                stiffness = Spring.StiffnessMedium,
            )
        },
        label = "glassSwitchFraction",
    )

    val thumbWidth by animateDpAsState(
        targetValue = if (isPressed && !reducedMotion) 44.dp else restThumbW,
        animationSpec = spring(
            dampingRatio = Spring.DampingRatioMediumBouncy,
            stiffness = Spring.StiffnessMedium,
        ),
        label = "glassSwitchThumbW",
    )
    val thumbHeight by animateDpAsState(
        targetValue = if (isPressed && !reducedMotion) 36.dp else restThumbH,
        animationSpec = spring(
            dampingRatio = Spring.DampingRatioMediumBouncy,
            stiffness = Spring.StiffnessMedium,
        ),
        label = "glassSwitchThumbH",
    )

    val offColor = if (palette.dark) Color.White.copy(alpha = 0.16f) else Color(0xFF787880).copy(alpha = 0.22f)
    val onColor = palette.switchOnTrack.copy(alpha = if (palette.dark) 0.90f else 0.95f)
    val liveTrackColor = if (!enabled) {
        offColor.copy(alpha = 0.5f)
    } else {
        lerp(offColor, onColor, visualFraction.coerceIn(0f, 1f))
    }

    val trackBackdrop = rememberLiquidBackdropState()
    val trackShape = RoundedCornerShape(trackHeight / 2)
    val thumbShape = RoundedCornerShape(thumbHeight / 2)

    val travelPx = with(density) { (trackWidth - restThumbW - pad * 2).toPx().coerceAtLeast(1f) }
    val touchSlopPx = with(density) { 4.dp.toPx() }

    Box(
        modifier = modifier
            .size(width = trackWidth, height = trackHeight)
            .graphicsLayer { clip = false }
            .pointerInput(enabled, travelPx) {
                if (!enabled) return@pointerInput
                awaitEachGesture {
                    val down = awaitFirstDown(requireUnconsumed = false)
                    isPressed = true
                    val startFrac = if (latestChecked) 1f else 0f
                    var totalDx = 0f
                    var dragged = false
                    var lastHalf = startFrac >= 0.5f

                    while (true) {
                        val event = awaitPointerEvent()
                        val change = event.changes.firstOrNull { it.id == down.id } ?: break
                        if (!change.pressed) {
                            break
                        }
                        val dx = change.positionChange().x
                        totalDx += dx
                        if (!dragged && abs(totalDx) > touchSlopPx) {
                            dragged = true
                        }
                        if (dragged) {
                            change.consume()
                            val nextFrac = (startFrac + totalDx / travelPx).coerceIn(0f, 1f)
                            dragFraction = nextFrac
                            val nowHalf = nextFrac >= 0.5f
                            if (nowHalf != lastHalf) {
                                lastHalf = nowHalf
                                haptic.performHapticFeedback(HapticFeedbackType.TextHandleMove)
                            }
                        }
                    }

                    val finalChecked = if (dragged) {
                        (dragFraction ?: startFrac) >= 0.5f
                    } else {
                        !latestChecked
                    }
                    isPressed = false
                    dragFraction = null
                    if (finalChecked != latestChecked) {
                        latestOnCheckedChange(finalChecked)
                    }
                }
            },
        contentAlignment = Alignment.Center,
    ) {
        // Layer 1: Track recorded into local liquid backdrop for real AGSL refraction
        Box(
            modifier = Modifier
                .size(width = trackWidth, height = trackHeight)
                .liquidBackdropSource(trackBackdrop)
                .clip(trackShape)
                .background(liveTrackColor)
                .border(
                    width = 0.8.dp,
                    brush = Brush.verticalGradient(
                        colors = listOf(
                            Color.Black.copy(alpha = if (palette.dark) 0.22f else 0.08f),
                            Color.White.copy(alpha = if (palette.dark) 0.14f else 0.45f),
                        ),
                    ),
                    shape = trackShape,
                ),
        )

        // Layer 2: Draggable Liquid Glass thumb (bulges outside track bounds when pressed/dragging)
        val restStartX = with(density) { pad.toPx() }
        val thumbCenterX = restStartX + with(density) { (restThumbW / 2).toPx() } + visualFraction * travelPx
        val thumbWpx = with(density) { thumbWidth.toPx() }
        val offsetX = (thumbCenterX - thumbWpx / 2f).roundToInt()

        Box(
            modifier = Modifier
                .align(Alignment.CenterStart)
                .offset { IntOffset(offsetX, 0) }
                .size(width = thumbWidth, height = thumbHeight)
                .graphicsLayer { clip = false },
        ) {
            if (isPressed && !reducedMotion) {
                LiquidGlassContainer(
                    shape = thumbShape,
                    cornerRadius = thumbHeight / 2,
                    blurRadius = 0.dp,
                    refractionHeight = 14.dp,
                    refractionAmount = 22.dp,
                    magnification = 0.16f,
                    tintColor = Color.White.copy(alpha = if (palette.dark) 0.10f else 0.16f),
                    backdropOverride = trackBackdrop,
                    modifier = Modifier
                        .fillMaxSize()
                        .shadow(
                            elevation = 8.dp,
                            shape = thumbShape,
                            ambientColor = Color.Black.copy(alpha = 0.16f),
                            spotColor = Color.Black.copy(alpha = 0.22f),
                        )
                        .border(
                            width = 1.dp,
                            brush = Brush.verticalGradient(
                                listOf(
                                    Color.White.copy(alpha = if (palette.dark) 0.48f else 0.92f),
                                    Color.White.copy(alpha = if (palette.dark) 0.12f else 0.25f),
                                ),
                            ),
                            shape = thumbShape,
                        ),
                ) {}
            } else {
                Box(
                    modifier = Modifier
                        .fillMaxSize()
                        .shadow(
                            elevation = 3.dp,
                            shape = thumbShape,
                            ambientColor = Color.Black.copy(alpha = 0.15f),
                            spotColor = Color.Black.copy(alpha = 0.18f),
                        )
                        .clip(thumbShape)
                        .background(
                            Brush.verticalGradient(
                                listOf(
                                    Color.White.copy(alpha = 0.99f),
                                    Color.White.copy(alpha = if (palette.dark) 0.86f else 0.90f),
                                ),
                            ),
                        )
                        .border(
                            width = 0.8.dp,
                            brush = Brush.verticalGradient(
                                listOf(
                                    Color.White.copy(alpha = 0.95f),
                                    Color.White.copy(alpha = 0.30f),
                                ),
                            ),
                            shape = thumbShape,
                        ),
                )
            }
        }
    }
}

/**
 * Adaptive segmented control that supports press-and-drag scrubbing with a live
 * zero-blur AGSL refractive magnifying lens droplet (matching the bottom navigation
 * bar in [UiMaterial.Glass] mode), and a clean solid pill in [UiMaterial.Classic] mode.
 */
@Composable
fun GlassSegmentedControl(
    options: List<String>,
    selectedIndex: Int,
    onSelect: (Int) -> Unit,
    modifier: Modifier = Modifier,
) {
    if (options.isEmpty()) return
    val palette = LocalGlassPalette.current
    val isGlass = LocalUiMaterial.current == UiMaterial.Glass
    val reducedMotion = LocalReducedMotion.current
    val clampedIndex = selectedIndex.coerceIn(0, options.lastIndex)

    if (!isGlass) {
        BoxWithConstraints(
            modifier = modifier
                .fillMaxWidth()
                .height(44.dp)
                .clip(RoundedCornerShape(14.dp))
                .background(palette.solidBackground)
                .padding(4.dp),
        ) {
            val segmentWidth = maxWidth / options.size
            val thumbOffsetX by animateDpAsState(
                targetValue = segmentWidth * clampedIndex,
                animationSpec = if (reducedMotion) tween(120) else spring(
                    dampingRatio = Spring.DampingRatioNoBouncy,
                    stiffness = Spring.StiffnessMedium,
                ),
                label = "classicSegOffset",
            )
            Box(
                modifier = Modifier
                    .offset(x = thumbOffsetX)
                    .width(segmentWidth)
                    .fillMaxHeight()
                    .clip(RoundedCornerShape(10.dp))
                    .background(palette.solidSurface),
            )
            Row(
                modifier = Modifier.fillMaxSize(),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                options.forEachIndexed { idx, label ->
                    val selected = idx == clampedIndex
                    Box(
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxHeight()
                            .clip(RoundedCornerShape(10.dp))
                            .clickable(
                                interactionSource = remember { MutableInteractionSource() },
                                indication = null,
                                onClick = { onSelect(idx) },
                            ),
                        contentAlignment = Alignment.Center,
                    ) {
                        Text(
                            text = label,
                            style = MaterialTheme.typography.labelLarge,
                            fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                            color = if (selected) palette.accent else palette.textSecondary,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                }
            }
        }
        return
    }

    val density = LocalDensity.current
    val haptic = LocalHapticFeedback.current
    val latestOnSelect by rememberUpdatedState(onSelect)
    val latestCount by rememberUpdatedState(options.size)

    var isPressed by remember { mutableStateOf(false) }
    var dragSlot by remember { mutableStateOf<Float?>(null) }

    val targetSlot = dragSlot ?: clampedIndex.toFloat()
    val visualSlot by animateFloatAsState(
        targetValue = targetSlot,
        animationSpec = if (dragSlot != null || reducedMotion) {
            tween(16)
        } else {
            spring(
                dampingRatio = Spring.DampingRatioNoBouncy,
                stiffness = Spring.StiffnessMedium,
            )
        },
        label = "glassSegSlot",
    )
    val dropletScaleX by animateFloatAsState(
        targetValue = if (isPressed && !reducedMotion) 1.08f else 1f,
        animationSpec = spring(
            dampingRatio = Spring.DampingRatioMediumBouncy,
            stiffness = Spring.StiffnessMedium,
        ),
        label = "glassSegScaleX",
    )
    val dropletScaleY by animateFloatAsState(
        targetValue = if (isPressed && !reducedMotion) 1.24f else 1f,
        animationSpec = spring(
            dampingRatio = Spring.DampingRatioMediumBouncy,
            stiffness = Spring.StiffnessMedium,
        ),
        label = "glassSegScaleY",
    )

    val outerShape = RoundedCornerShape(23.dp)
    val thumbShape = RoundedCornerShape(19.dp)
    val trackPad = 4.dp
    val segBackdrop = rememberLiquidBackdropState()
    val activeHighlightIndex = visualSlot.roundToInt().coerceIn(0, options.lastIndex)

    BoxWithConstraints(
        modifier = modifier
            .fillMaxWidth()
            .height(46.dp)
            .graphicsLayer { clip = false }
            .pointerInput(options.size) {
                awaitEachGesture {
                    val down = awaitFirstDown(requireUnconsumed = false)
                    val padPx = with(density) { trackPad.toPx() }
                    val usableW = (size.width - padPx * 2f).coerceAtLeast(1f)
                    val segW = usableW / latestCount
                    isPressed = true

                    fun slotFromX(x: Float): Float =
                        ((x - padPx) / segW - 0.5f).coerceIn(0f, (latestCount - 1).toFloat())

                    var currentSlot = slotFromX(down.position.x)
                    var lastSnap = currentSlot.roundToInt()
                    dragSlot = currentSlot

                    while (true) {
                        val event = awaitPointerEvent()
                        val change = event.changes.firstOrNull { it.id == down.id } ?: break
                        if (!change.pressed) break
                        change.consume()
                        currentSlot = slotFromX(change.position.x)
                        dragSlot = currentSlot
                        val snap = currentSlot.roundToInt()
                        if (snap != lastSnap) {
                            lastSnap = snap
                            haptic.performHapticFeedback(HapticFeedbackType.TextHandleMove)
                        }
                    }

                    val finalIdx = currentSlot.roundToInt().coerceIn(0, latestCount - 1)
                    isPressed = false
                    dragSlot = null
                    latestOnSelect(finalIdx)
                }
            },
    ) {
        val innerWidth = (maxWidth - trackPad * 2).coerceAtLeast(1.dp)
        val segmentWidth = innerWidth / options.size
        val thumbOffsetX = trackPad + segmentWidth * visualSlot

        // Layer 1 (recorded into local backdrop): frosted track + resting pill + option labels
        Box(
            modifier = Modifier
                .fillMaxSize()
                .liquidBackdropSource(segBackdrop)
                .clip(outerShape)
                .background(
                    if (palette.dark) {
                        Brush.verticalGradient(
                            colors = listOf(Color.White.copy(alpha = 0.07f), Color.White.copy(alpha = 0.04f)),
                        )
                    } else {
                        Brush.verticalGradient(
                            colors = listOf(Color(0xFF787880).copy(alpha = 0.12f), Color(0xFF787880).copy(alpha = 0.08f)),
                        )
                    },
                )
                .border(
                    width = 0.75.dp,
                    brush = Brush.verticalGradient(
                        colors = if (palette.dark) {
                            listOf(Color.White.copy(alpha = 0.10f), Color.White.copy(alpha = 0.04f))
                        } else {
                            listOf(Color.Black.copy(alpha = 0.06f), Color.White.copy(alpha = 0.72f))
                        },
                    ),
                    shape = outerShape,
                ),
        ) {
            // Resting glossy capsule behind labels when not actively dragging
            if (!isPressed || reducedMotion) {
                Box(
                    modifier = Modifier
                        .offset(x = thumbOffsetX)
                        .padding(vertical = trackPad)
                        .width(segmentWidth)
                        .fillMaxHeight()
                        .shadow(
                            elevation = if (palette.dark) 2.dp else 4.dp,
                            shape = thumbShape,
                            ambientColor = Color.Black.copy(alpha = if (palette.dark) 0.24f else 0.10f),
                            spotColor = Color.Black.copy(alpha = if (palette.dark) 0.30f else 0.14f),
                        )
                        .clip(thumbShape)
                        .background(
                            Brush.verticalGradient(
                                colors = if (palette.dark) {
                                    listOf(Color.White.copy(alpha = 0.16f), Color.White.copy(alpha = 0.10f))
                                } else {
                                    listOf(Color.White.copy(alpha = 0.95f), Color.White.copy(alpha = 0.78f))
                                },
                            ),
                        )
                        .border(
                            width = 0.8.dp,
                            brush = Brush.verticalGradient(
                                colors = if (palette.dark) {
                                    listOf(Color.White.copy(alpha = 0.18f), Color.White.copy(alpha = 0.05f))
                                } else {
                                    listOf(Color.White.copy(alpha = 0.96f), Color.White.copy(alpha = 0.35f))
                                },
                            ),
                            shape = thumbShape,
                        ),
                )
            }

            // Segment labels
            Row(
                modifier = Modifier
                    .fillMaxSize()
                    .padding(trackPad),
                horizontalArrangement = Arrangement.Start,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                options.forEachIndexed { index, label ->
                    val selected = index == activeHighlightIndex
                    val selectedColor = if (palette.dark) palette.textPrimary else palette.accent
                    val textColor by animateColorAsState(
                        targetValue = if (selected) selectedColor else palette.textSecondary,
                        animationSpec = tween(160),
                        label = "glassSegLabel$index",
                    )
                    Box(
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxHeight(),
                        contentAlignment = Alignment.Center,
                    ) {
                        Text(
                            text = label,
                            style = MaterialTheme.typography.labelLarge,
                            fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                            color = textColor,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                }
            }
        }

        // Layer 2: Live zero-blur AGSL refractive magnifying droplet overlaid during press/drag
        if (isPressed && !reducedMotion) {
            LiquidGlassContainer(
                shape = thumbShape,
                cornerRadius = 19.dp,
                blurRadius = 0.dp,
                refractionHeight = 14.dp,
                refractionAmount = 22.dp,
                magnification = 0.12f,
                tintColor = Color.White.copy(alpha = if (palette.dark) 0.08f else 0.14f),
                backdropOverride = segBackdrop,
                modifier = Modifier
                    .offset(x = thumbOffsetX)
                    .padding(vertical = trackPad)
                    .width(segmentWidth)
                    .fillMaxHeight()
                    .graphicsLayer {
                        scaleX = dropletScaleX
                        scaleY = dropletScaleY
                        clip = false
                    }
                    .shadow(
                        elevation = 8.dp,
                        shape = thumbShape,
                        ambientColor = Color.Black.copy(alpha = 0.14f),
                        spotColor = Color.Black.copy(alpha = 0.18f),
                    )
                    .border(
                        width = 0.9.dp,
                        brush = Brush.verticalGradient(
                            colors = listOf(
                                Color.White.copy(alpha = if (palette.dark) 0.34f else 0.92f),
                                Color.White.copy(alpha = if (palette.dark) 0.08f else 0.22f),
                            ),
                        ),
                        shape = thumbShape,
                    ),
            ) {}
        }
    }
}
