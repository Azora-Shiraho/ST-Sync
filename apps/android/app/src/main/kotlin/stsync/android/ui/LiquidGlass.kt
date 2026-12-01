package stsync.android.ui

import android.graphics.RenderEffect as AndroidRenderEffect
import android.graphics.RuntimeShader
import android.graphics.Shader
import android.os.Build
import android.util.Log
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.asComposeRenderEffect
import androidx.compose.ui.graphics.drawscope.translate
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.layer.GraphicsLayer
import androidx.compose.ui.graphics.layer.drawLayer
import androidx.compose.ui.graphics.rememberGraphicsLayer
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.layout.positionInRoot
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp

// Native AGSL Liquid Glass lens refraction shader (Android 13+ / API 33+),
// inspired by Kyant0/AndroidLiquidGlass (RoundedRectRefraction + Dispersion + Rim Highlight).
private const val LIQUID_GLASS_AGSL = """
uniform shader content;
uniform float2 resolution;
uniform float cornerRadius;
uniform float refractionHeight;
uniform float refractionAmount;
uniform float chromaticAberration;
uniform float magnification;
uniform float darkMode;

float sdRoundedBox(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + float2(r, r);
    return min(max(q.x, q.y), 0.0) + length(max(q, float2(0.0, 0.0))) - r;
}

float2 sdfNormal(float2 p, float2 b, float r) {
    float eps = 1.5;
    float dx = sdRoundedBox(p + float2(eps, 0.0), b, r) - sdRoundedBox(p - float2(eps, 0.0), b, r);
    float dy = sdRoundedBox(p + float2(0.0, eps), b, r) - sdRoundedBox(p - float2(0.0, eps), b, r);
    float2 n = float2(dx, dy);
    float len = length(n);
    return len > 0.0001 ? n / len : float2(0.0, 0.0);
}

half4 main(float2 fragCoord) {
    float2 halfSize = max(resolution * 0.5, float2(1.0, 1.0));
    float2 p = fragCoord - halfSize;
    float r = clamp(cornerRadius, 1.0, min(halfSize.x, halfSize.y));
    float d = sdRoundedBox(p, halfSize, r);

    // Distance inward from outer edge (0 at edge, positive inside)
    float edgeDist = max(-d, 0.0);
    float band = max(refractionHeight, 1.0);
    float x = clamp(1.0 - edgeDist / band, 0.0, 1.0);
    // True circular-arc convex lens slope near the rim (strong optical bend)
    float lensCurve = x * x * (2.0 - x);
    float2 normal = sdfNormal(p, halfSize, r);

    // Optical refraction pulls outside pixels inward around the curved glass rim
    float2 refractOffset = -normal * (refractionAmount * lensCurve);
    // Central magnification for authentic thick-glass droplet lens feel
    float2 centerOffset = -p * magnification;
    float2 baseCoord = fragCoord + refractOffset + centerOffset;
    float2 chromaOffset = normal * (chromaticAberration * lensCurve);

    float2 maxCoord = max(resolution - float2(1.0, 1.0), float2(1.0, 1.0));
    float2 uvR = clamp(baseCoord + chromaOffset, float2(0.0, 0.0), maxCoord);
    float2 uvG = clamp(baseCoord, float2(0.0, 0.0), maxCoord);
    float2 uvB = clamp(baseCoord - chromaOffset, float2(0.0, 0.0), maxCoord);

    half4 sampleR = content.eval(uvR);
    half4 sampleG = content.eval(uvG);
    half4 sampleB = content.eval(uvB);
    half4 color = half4(sampleR.r, sampleG.g, sampleB.b, sampleG.a);

    // Vibrancy boost (saturate refracted light like iOS 26 Liquid Glass)
    half luma = dot(color.rgb, half3(0.299, 0.587, 0.114));
    color.rgb = mix(half3(luma, luma, luma), color.rgb, half(1.28));

    // Crisp Fresnel specular rim highlight (top-left primary + bottom-right bounce)
    float rim = smoothstep(4.5, 0.0, edgeDist);
    float lightDir = dot(normal, normalize(float2(-0.55, -0.83)));
    float topSpec = max(lightDir, 0.0) * rim;
    float bottomSpec = max(-lightDir, 0.0) * rim * 0.55;
    float innerGlow = smoothstep(band * 0.6, 0.0, edgeDist) * (darkMode > 0.5 ? 0.08 : 0.14);
    float specStrength = darkMode > 0.5 ? 0.45 : 0.78;
    float addLight = (topSpec + bottomSpec) * specStrength + innerGlow;
    color.rgb += half3(addLight, addLight, addLight);

    return color;
}
"""

class LiquidBackdropState(val graphicsLayer: GraphicsLayer) {
    var originInRoot by mutableStateOf(Offset.Zero)
}

val LocalLiquidBackdrop = staticCompositionLocalOf<LiquidBackdropState?> { null }

@Composable
fun rememberLiquidBackdropState(): LiquidBackdropState {
    val layer = rememberGraphicsLayer()
    return remember(layer) { LiquidBackdropState(layer) }
}

