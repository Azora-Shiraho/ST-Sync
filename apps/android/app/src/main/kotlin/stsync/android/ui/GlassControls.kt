package stsync.android.ui

import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateDpAsState
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsPressedAsState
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
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp

/**
 * Adaptive switch that renders an iOS 26-inspired Liquid Glass pill toggle
 * (translucent refractive droplet thumb with press-stretch & specular rim)
 * when [UiMaterial.Glass] is active, and a crisp native Material3 [Switch]
 * in [UiMaterial.Classic] mode.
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
        Switch(
            checked = checked,
            onCheckedChange = onCheckedChange,
            modifier = modifier,
            enabled = enabled,
            colors = SwitchDefaults.colors(
                checkedThumbColor = palette.switchThumb,
                checkedTrackColor = palette.switchOnTrack,
                uncheckedThumbColor = palette.switchThumb,
                uncheckedTrackColor = palette.switchOffTrack,
                uncheckedBorderColor = palette.hairline,
            ),
        )
        return
    }

    val interactionSource = remember { MutableInteractionSource() }
    val pressed by interactionSource.collectIsPressedAsState()

    val trackWidth = 56.dp
    val trackHeight = 32.dp
    val pad = 3.dp
    val thumbWidth by animateDpAsState(
        targetValue = if (pressed && !reducedMotion) 34.dp else 28.dp,
        animationSpec = spring(
            dampingRatio = Spring.DampingRatioMediumBouncy,
            stiffness = Spring.StiffnessMedium,
        ),
        label = "glassSwitchThumbW",
    )
    val thumbHeight by animateDpAsState(
        targetValue = if (pressed && !reducedMotion) 27.dp else 26.dp,
        animationSpec = spring(
            dampingRatio = Spring.DampingRatioMediumBouncy,
            stiffness = Spring.StiffnessMedium,
        ),
        label = "glassSwitchThumbH",
    )
    val targetOffset = if (checked) (trackWidth - pad - thumbWidth) else pad
    val thumbOffsetX by animateDpAsState(
        targetValue = targetOffset,
        animationSpec = if (reducedMotion) {
            tween(120)
        } else {
            spring(
                dampingRatio = Spring.DampingRatioNoBouncy,
                stiffness = Spring.StiffnessMedium,
            )
        },
        label = "glassSwitchOffset",
    )

    val trackColor by animateColorAsState(
        targetValue = when {
            !enabled -> palette.switchOffTrack.copy(alpha = 0.5f)
            checked -> palette.switchOnTrack.copy(alpha = if (palette.dark) 0.88f else 0.92f)
            else -> if (palette.dark) Color.White.copy(alpha = 0.16f) else Color(0xFF787880).copy(alpha = 0.20f)
        },
        animationSpec = tween(200),
        label = "glassSwitchTrack",
    )

    val trackShape = RoundedCornerShape(trackHeight / 2)
    val thumbShape = RoundedCornerShape(thumbHeight / 2)

    Box(
        modifier = modifier
            .size(width = trackWidth, height = trackHeight)
            .clip(trackShape)
            .background(trackColor)
            .border(
                width = 0.8.dp,
                brush = Brush.verticalGradient(
                    colors = listOf(
                        Color.Black.copy(alpha = if (palette.dark) 0.24f else 0.08f),
                        Color.White.copy(alpha = if (palette.dark) 0.14f else 0.45f),
                    ),
                ),
                shape = trackShape,
            )
            .clickable(
                interactionSource = interactionSource,
                indication = null,
                enabled = enabled,
                role = Role.Switch,
                onClick = { onCheckedChange(!checked) },
            ),
        contentAlignment = Alignment.CenterStart,
    ) {
        // Liquid Glass droplet thumb: translucent refractive glass when pressed,
        // glossy specular glass capsule when resting.
        val thumbFill = if (pressed) {
            Brush.verticalGradient(
                colors = listOf(
                    Color.White.copy(alpha = if (palette.dark) 0.55f else 0.72f),
                    Color.White.copy(alpha = if (palette.dark) 0.28f else 0.44f),
                ),
            )
        } else {
            Brush.verticalGradient(
                colors = listOf(
                    Color.White.copy(alpha = 0.98f),
                    Color.White.copy(alpha = if (palette.dark) 0.84f else 0.88f),
                ),
            )
        }
        val thumbRim = Brush.verticalGradient(
            colors = listOf(
                Color.White.copy(alpha = 0.95f),
                Color.White.copy(alpha = if (pressed) 0.55f else 0.30f),
            ),
        )
        Box(
            modifier = Modifier
                .offset(x = thumbOffsetX)
                .size(width = thumbWidth, height = thumbHeight)
                .shadow(
                    elevation = if (pressed) 6.dp else 3.dp,
                    shape = thumbShape,
                    ambientColor = Color.Black.copy(alpha = 0.16f),
                    spotColor = Color.Black.copy(alpha = 0.20f),
                )
                .clip(thumbShape)
                .background(thumbFill)
                .border(
                    width = if (pressed) 1.2.dp else 0.9.dp,
                    brush = thumbRim,
                    shape = thumbShape,
                ),
        )
    }
}

/**
 * Adaptive segmented control that renders a spring-sliding Liquid Glass capsule
 * with specular rim highlight and frosted translucent track when [UiMaterial.Glass]
 * is enabled, and a clean solid pill in [UiMaterial.Classic] mode.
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

    val outerShape = RoundedCornerShape(if (isGlass) 22.dp else 14.dp)
    val thumbShape = RoundedCornerShape(if (isGlass) 18.dp else 10.dp)
    val trackPad = 4.dp

    val trackModifier = if (isGlass) {
        Modifier
            .clip(outerShape)
            .background(
                Brush.verticalGradient(
                    colors = if (palette.dark) {
                        listOf(
                            Color.White.copy(alpha = 0.10f),
                            Color.White.copy(alpha = 0.06f),
                        )
                    } else {
                        listOf(
                            Color(0xFF787880).copy(alpha = 0.11f),
                            Color(0xFF787880).copy(alpha = 0.07f),
                        )
                    },
                ),
            )
            .border(
                width = 0.9.dp,
                brush = Brush.verticalGradient(
                    colors = if (palette.dark) {
                        listOf(Color.White.copy(alpha = 0.18f), Color.White.copy(alpha = 0.06f))
                    } else {
                        listOf(Color.Black.copy(alpha = 0.06f), Color.White.copy(alpha = 0.70f))
                    },
                ),
                shape = outerShape,
            )
    } else {
        Modifier
            .clip(outerShape)
            .background(palette.solidBackground)
    }

    BoxWithConstraints(
        modifier = modifier
            .fillMaxWidth()
            .height(44.dp)
            .then(trackModifier)
            .padding(trackPad),
    ) {
        val segmentWidth = maxWidth / options.size
        val thumbOffsetX by animateDpAsState(
            targetValue = segmentWidth * clampedIndex,
            animationSpec = if (reducedMotion) {
                tween(120)
            } else {
                spring(
                    dampingRatio = Spring.DampingRatioNoBouncy,
                    stiffness = Spring.StiffnessMedium,
                )
            },
            label = "glassSegmentedOffset",
        )

        // Sliding active thumb
        val thumbModifier = if (isGlass) {
            Modifier
                .offset(x = thumbOffsetX)
                .width(segmentWidth)
                .fillMaxHeight()
                .shadow(
                    elevation = 4.dp,
                    shape = thumbShape,
                    ambientColor = Color.Black.copy(alpha = 0.12f),
                    spotColor = Color.Black.copy(alpha = 0.16f),
                )
                .clip(thumbShape)
                .background(
                    Brush.verticalGradient(
                        colors = if (palette.dark) {
                            listOf(
                                Color.White.copy(alpha = 0.24f),
                                Color.White.copy(alpha = 0.13f),
                            )
                        } else {
                            listOf(
                                Color.White.copy(alpha = 0.94f),
                                Color.White.copy(alpha = 0.72f),
                            )
                        },
                    ),
                )
                .border(
                    width = 1.dp,
                    brush = Brush.verticalGradient(
                        colors = if (palette.dark) {
                            listOf(Color.White.copy(alpha = 0.42f), Color.White.copy(alpha = 0.12f))
                        } else {
                            listOf(Color.White.copy(alpha = 0.95f), Color.White.copy(alpha = 0.35f))
                        },
                    ),
                    shape = thumbShape,
                )
        } else {
            Modifier
                .offset(x = thumbOffsetX)
                .width(segmentWidth)
                .fillMaxHeight()
                .clip(thumbShape)
                .background(palette.solidSurface)
        }

        Box(modifier = thumbModifier)

        // Segment labels
        Row(
            modifier = Modifier.fillMaxSize(),
            horizontalArrangement = Arrangement.Start,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            options.forEachIndexed { index, label ->
                val selected = index == clampedIndex
                val textColor by animateColorAsState(
                    targetValue = if (selected) palette.accent else palette.textSecondary,
                    animationSpec = tween(180),
                    label = "glassSegmentedText$index",
                )
                Box(
                    modifier = Modifier
                        .weight(1f)
                        .fillMaxHeight()
                        .clip(thumbShape)
                        .clickable(
                            interactionSource = remember { MutableInteractionSource() },
                            indication = null,
                            onClick = { onSelect(index) },
                        ),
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
}
