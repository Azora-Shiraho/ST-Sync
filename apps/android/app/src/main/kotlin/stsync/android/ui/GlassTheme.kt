package stsync.android.ui

import android.animation.ValueAnimator
import android.database.ContentObserver
import android.os.Handler
import android.os.Looper
import android.os.Build
import android.provider.Settings
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.setValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.unit.sp

// Light and dark palettes for the translucent material system. Text colours are
// fully opaque so content stays readable on a sampled background.
@Immutable
data class GlassPalette(
    val dark: Boolean,
    val backgroundTop: Color,
    val backgroundBottom: Color,
    val auroraA: Color,
    val auroraB: Color,
    val auroraC: Color,
    val structureTint: Color,
    val contentTint: Color,
    val floatingTint: Color,
    val borderTop: Color,
    val borderBottom: Color,
    val shadow: Color,
    val textPrimary: Color,
    val textSecondary: Color,
    val accent: Color,
    val onAccent: Color,
    val success: Color,
    val warning: Color,
    val danger: Color,
    val pillBackground: Color,
    val hairline: Color,
    val solidSurface: Color,
    val solidBackground: Color,
) {
    companion object {
        val Light = GlassPalette(
            dark = false,
            backgroundTop = Color(0xFFEDF2FF),
            backgroundBottom = Color(0xFFFFF2F6),
            auroraA = Color(0xB3C3D9FF),
            auroraB = Color(0xA6FFD3E4),
            auroraC = Color(0x99C5F2E6),
            structureTint = Color(0xA6FFFFFF),
            contentTint = Color(0xB3FFFFFF),
            floatingTint = Color(0xE8FFFFFF),
            borderTop = Color(0xF2FFFFFF),
            borderBottom = Color(0x33FFFFFF),
            shadow = Color(0x331B3355),
            textPrimary = Color(0xFF141B26),
            textSecondary = Color(0xFF5A6472),
            accent = Color(0xFF2E6BF0),
            onAccent = Color(0xFFFFFFFF),
            success = Color(0xFF1B7F5A),
            warning = Color(0xFF9A6200),
            danger = Color(0xFFB3261E),
            pillBackground = Color(0xE6FFFFFF),
            hairline = Color(0x1A1B3355),
            solidSurface = Color(0xFFFFFFFF),
            solidBackground = Color(0xFFF1F3F8),
        )

        val Dark = GlassPalette(
            dark = true,
            backgroundTop = Color(0xFF0A1020),
            backgroundBottom = Color(0xFF161227),
            auroraA = Color(0xB32B4E96),
            auroraB = Color(0x996A2C68),
            auroraC = Color(0x991C5B57),
            structureTint = Color(0x99141B2E),
            contentTint = Color(0xA61A2136),
            floatingTint = Color(0xE01E263C),
            borderTop = Color(0x59FFFFFF),
            borderBottom = Color(0x14FFFFFF),
            shadow = Color(0x88000000),
            textPrimary = Color(0xFFF3F5F9),
            textSecondary = Color(0xFFAFB6C4),
            accent = Color(0xFF8AAEFF),
            onAccent = Color(0xFF08101F),
            success = Color(0xFF63D6A8),
            warning = Color(0xFFF3B65C),
            danger = Color(0xFFFF8A80),
            pillBackground = Color(0xE61A2136),
            hairline = Color(0x26FFFFFF),
            solidSurface = Color(0xFF1C1C1E),
            solidBackground = Color(0xFF0E0F12),
        )
    }
}

enum class GlassTier(val corner: Int, val blur: Int, val elevation: Int) {
    Structure(corner = 24, blur = 26, elevation = 6),
    Content(corner = 26, blur = 22, elevation = 10),
    Floating(corner = 28, blur = 30, elevation = 18),
}

enum class UiMaterial { Glass, Classic }

val LocalUiMaterial = staticCompositionLocalOf { UiMaterial.Glass }
val LocalGlassPalette = staticCompositionLocalOf { GlassPalette.Light }
val LocalReducedMotion = staticCompositionLocalOf { false }
val LocalBlurSupported = staticCompositionLocalOf { false }
val LocalAuroraSize = staticCompositionLocalOf { Size.Zero }