fun Modifier.liquidBackdropSource(state: LiquidBackdropState?): Modifier {
    if (state == null) return this
    return this
        .onGloballyPositioned { coords ->
            state.originInRoot = coords.positionInRoot()
        }
        .drawWithContent {
            state.graphicsLayer.record {
                this@drawWithContent.drawContent()
            }
            drawLayer(state.graphicsLayer)
        }
}

@Composable
fun LiquidGlassContainer(
    shape: Shape,
    cornerRadius: Dp,
    modifier: Modifier = Modifier,
    blurRadius: Dp = 3.5.dp,
    refractionHeight: Dp = 20.dp,
    refractionAmount: Dp = 30.dp,
    magnification: Float = 0.04f,
    tintColor: Color? = null,
    elevation: Dp = 14.dp,
    backdropOverride: LiquidBackdropState? = null,
    content: @Composable BoxScope.() -> Unit,
) {
    val palette = LocalGlassPalette.current
    val backdrop = backdropOverride ?: LocalLiquidBackdrop.current
    val density = LocalDensity.current
    var rootOffset by remember { mutableStateOf(Offset.Zero) }
    var boxSize by remember { mutableStateOf(IntSize.Zero) }

    // Crystal-clear low-opacity glass tint so underlying colors & refraction stay vivid
    val resolvedTint = tintColor ?: if (palette.dark) {
        palette.solidSurface.copy(alpha = 0.28f)
    } else {
        Color.White.copy(alpha = 0.18f)
    }

    val blurPx = with(density) { blurRadius.toPx() }
    val cornerPx = with(density) { cornerRadius.toPx() }
    val refractHeightPx = with(density) { refractionHeight.toPx() }
    val refractAmountPx = with(density) { refractionAmount.toPx() }
    val chromaPx = with(density) { 3.2.dp.toPx() }

    val shader = remember {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            runCatching { RuntimeShader(LIQUID_GLASS_AGSL) }
                .onFailure { Log.e("LiquidGlass", "AGSL shader compile failed", it) }
                .getOrNull()
        } else null
    }

    val composeEffect = remember(
        shader,
        boxSize,
        blurPx,
        cornerPx,
        refractHeightPx,
        refractAmountPx,
        chromaPx,
        magnification,
        palette.dark,
    ) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            shader != null &&
            boxSize.width > 0 &&
            boxSize.height > 0
        ) {
            runCatching {
                shader.setFloatUniform("resolution", boxSize.width.toFloat(), boxSize.height.toFloat())
                shader.setFloatUniform("cornerRadius", cornerPx)
                shader.setFloatUniform("refractionHeight", refractHeightPx)
                shader.setFloatUniform("refractionAmount", refractAmountPx)
                shader.setFloatUniform("chromaticAberration", chromaPx)
                shader.setFloatUniform("magnification", magnification)
                shader.setFloatUniform("darkMode", if (palette.dark) 1f else 0f)
                val lensEffect = AndroidRenderEffect.createRuntimeShaderEffect(shader, "content")
                if (blurPx > 0.5f) {
                    val blurEffect = AndroidRenderEffect.createBlurEffect(
                        blurPx,
                        blurPx,
                        Shader.TileMode.CLAMP,
                    )
                    AndroidRenderEffect.createChainEffect(lensEffect, blurEffect).asComposeRenderEffect()
                } else {
                    lensEffect.asComposeRenderEffect()
                }
            }.onFailure { Log.e("LiquidGlass", "RenderEffect creation failed", it) }.getOrNull()
        } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S && boxSize.width > 0 && boxSize.height > 0) {
            runCatching {
                AndroidRenderEffect.createBlurEffect(
                    blurPx.coerceAtLeast(1f),
                    blurPx.coerceAtLeast(1f),
                    Shader.TileMode.CLAMP,
                ).asComposeRenderEffect()
            }.getOrNull()
        } else {
            null
        }
    }

    Box(
        modifier = modifier
            .onGloballyPositioned { coords ->
                rootOffset = coords.positionInRoot()
            }
            .onSizeChanged { boxSize = it }
            .shadow(
                elevation = elevation,
                shape = shape,
                clip = false,
                ambientColor = palette.shadow,
                spotColor = palette.shadow,
            )
            .clip(shape),
    ) {
        if (backdrop != null) {
            Box(
                modifier = Modifier
                    .matchParentSize()
                    .graphicsLayer {
                        if (composeEffect != null) {
                            renderEffect = composeEffect
                        }
                        clip = true
                        this.shape = shape
                    }
                    .drawWithContent {
                        val relX = rootOffset.x - backdrop.originInRoot.x
                        val relY = rootOffset.y - backdrop.originInRoot.y
                        translate(-relX, -relY) {
                            drawLayer(backdrop.graphicsLayer)
                        }
                    },
            )
        }
        Box(
            modifier = Modifier
                .matchParentSize()
                .background(resolvedTint),
        )
        Box(
            modifier = Modifier
                .matchParentSize()
                .border(
                    width = 1.dp,
                    brush = Brush.verticalGradient(
                        listOf(
                            Color.White.copy(alpha = if (palette.dark) 0.42f else 0.90f),
                            Color.White.copy(alpha = if (palette.dark) 0.12f else 0.30f),
                        ),
                    ),
                    shape = shape,
                ),
        )
        content()
    }
}
