package stsync.android.ui

import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.tween
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.graphicsLayer

/** Keep exactly one active page: no stale back handlers, click targets or semantics
 * from an outgoing page. A new navigation cancels the old animation immediately.
 */
@Composable
fun NavigationMotion(location: NavigationLocation, content: @Composable () -> Unit) {
    val reducedMotion = LocalReducedMotion.current
    var previous by remember { mutableStateOf(location) }
    val spec = remember(location, reducedMotion) { navigationMotion(previous, location, reducedMotion) }
    SideEffect { previous = location }
    val progress = remember(location, reducedMotion) { Animatable(if (spec.durationMillis == 0) 1f else 0f) }
    LaunchedEffect(progress) {
        if (spec.durationMillis > 0) progress.animateTo(1f, tween(spec.durationMillis, easing = FastOutSlowInEasing))
    }
    Box(Modifier.fillMaxSize().graphicsLayer {
        // A short, bounded entrance retains readable content even on rapid navigation.
        translationX = spec.direction * 24f * density * (1f - progress.value)
        alpha = 0.85f + 0.15f * progress.value
    }) { content() }
}