private val StsyncTypography = Typography(
    displaySmall = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.SemiBold,
        fontSize = 36.sp,
        lineHeight = 42.sp,
        letterSpacing = (-0.6).sp,
    ),
    headlineMedium = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.SemiBold,
        fontSize = 28.sp,
        lineHeight = 34.sp,
        letterSpacing = (-0.4).sp,
    ),
    headlineSmall = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.SemiBold,
        fontSize = 24.sp,
        lineHeight = 30.sp,
        letterSpacing = (-0.3).sp,
    ),
    titleLarge = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.SemiBold,
        fontSize = 20.sp,
        lineHeight = 26.sp,
        letterSpacing = (-0.2).sp,
    ),
    titleMedium = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 17.sp,
        lineHeight = 23.sp,
        letterSpacing = (-0.1).sp,
    ),
    titleSmall = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 15.sp,
        lineHeight = 20.sp,
        letterSpacing = 0.sp,
    ),
    bodyLarge = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Normal,
        fontSize = 16.sp,
        lineHeight = 24.sp,
        letterSpacing = 0.sp,
    ),
    bodyMedium = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Normal,
        fontSize = 15.sp,
        lineHeight = 22.sp,
        letterSpacing = 0.05.sp,
    ),
    bodySmall = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Normal,
        fontSize = 13.sp,
        lineHeight = 19.sp,
        letterSpacing = 0.2.sp,
    ),
    labelLarge = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 15.sp,
        lineHeight = 20.sp,
        letterSpacing = 0.2.sp,
    ),
    labelMedium = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 13.sp,
        lineHeight = 18.sp,
        letterSpacing = 0.3.sp,
    ),
    labelSmall = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 11.sp,
        lineHeight = 16.sp,
        letterSpacing = 0.4.sp,
    ),
)

@Composable
fun GlassTheme(material: UiMaterial = UiMaterial.Glass, content: @Composable () -> Unit) {
    val context = LocalContext.current
    val dark = androidx.compose.foundation.isSystemInDarkTheme()
    val palette = if (dark) GlassPalette.Dark else GlassPalette.Light
    fun readReducedMotion(): Boolean = runCatching {
        !ValueAnimator.areAnimatorsEnabled() ||
            Settings.Global.getFloat(context.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f) == 0f ||
            Settings.Global.getFloat(context.contentResolver, Settings.Global.TRANSITION_ANIMATION_SCALE, 1f) == 0f
    }.getOrDefault(true)
    var reducedMotion by remember(context) { mutableStateOf(readReducedMotion()) }
    DisposableEffect(context) {
        val observer = object : ContentObserver(Handler(Looper.getMainLooper())) {
            override fun onChange(selfChange: Boolean) { reducedMotion = readReducedMotion() }
        }
        val resolver = context.contentResolver
        resolver.registerContentObserver(Settings.Global.getUriFor(Settings.Global.ANIMATOR_DURATION_SCALE), false, observer)
        resolver.registerContentObserver(Settings.Global.getUriFor(Settings.Global.TRANSITION_ANIMATION_SCALE), false, observer)
        reducedMotion = readReducedMotion()
        onDispose { resolver.unregisterContentObserver(observer) }
    }
    val blurSupported = Build.VERSION.SDK_INT >= 31
    val colors = if (dark) {
        darkColorScheme(
            primary = palette.accent,
            onPrimary = palette.onAccent,
            background = palette.backgroundTop,
            onBackground = palette.textPrimary,
            surface = palette.floatingTint,
            onSurface = palette.textPrimary,
            surfaceVariant = palette.contentTint,
            onSurfaceVariant = palette.textSecondary,
            error = palette.danger,
            outline = palette.hairline,
        )
    } else {
        lightColorScheme(
            primary = palette.accent,
            onPrimary = palette.onAccent,
            background = palette.backgroundTop,
            onBackground = palette.textPrimary,
            surface = palette.floatingTint,
            onSurface = palette.textPrimary,
            surfaceVariant = palette.contentTint,
            onSurfaceVariant = palette.textSecondary,
            error = palette.danger,
            outline = palette.hairline,
        )
    }
    CompositionLocalProvider(
        LocalGlassPalette provides palette,
        LocalUiMaterial provides material,
        LocalReducedMotion provides reducedMotion,
        // Classic material never blurs, even on API 31+.
        LocalBlurSupported provides (blurSupported && material == UiMaterial.Glass),
    ) {
        MaterialTheme(colorScheme = colors, typography = StsyncTypography, content = content)
    }
}
