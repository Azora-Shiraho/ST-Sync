package stsync.android.ui

import android.content.Context
import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CheckboxDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import org.json.JSONObject

/**
 * Modular Apple "What's New"-style onboarding sheet loaded from `assets/setup_guides.json`.
 * - Edit `assets/setup_guides.json` to update copy or feature items without touching Kotlin.
 * - Add rich media (images, Lottie animations, demo clips) inside [SetupGuideSheet]'s
 *   scrollable content area without changing any caller or breaking the pinned footer layout.
 */
data class SetupGuideItem(
    val icon: String,
    val title: String,
    val detail: String,
)

data class SetupGuideSpec(
    val key: String,
    val title: String,
    val subtitle: String,
    val items: List<SetupGuideItem>,
    val replaceNote: String,
)

object SetupGuideStore {
    @Volatile
    private var cached: Map<String, SetupGuideSpec>? = null
    private const val PREFS_NAME = "stsync.setup_guides"

    fun load(context: Context): Map<String, SetupGuideSpec> {
        cached?.let { return it }
        val parsed = runCatching {
            val raw = context.assets.open("setup_guides.json").bufferedReader(Charsets.UTF_8).use { it.readText() }
            val root = JSONObject(raw).optJSONObject("guides") ?: JSONObject()
            buildMap {
                val keys = root.keys()
                while (keys.hasNext()) {
                    val key = keys.next()
                    val obj = root.optJSONObject(key) ?: continue
                    val itemsArr = obj.optJSONArray("items")
                    val items = buildList {
                        if (itemsArr != null) {
                            for (i in 0 until itemsArr.length()) {
                                val itemObj = itemsArr.optJSONObject(i) ?: continue
                                val title = itemObj.optString("title").trim()
                                val detail = itemObj.optString("detail").trim()
                                if (title.isNotEmpty()) {
                                    add(
                                        SetupGuideItem(
                                            icon = itemObj.optString("icon"),
                                            title = title,
                                            detail = detail,
                                        ),
                                    )
                                }
                            }
                        }
                    }
                    put(
                        key,
                        SetupGuideSpec(
                            key = key,
                            title = obj.optString("title"),
                            subtitle = obj.optString("subtitle"),
                            items = items,
                            replaceNote = obj.optString("replaceNote"),
                        ),
                    )
                }
            }
        }.getOrDefault(emptyMap())
        cached = parsed
        return parsed
    }

    fun isDismissed(context: Context, key: String): Boolean =
        context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
            .getBoolean("hide_$key", false)

    fun setDismissed(context: Context, key: String, dismissed: Boolean) {
        context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
            .edit()
            .putBoolean("hide_$key", dismissed)
            .apply()
    }
}

private fun resolveGuideIcon(name: String): SharedIconId = when (name) {
    "download" -> SharedIconId.Download
    "refresh" -> SharedIconId.Refresh
    "folder" -> SharedIconId.Folder
    "copy" -> SharedIconId.Copy
    "package" -> SharedIconId.Package
    "link" -> SharedIconId.Link
    "sync" -> SharedIconId.Sync
    "check" -> SharedIconId.Check
    else -> SharedIconId.Info
}

class SetupGuideHostState {
    var activeGuideKey by mutableStateOf<String?>(null)
        private set
    var replacingInstance by mutableStateOf(false)
        private set
    private var pendingOnContinue: (() -> Unit)? = null

    fun show(guideKey: String, replacing: Boolean, onContinue: (() -> Unit)? = null) {
        replacingInstance = replacing
        pendingOnContinue = onContinue
        activeGuideKey = guideKey
    }

    fun dismiss() {
        val cb = pendingOnContinue
        pendingOnContinue = null
        activeGuideKey = null
        cb?.invoke()
    }
}

val LocalSetupGuideHost = staticCompositionLocalOf<SetupGuideHostState?> { null }

/**
 * Full-screen root overlay rendered directly inside the Activity's edge-to-edge root Box
 * so status-bar and navigation-bar insets are always 100% accurate across all OEMs.
 */
@Composable
fun SetupGuideOverlay(hostState: SetupGuideHostState) {
    val guideKey = hostState.activeGuideKey ?: return
    SetupGuideSheet(
        guideKey = guideKey,
        replacingInstance = hostState.replacingInstance,
        onDismiss = { hostState.dismiss() },
    )
}

/**
 * Full-height Apple "What's New"-style bottom sheet that slides up over the entire Activity.
 * No back button: can only be dismissed via the pinned bottom "继续" button.
 * Scrollable body + sticky footer ensures future illustrations, animations, or long
 * tutorials never overflow or break the layout.
 */
