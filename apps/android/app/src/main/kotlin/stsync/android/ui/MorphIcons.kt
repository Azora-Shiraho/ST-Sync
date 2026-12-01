package stsync.android.ui

import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.snap
import androidx.compose.animation.core.spring
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

private fun lerpF(a: Float, b: Float, t: Float): Float = a + (b - a) * t

private fun lerpPt(a: Offset, b: Offset, t: Float): Offset =
    Offset(lerpF(a.x, b.x, t), lerpF(a.y, b.y, t))

// Spring-driven vector morph between Play (triangle) and Stop (square).
@Composable
fun MorphPlayStopIcon(
    running: Boolean,
    color: Color,
    modifier: Modifier = Modifier,
    size: Dp = 18.dp,
) {
    val reducedMotion = LocalReducedMotion.current
    val progress by animateFloatAsState(
        targetValue = if (running) 1f else 0f,
        animationSpec = if (reducedMotion) snap() else spring(dampingRatio = 0.72f, stiffness = 420f),
        label = "morph-play-stop",
    )
    Canvas(modifier.size(size)) {
        val w = this.size.width
        val h = this.size.height
        val t = progress.coerceIn(0f, 1f)
        // Play triangle represented as a 4-point polygon (two right vertices collapse to apex)
        val p0 = lerpPt(Offset(w * 0.24f, h * 0.16f), Offset(w * 0.22f, h * 0.22f), t)
        val p1 = lerpPt(Offset(w * 0.84f, h * 0.50f), Offset(w * 0.78f, h * 0.22f), t)
        val p2 = lerpPt(Offset(w * 0.84f, h * 0.50f), Offset(w * 0.78f, h * 0.78f), t)
        val p3 = lerpPt(Offset(w * 0.24f, h * 0.84f), Offset(w * 0.22f, h * 0.78f), t)
        val path = Path().apply {
            moveTo(p0.x, p0.y)
            lineTo(p1.x, p1.y)
            lineTo(p2.x, p2.y)
            lineTo(p3.x, p3.y)
            close()
        }
        drawPath(
            path = path,
            color = color,
            style = Stroke(
                width = this.size.minDimension * 0.11f,
                cap = StrokeCap.Round,
                join = StrokeJoin.Round,
            ),
        )
    }
}

// Spring-driven vector morph between ChevronDown and ChevronUp.
@Composable
fun MorphChevronIcon(
    expanded: Boolean,
    color: Color,
    modifier: Modifier = Modifier,
    size: Dp = 18.dp,
) {
    val reducedMotion = LocalReducedMotion.current
    val progress by animateFloatAsState(
        targetValue = if (expanded) 1f else 0f,
        animationSpec = if (reducedMotion) snap() else spring(dampingRatio = 0.74f, stiffness = 440f),
        label = "morph-chevron",
    )
    Canvas(modifier.size(size)) {
        val w = this.size.width
        val h = this.size.height
        val t = progress.coerceIn(0f, 1f)
        val left = Offset(w * 0.22f, lerpF(h * 0.38f, h * 0.62f, t))
        val apex = Offset(w * 0.50f, lerpF(h * 0.64f, h * 0.36f, t))
        val right = Offset(w * 0.78f, lerpF(h * 0.38f, h * 0.62f, t))
        val path = Path().apply {
            moveTo(left.x, left.y)
            lineTo(apex.x, apex.y)
            lineTo(right.x, right.y)
        }
        drawPath(
            path = path,
            color = color,
            style = Stroke(
                width = this.size.minDimension * 0.11f,
                cap = StrokeCap.Round,
                join = StrokeJoin.Round,
            ),
        )
    }
}

// Spring-driven vector morph between Copy (overlapping sheets) and Checkmark.
@Composable
fun MorphCopyCheckIcon(
    copied: Boolean,
    color: Color,
    modifier: Modifier = Modifier,
    size: Dp = 18.dp,
) {
    val reducedMotion = LocalReducedMotion.current
    val progress by animateFloatAsState(
        targetValue = if (copied) 1f else 0f,
        animationSpec = if (reducedMotion) snap() else spring(dampingRatio = 0.70f, stiffness = 420f),
        label = "morph-copy-check",
    )
    Canvas(modifier.size(size)) {
        val w = this.size.width
        val h = this.size.height
        val t = progress.coerceIn(0f, 1f)
        val stroke = Stroke(
            width = this.size.minDimension * 0.10f,
            cap = StrokeCap.Round,
            join = StrokeJoin.Round,
        )
        // Primary polyline morphs from front sheet outline into checkmark
        val c0 = lerpPt(Offset(w * 0.36f, h * 0.36f), Offset(w * 0.20f, h * 0.54f), t)
        val c1 = lerpPt(Offset(w * 0.36f, h * 0.82f), Offset(w * 0.42f, h * 0.76f), t)
        val c2 = lerpPt(Offset(w * 0.82f, h * 0.82f), Offset(w * 0.82f, h * 0.28f), t)
        val primary = Path().apply {
            moveTo(c0.x, c0.y)
            lineTo(c1.x, c1.y)
            lineTo(c2.x, c2.y)
        }
        drawPath(primary, color = color, style = stroke)

        // Secondary copy sheet edges fade & collapse cleanly into the checkmark
        val secondaryAlpha = (1f - t * 1.4f).coerceIn(0f, 1f)
        if (secondaryAlpha > 0.01f) {
            val topRight = Path().apply {
                moveTo(w * 0.36f, h * 0.36f)
                lineTo(w * 0.82f, h * 0.36f)
                lineTo(w * 0.82f, h * 0.82f)
            }
            val backSheet = Path().apply {
                moveTo(w * 0.24f, h * 0.64f)
                lineTo(w * 0.18f, h * 0.64f)
                lineTo(w * 0.18f, h * 0.18f)
                lineTo(w * 0.64f, h * 0.18f)
                lineTo(w * 0.64f, h * 0.24f)
            }
            drawPath(topRight, color = color.copy(alpha = secondaryAlpha), style = stroke)
            drawPath(backSheet, color = color.copy(alpha = secondaryAlpha), style = stroke)
        }
    }
}
