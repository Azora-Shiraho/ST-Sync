package stsync.android.ui

import android.animation.ValueAnimator
import android.database.ContentObserver
import android.os.Handler
import android.os.Looper
import android.os.Build
import android.provider.Settings
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.tween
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
    val disabledBg: Color = Color(0xFFE9E9EE),
    val disabledText: Color = Color(0xFFAEAEB2),
    val switchOnTrack: Color = Color(0xFF34C759),
    val switchOffTrack: Color = Color(0xFFE5E5EA),
    val switchThumb: Color = Color(0xFFFFFFFF),
) {
    companion object {
        val Light = GlassPalette(
            dark = false,
            backgroundTop = Color(0xFFF6F3EC),
            backgroundBottom = Color(0xFFFAF8F4),
            auroraA = Color(0x4DD6E2FA),
            auroraB = Color(0x4DF0E5D5),
            auroraC = Color(0x40D7EAE2),
            structureTint = Color(0xD9FFFFFF),
            contentTint = Color(0xEBFFFFFF),
            floatingTint = Color(0xF5FFFFFF),
            borderTop = Color(0xF2FFFFFF),
            borderBottom = Color(0x1C1C2438),
            shadow = Color(0x1F181E2C),
            textPrimary = Color(0xFF181E2C),
            textSecondary = Color(0xFF596275),
            accent = Color(0xFF2B5CE6),
            onAccent = Color(0xFFFFFFFF),
            success = Color(0xFF12805C),
            warning = Color(0xFFB86B00),
            danger = Color(0xFFD13438),
            pillBackground = Color(0xF0FFFFFF),
            hairline = Color(0x1C1C2438),
            solidSurface = Color(0xFFFFFFFF),
            solidBackground = Color(0xFFF6F3EC),
        )

        val Dark = GlassPalette(
            dark = true,
            backgroundTop = Color(0xFF0F131C),
            backgroundBottom = Color(0xFF141925),
            auroraA = Color(0x4D2B5CE6),
            auroraB = Color(0x3D353C58),
            auroraC = Color(0x3D18443E),
            structureTint = Color(0xBF161C29),
            contentTint = Color(0xCC1B2231),
            floatingTint = Color(0xF021293B),
            borderTop = Color(0x38FFFFFF),
            borderBottom = Color(0x12FFFFFF),
            shadow = Color(0x88000000),
            textPrimary = Color(0xFFF1F4FA),
            textSecondary = Color(0xFFA2ADC2),
            accent = Color(0xFF6B9BFF),
            onAccent = Color(0xFF0A1224),
            success = Color(0xFF3DD69E),
            warning = Color(0xFFF5B841),
            danger = Color(0xFFFF6B6B),
            pillBackground = Color(0xF01B2231),
            hairline = Color(0x1CFFFFFF),
            solidSurface = Color(0xFF1B2231),
            solidBackground = Color(0xFF0F131C),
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

// ColorPreset and paletteForPreset() are generated from design/themes/presets.json
// into GeneratedColorPresets.kt in this package.

enum class ThemeMode(val key: String, val label: String) {
    System("system", "跟随系统"),
    Light("light", "浅色"),
    Dark("dark", "深色");

    companion object {
        fun fromKey(key: String): ThemeMode = entries.firstOrNull { it.key == key } ?: System
    }
}

@Composable
fun GlassTheme(
    material: UiMaterial = UiMaterial.Glass,
    colorPreset: ColorPreset = ColorPreset.Default,
    themeMode: ThemeMode = ThemeMode.System,
    content: @Composable () -> Unit,
) {
    val context = LocalContext.current
    val systemDark = androidx.compose.foundation.isSystemInDarkTheme()
    val dark = when (themeMode) {
        ThemeMode.System -> systemDark
        ThemeMode.Light -> false
        ThemeMode.Dark -> true
    }
    val view = androidx.compose.ui.platform.LocalView.current
    if (!view.isInEditMode) {
        androidx.compose.runtime.SideEffect {
            val window = (context as? android.app.Activity)?.window
            if (window != null) {
                val controller = androidx.core.view.WindowCompat.getInsetsController(window, view)
                controller.isAppearanceLightStatusBars = !dark
                controller.isAppearanceLightNavigationBars = !dark
            }
        }
    }
    val targetPalette = paletteForPreset(colorPreset, dark)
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

    val colorAnimSpec = tween<Color>(
        durationMillis = if (reducedMotion) 0 else 260,
        easing = FastOutSlowInEasing,
    )
    val animSolidBg by animateColorAsState(targetPalette.solidBackground, colorAnimSpec, label = "themeSolidBg")
    val animSolidSurface by animateColorAsState(targetPalette.solidSurface, colorAnimSpec, label = "themeSolidSurface")
    val animContentTint by animateColorAsState(targetPalette.contentTint, colorAnimSpec, label = "themeContentTint")
    val animFloatingTint by animateColorAsState(targetPalette.floatingTint, colorAnimSpec, label = "themeFloatingTint")
    val animTextPrimary by animateColorAsState(targetPalette.textPrimary, colorAnimSpec, label = "themeTextPrimary")
    val animTextSecondary by animateColorAsState(targetPalette.textSecondary, colorAnimSpec, label = "themeTextSecondary")
    val animAccent by animateColorAsState(targetPalette.accent, colorAnimSpec, label = "themeAccent")
    val animOnAccent by animateColorAsState(targetPalette.onAccent, colorAnimSpec, label = "themeOnAccent")
    val animHairline by animateColorAsState(targetPalette.hairline, colorAnimSpec, label = "themeHairline")
    val animSwitchOn by animateColorAsState(targetPalette.switchOnTrack, colorAnimSpec, label = "themeSwitchOn")
    val animSwitchOff by animateColorAsState(targetPalette.switchOffTrack, colorAnimSpec, label = "themeSwitchOff")

    val palette = targetPalette.copy(
        solidBackground = animSolidBg,
        solidSurface = animSolidSurface,
        contentTint = animContentTint,
        floatingTint = animFloatingTint,
        textPrimary = animTextPrimary,
        textSecondary = animTextSecondary,
        accent = animAccent,
        onAccent = animOnAccent,
        hairline = animHairline,
        switchOnTrack = animSwitchOn,
        switchOffTrack = animSwitchOff,
    )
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