@Composable
fun SetupGuideSheet(
    guideKey: String,
    replacingInstance: Boolean,
    onDismiss: () -> Unit,
) {
    val context = LocalContext.current
    val palette = LocalGlassPalette.current
    val reducedMotion = LocalReducedMotion.current
    val scope = rememberCoroutineScope()
    val guide = remember(guideKey) { SetupGuideStore.load(context.applicationContext)[guideKey] }
    if (guide == null) {
        LaunchedEffect(guideKey) { onDismiss() }
        return
    }

    var visible by remember(guideKey) { mutableStateOf(false) }
    var closing by remember(guideKey) { mutableStateOf(false) }
    var dontShowAgain by remember(guideKey) { mutableStateOf(false) }

    LaunchedEffect(guideKey) {
        visible = true
    }

    // Dismissible strictly via the Continue button.
    BackHandler(enabled = true) { }

    fun closeWithContinue() {
        if (closing) return
        closing = true
        if (dontShowAgain) {
            SetupGuideStore.setDismissed(context.applicationContext, guideKey, true)
        }
        if (reducedMotion) {
            onDismiss()
        } else {
            visible = false
            scope.launch {
                delay(240)
                onDismiss()
            }
        }
    }

    Box(modifier = Modifier.fillMaxSize()) {
        AnimatedVisibility(
            visible = visible,
            enter = fadeIn(animationSpec = tween(if (reducedMotion) 0 else 220)),
            exit = fadeOut(animationSpec = tween(if (reducedMotion) 0 else 200)),
        ) {
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .background(Color.Black.copy(alpha = 0.36f))
                    .clickable(
                        interactionSource = remember { MutableInteractionSource() },
                        indication = null,
                        onClick = {},
                    ),
            )
        }

        AnimatedVisibility(
            visible = visible,
            modifier = Modifier.align(Alignment.BottomCenter),
            enter = slideInVertically(
                initialOffsetY = { it },
                animationSpec = if (reducedMotion) tween(0) else spring(
                    dampingRatio = 0.88f,
                    stiffness = Spring.StiffnessMediumLow,
                ),
            ),
            exit = slideOutVertically(
                targetOffsetY = { it },
                animationSpec = tween(if (reducedMotion) 0 else 220),
            ),
        ) {
            Column(
                modifier = Modifier
                    .widthIn(max = 540.dp)
                    .fillMaxSize()
                    .statusBarsPadding()
                    .padding(top = 20.dp)
                    .clip(RoundedCornerShape(topStart = 28.dp, topEnd = 28.dp))
                    .background(palette.solidSurface)
                    .clickable(
                        interactionSource = remember { MutableInteractionSource() },
                        indication = null,
                        onClick = {},
                    ),
            ) {
                // Scrollable editorial body: supports arbitrary future media & sections cleanly.
                Column(
                    modifier = Modifier
                        .weight(1f)
                        .fillMaxWidth()
                        .verticalScroll(rememberScrollState())
                        .padding(horizontal = 28.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    Spacer(Modifier.height(40.dp))
                    Text(
                        text = guide.title,
                        style = MaterialTheme.typography.headlineMedium.copy(
                            fontSize = 28.sp,
                            lineHeight = 36.sp,
                            fontWeight = FontWeight.Bold,
                        ),
                        color = palette.textPrimary,
                        textAlign = TextAlign.Center,
                    )
                    if (guide.subtitle.isNotBlank()) {
                        Spacer(Modifier.height(10.dp))
                        Text(
                            text = guide.subtitle,
                            style = MaterialTheme.typography.bodyMedium.copy(
                                fontSize = 15.sp,
                                lineHeight = 22.sp,
                            ),
                            color = palette.textSecondary,
                            textAlign = TextAlign.Center,
                        )
                    }

                    Spacer(Modifier.height(34.dp))

                    Column(
                        modifier = Modifier.fillMaxWidth(),
                        verticalArrangement = Arrangement.spacedBy(24.dp),
                    ) {
                        guide.items.forEach { item ->
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                verticalAlignment = Alignment.Top,
                                horizontalArrangement = Arrangement.spacedBy(16.dp),
                            ) {
                                Box(
                                    modifier = Modifier
                                        .padding(top = 2.dp)
                                        .size(40.dp)
                                        .clip(RoundedCornerShape(12.dp))
                                        .background(palette.accent.copy(alpha = 0.12f)),
                                    contentAlignment = Alignment.Center,
                                ) {
                                    SharedIcon(
                                        id = resolveGuideIcon(item.icon),
                                        tint = palette.accent,
                                        modifier = Modifier.size(21.dp),
                                    )
                                }
                                Column(
                                    modifier = Modifier.weight(1f),
                                    verticalArrangement = Arrangement.spacedBy(3.dp),
                                ) {
                                    Text(
                                        text = item.title,
                                        style = MaterialTheme.typography.titleSmall.copy(
                                            fontSize = 16.sp,
                                            fontWeight = FontWeight.SemiBold,
                                        ),
                                        color = palette.textPrimary,
                                    )
                                    if (item.detail.isNotBlank()) {
                                        Text(
                                            text = item.detail,
                                            style = MaterialTheme.typography.bodyMedium.copy(
                                                fontSize = 14.sp,
                                                lineHeight = 20.sp,
                                            ),
                                            color = palette.textSecondary,
                                        )
                                    }
                                }
                            }
                        }
                    }

                    if (replacingInstance && guide.replaceNote.isNotBlank()) {
                        Spacer(Modifier.height(28.dp))
                        Box(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clip(RoundedCornerShape(12.dp))
                                .background(palette.warning.copy(alpha = 0.09f))
                                .padding(horizontal = 14.dp, vertical = 12.dp),
                        ) {
                            Text(
                                text = guide.replaceNote,
                                style = MaterialTheme.typography.bodySmall.copy(lineHeight = 19.sp),
                                color = palette.warning,
                            )
                        }
                    }

                    Spacer(Modifier.height(24.dp))
                }

                // Pinned sticky footer — always anchored cleanly above the navigation bar.
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .navigationBarsPadding()
                        .padding(start = 24.dp, end = 24.dp, top = 8.dp, bottom = 20.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                    verticalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    Row(
                        modifier = Modifier
                            .clip(RoundedCornerShape(10.dp))
                            .clickable { dontShowAgain = !dontShowAgain }
                            .padding(horizontal = 8.dp, vertical = 2.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Checkbox(
                            checked = dontShowAgain,
                            onCheckedChange = { dontShowAgain = it },
                            colors = CheckboxDefaults.colors(checkedColor = palette.accent),
                        )
                        Text(
                            text = "不再显示此页",
                            style = MaterialTheme.typography.bodyMedium,
                            color = palette.textSecondary,
                        )
                    }
                    GlassPrimaryButton(
                        text = "继续",
                        onClick = ::closeWithContinue,
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            }
        }
    }
}
