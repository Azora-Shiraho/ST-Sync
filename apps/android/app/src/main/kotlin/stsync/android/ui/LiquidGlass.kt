package stsync.android.ui

import android.graphics.RenderEffect as AndroidRenderEffect
import android.graphics.RuntimeShader
import android.graphics.Shader
import android.os.Build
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

// Native AGSL Liquid Glass lens refraction shader (Android 13+ / API 33+).
// Computes a rounded-rectangle signed distance field, bends edge pixels along
// the surface normal with subtle chromatic dispersion, and adds a crisp Fresnel
// specular rim highlight.
private const val LIQUID_GLASS_AGSL = """
uniform shader content;
uniform float2 resolution;
uniform float cornerRadius;
uniform float refractionHeight;
uniform float refractionAmount;
uniform float chromaticAberration;
uniform float darkMode;

float sdRoundedBox(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + float2(r);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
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
    float2 halfSize = max(resolution * 0.5, float2(1.0));
    float2 p = fragCoord - halfSize;
    float r = clamp(cornerRadius, 1.0, min(halfSize.x, halfSize.y));
    float d = sdRoundedBox(p, halfSize, r);

    // Distance inward from the outer edge (0 at edge, positive inside)
    float edgeDist = max(-d, 0.0);
    float band = max(refractionHeight, 1.0);
    float edgeFactor = clamp(1.0 - edgeDist / band, 0.0, 1.0);
    // Smooth convex lens profile near the rim
    float lensCurve = edgeFactor * edgeFactor * (3.0 - 2.0 * edgeFactor);
    float2 normal = sdfNormal(p, halfSize, r);

    float2 refractOffset = -normal * (refractionAmount * lensCurve);
    float2 chromaOffset = normal * (chromaticAberration * lensCurve);

    float2 uvR = clamp(fragCoord + refractOffset + chromaOffset, float2(0.0), resolution - float2(1.0));
    float2 uvG = clamp(fragCoord + refractOffset, float2(0.0), resolution - float2(1.0));
    float2 uvB = clamp(fragCoord + refractOffset - chromaOffset, float2(0.0), resolution - float2(1.0));

    half rCol = content.eval(uvR).r;
    half gCol = content.eval(uvG).g;
    half bCol = content.eval(uvB).b;
    half aCol = content.eval(uvG).a;
    half4 color = half4(rCol, gCol, bCol, aCol);

    // Subtle vibrancy boost
    half luma = dot(color.rgb, half3(0.299, 0.587, 0.114));
    color.rgb = mix(half3(luma), color.rgb, half(1.18));

    // Directional Fresnel specular highlight along top-left & bottom-right rims
    float rim = smoothstep(3.5, 0.0, edgeDist);
    float lightDir = dot(normal, normalize(float2(-0.55, -0.83)));
    float topSpec = max(lightDir, 0.0) * rim;
    float bottomSpec = max(-lightDir, 0.0) * rim * 0.45;
    float specStrength = darkMode > 0.5 ? 0.34 : 0.62;
    color.rgb += half3((topSpec + bottomSpec) * specStrength);

    return color;
}
"""

class LiquidBackdropState(val graphicsLayer: GraphicsLayer)

val LocalLiquidBackdrop = staticCompositionLocalOf<LiquidBackdropState?> { null }

@Composable
fun rememberLiquidBackdropState(): LiquidBackdropState {
    val layer = rememberGraphicsLayer()
    return remember(layer) { LiquidBackdropState(layer) }
}

fun Modifier.liquidBackdropSource(state: LiquidBackdropState?): Modifier {
    if (state == null) return this
    return this.drawWithContent {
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
    blurRadius: Dp = 18.dp,
    refractionHeight: Dp = 18.dp,
    refractionAmount: Dp = 14.dp,
    tintColor: Color? = null,
    elevation: Dp = 12.dp,
    content: @Composable BoxScope.() -> Unit,
) {
    val palette = LocalGlassPalette.current
    val backdrop = LocalLiquidBackdrop.current
    val density = LocalDensity.current
    var rootOffset by remember { mutableStateOf(Offset.Zero) }
    var boxSize by remember { mutableStateOf(IntSize.Zero) }

    val resolvedTint = tintColor ?: if (palette.dark) {
        palette.solidSurface.copy(alpha = 0.52f)
    } else {
        Color.White.copy(alpha = 0.54f)
    }

    val blurPx = with(density) { blurRadius.toPx() }
    val cornerPx = with(density) { cornerRadius.toPx() }
    val refractHeightPx = with(density) { refractionHeight.toPx() }
    val refractAmountPx = with(density) { refractionAmount.toPx() }
    val chromaPx = with(density) { 1.8.dp.toPx() }

    val shader = remember {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            runCatching { RuntimeShader(LIQUID_GLASS_AGSL) }.getOrNull()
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
                shader.setFloatUniform("darkMode", if (palette.dark) 1f else 0f)
                val blurEffect = AndroidRenderEffect.createBlurEffect(
                    blurPx,
                    blurPx,
                    Shader.TileMode.CLAMP,
                )
                val lensEffect = AndroidRenderEffect.createRuntimeShaderEffect(shader, "content")
                AndroidRenderEffect.createChainEffect(lensEffect, blurEffect).asComposeRenderEffect()
            }.getOrNull()
        } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S && boxSize.width > 0 && boxSize.height > 0) {
            runCatching {
                AndroidRenderEffect.createBlurEffect(
                    blurPx,
                    blurPx,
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
                        translate(-rootOffset.x, -rootOffset.y) {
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
                            Color.White.copy(alpha = if (palette.dark) 0.28f else 0.78f),
                            Color.White.copy(alpha = if (palette.dark) 0.08f else 0.22f),
                        ),
                    ),
                    shape = shape,
                ),
        )
        content()
    }
}
