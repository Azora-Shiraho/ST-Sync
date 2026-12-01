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

enum class ColorPreset(
    val key: String,
    val label: String,
    val previewLight: Color,
    val previewDark: Color,
) {
    Default("default", "默认方案", Color(0xFF007AFF), Color(0xFF0A84FF)),
    Indigo("indigo", "月白靛蓝", Color(0xFF3A5699), Color(0xFF7EA0E8)),
    Sage("sage", "青瓷苔绿", Color(0xFF236B58), Color(0xFF5AC8A8)),
    Terracotta("terracotta", "陶土琥珀", Color(0xFFB85035), Color(0xFFEC8B6F)),
    Graphite("graphite", "极简石墨", Color(0xFF22252A), Color(0xFFE4E6EB));

    companion object {
        fun fromKey(key: String): ColorPreset = entries.firstOrNull { it.key == key } ?: Default
    }
}

fun paletteForPreset(preset: ColorPreset, dark: Boolean): GlassPalette = when (preset) {
    ColorPreset.Default -> if (!dark) GlassPalette.Light.copy(
        backgroundTop = Color(0xFFF2F2F7),
        backgroundBottom = Color(0xFFF2F2F7),
        solidBackground = Color(0xFFF2F2F7),
        solidSurface = Color(0xFFFFFFFF),
        hairline = Color(0x243C3C43),
        textPrimary = Color(0xFF1C1C1E),
        textSecondary = Color(0xFF6E6E73),
        accent = Color(0xFF007AFF),
        onAccent = Color(0xFFFFFFFF),
        success = Color(0xFF248A3D),
        warning = Color(0xFFC96A00),
        danger = Color(0xFFFF3B30),
        disabledBg = Color(0xFFE9E9EE),
        disabledText = Color(0xFFAEAEB2),
        switchOnTrack = Color(0xFF34C759),
        switchOffTrack = Color(0xFFE5E5EA),
        switchThumb = Color(0xFFFFFFFF),
    ) else GlassPalette.Dark.copy(
        backgroundTop = Color(0xFF000000),
        backgroundBottom = Color(0xFF000000),
        solidBackground = Color(0xFF000000),
        solidSurface = Color(0xFF1C1C1E),
        hairline = Color(0x1FFFFFFF),
        textPrimary = Color(0xFFFFFFFF),
        textSecondary = Color(0xFF98989D),
        accent = Color(0xFF0A84FF),
        onAccent = Color(0xFFFFFFFF),
        success = Color(0xFF30D158),
        warning = Color(0xFFFF9F0A),
        danger = Color(0xFFFF453A),
        disabledBg = Color(0xFF242426),
        disabledText = Color(0xFF636366),
        switchOnTrack = Color(0xFF30D158),
        switchOffTrack = Color(0xFF39393D),
        switchThumb = Color(0xFFFFFFFF),
    )
    ColorPreset.Indigo -> if (!dark) GlassPalette.Light.copy(
        backgroundTop = Color(0xFFF6F3EC),
        backgroundBottom = Color(0xFFF6F3EC),
        solidBackground = Color(0xFFF6F3EC),
        accent = Color(0xFF3A5699),
        onAccent = Color(0xFFFFFFFF),
        success = Color(0xFF1A7F5A),
        warning = Color(0xFFB36B14),
        danger = Color(0xFFC93B3B),
        disabledBg = Color(0xFFEAE7E0),
        disabledText = Color(0xFFA3A8B4),
        switchOnTrack = Color(0xFF3A5699),
        switchOffTrack = Color(0xFFDDD9D0),
        switchThumb = Color(0xFFFFFFFF),
    ) else GlassPalette.Dark.copy(
        backgroundTop = Color(0xFF10131C),
        backgroundBottom = Color(0xFF10131C),
        solidBackground = Color(0xFF10131C),
        solidSurface = Color(0xFF191F2E),
        accent = Color(0xFF7EA0E8),
        onAccent = Color(0xFF0E1526),
        success = Color(0xFF4CD19E),
        warning = Color(0xFFEAB34C),
        danger = Color(0xFFF26D6D),
        disabledBg = Color(0xFF222838),
        disabledText = Color(0xFF5F6A80),
        switchOnTrack = Color(0xFF7EA0E8),
        switchOffTrack = Color(0xFF31394D),
        switchThumb = Color(0xFF0E1526),
    )
    ColorPreset.Sage -> if (!dark) GlassPalette.Light.copy(
        backgroundTop = Color(0xFFF3F6F4),
        backgroundBottom = Color(0xFFF3F6F4),
        solidBackground = Color(0xFFF3F6F4),
        accent = Color(0xFF236B58),
        onAccent = Color(0xFFFFFFFF),
        success = Color(0xFF1E7A55),
        warning = Color(0xFFB67818),
        danger = Color(0xFFC84337),
        disabledBg = Color(0xFFE5ECE9),
        disabledText = Color(0xFF9DB0A9),
        switchOnTrack = Color(0xFF236B58),
        switchOffTrack = Color(0xFFD7E2DD),
        switchThumb = Color(0xFFFFFFFF),
    ) else GlassPalette.Dark.copy(
        backgroundTop = Color(0xFF0E1513),
        backgroundBottom = Color(0xFF0E1513),
        solidBackground = Color(0xFF0E1513),
        solidSurface = Color(0xFF17221F),
        accent = Color(0xFF5AC8A8),
        onAccent = Color(0xFF091D17),
        success = Color(0xFF52D19C),
        warning = Color(0xFFE9B954),
        danger = Color(0xFFF2746B),
        disabledBg = Color(0xFF1F2C28),
        disabledText = Color(0xFF5B7069),
        switchOnTrack = Color(0xFF5AC8A8),
        switchOffTrack = Color(0xFF2D3E38),
        switchThumb = Color(0xFF091D17),
    )
    ColorPreset.Terracotta -> if (!dark) GlassPalette.Light.copy(
        backgroundTop = Color(0xFFF7F2EC),
        backgroundBottom = Color(0xFFF7F2EC),
        solidBackground = Color(0xFFF7F2EC),
        accent = Color(0xFFB85035),
        onAccent = Color(0xFFFFFFFF),
        success = Color(0xFF2D7A56),
        warning = Color(0xFFC07618),
        danger = Color(0xFFC42B3B),
        disabledBg = Color(0xFFEFE7DF),
        disabledText = Color(0xFFB5A59D),
        switchOnTrack = Color(0xFFB85035),
        switchOffTrack = Color(0xFFE2D6CC),
        switchThumb = Color(0xFFFFFFFF),
    ) else GlassPalette.Dark.copy(
        backgroundTop = Color(0xFF161110),
        backgroundBottom = Color(0xFF161110),
        solidBackground = Color(0xFF161110),
        solidSurface = Color(0xFF231B19),
        accent = Color(0xFFEC8B6F),
        onAccent = Color(0xFF281009),
        success = Color(0xFF58C991),
        warning = Color(0xFFF0B454),
        danger = Color(0xFFFF6E7A),
        disabledBg = Color(0xFF2E2421),
        disabledText = Color(0xFF75645E),
        switchOnTrack = Color(0xFFEC8B6F),
        switchOffTrack = Color(0xFF3F322E),
        switchThumb = Color(0xFF281009),
    )
    ColorPreset.Graphite -> if (!dark) GlassPalette.Light.copy(
        backgroundTop = Color(0xFFF4F4F6),
        backgroundBottom = Color(0xFFF4F4F6),
        solidBackground = Color(0xFFF4F4F6),
        accent = Color(0xFF22252A),
        onAccent = Color(0xFFFFFFFF),
        success = Color(0xFF198055),
        warning = Color(0xFFB66D0E),
        danger = Color(0xFFD1383D),
        disabledBg = Color(0xFFECEEF0),
        disabledText = Color(0xFFA8ADB6),
        switchOnTrack = Color(0xFF22252A),
        switchOffTrack = Color(0xFFD9DCE1),
        switchThumb = Color(0xFFFFFFFF),
    ) else GlassPalette.Dark.copy(
        backgroundTop = Color(0xFF111214),
        backgroundBottom = Color(0xFF111214),
        solidBackground = Color(0xFF111214),
        solidSurface = Color(0xFF1B1D21),
        accent = Color(0xFFE4E6EB),
        onAccent = Color(0xFF14161A),
        success = Color(0xFF47CE96),
        warning = Color(0xFFF0B44C),
        danger = Color(0xFFFF6D72),
        disabledBg = Color(0xFF24272C),
        disabledText = Color(0xFF626770),
        switchOnTrack = Color(0xFFE4E6EB),
        switchOffTrack = Color(0xFF353940),
        switchThumb = Color(0xFF14161A),
    )
}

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
    material: UiMaterial = UiMaterial.Classic,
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
    val palette = paletteForPreset(colorPreset, dark)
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
