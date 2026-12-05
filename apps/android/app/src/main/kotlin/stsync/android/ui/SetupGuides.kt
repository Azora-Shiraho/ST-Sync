package stsync.android.ui

import android.content.Context
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CheckboxDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import org.json.JSONObject

/**
 * Modular setup guide model loaded from `assets/setup_guides.json`.
 * - Update `assets/setup_guides.json` to revise guide copy/steps without editing Kotlin.
 * - Enhance [SetupGuidePage] here (e.g. add images, Lottie, or video clips) without
 *   touching [FirstSetupPage] or [EmbeddedSettingsPage].
 */
data class SetupGuideSpec(
    val key: String,
    val title: String,
    val summary: String,
    val steps: List<String>,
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
                    val stepsArr = obj.optJSONArray("steps")
                    val steps = buildList {
                        if (stepsArr != null) {
                            for (i in 0 until stepsArr.length()) {
                                val text = stepsArr.optString(i).trim()
                                if (text.isNotEmpty()) add(text)
                            }
                        }
                    }
                    put(
                        key,
                        SetupGuideSpec(
                            key = key,
                            title = obj.optString("title"),
                            summary = obj.optString("summary"),
                            steps = steps,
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

private fun guideHeroIcon(guideKey: String): SharedIconId = when (guideKey) {
    "network" -> SharedIconId.Download
    "folder" -> SharedIconId.Folder
    "bundled" -> SharedIconId.Package
    "computer" -> SharedIconId.Sync
    else -> SharedIconId.Info
}

/**
 * Standalone tutorial page shown before a setup method's confirmation page until
 * the user explicitly chooses "不再显示" for this specific [guideKey].
 */
@Composable
fun SetupGuidePage(
    guideKey: String,
    replacingInstance: Boolean,
    onContinue: () -> Unit,
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val palette = LocalGlassPalette.current
    val guide = remember(guideKey) { SetupGuideStore.load(context.applicationContext)[guideKey] }
    var dontShowAgain by remember(guideKey) { mutableStateOf(false) }

    GlassScaffold(
        title = guide?.title?.ifBlank { "使用说明" } ?: "使用说明",
        onBack = onBack,
        pageActions = {
            Column(
                modifier = Modifier.fillMaxWidth(),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(10.dp))
                        .clickable { dontShowAgain = !dontShowAgain }
                        .padding(vertical = 2.dp),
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
                    onClick = {
                        if (dontShowAgain) {
                            SetupGuideStore.setDismissed(context.applicationContext, guideKey, true)
                        }
                        onContinue()
                    },
                    modifier = Modifier.fillMaxWidth(),
                )
            }
        },
    ) {
        if (guide != null) {
            // Hero / visual slot — future images, Lottie animations, or demo clips plug in here.
            ListGroup(modifier = Modifier.fillMaxWidth()) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 20.dp, vertical = 24.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                    verticalArrangement = Arrangement.spacedBy(12.dp),
                ) {
                    Box(
                        modifier = Modifier
                            .size(64.dp)
                            .clip(CircleShape)
                            .background(palette.accent.copy(alpha = 0.14f)),
                        contentAlignment = Alignment.Center,
                    ) {
                        SharedIcon(
                            id = guideHeroIcon(guideKey),
                            tint = palette.accent,
                            modifier = Modifier.size(30.dp),
                        )
                    }
                    Text(
                        text = guide.title,
                        style = MaterialTheme.typography.headlineSmall,
                        fontWeight = FontWeight.SemiBold,
                        color = palette.textPrimary,
                        textAlign = TextAlign.Center,
                    )
                    if (guide.summary.isNotBlank()) {
                        Text(
                            text = guide.summary,
                            style = MaterialTheme.typography.bodyMedium,
                            color = palette.textSecondary,
                            textAlign = TextAlign.Center,
                        )
                    }
                }
            }

            if (guide.steps.isNotEmpty()) {
                SectionHeader("操作步骤")
                ListGroup(modifier = Modifier.fillMaxWidth()) {
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 16.dp, vertical = 16.dp),
                        verticalArrangement = Arrangement.spacedBy(12.dp),
                    ) {
                        guide.steps.forEachIndexed { index, step ->
                            Row(
                                verticalAlignment = Alignment.Top,
                                horizontalArrangement = Arrangement.spacedBy(12.dp),
                            ) {
                                Box(
                                    modifier = Modifier
                                        .padding(top = 1.dp)
                                        .size(22.dp)
                                        .clip(CircleShape)
                                        .background(palette.accent.copy(alpha = 0.14f)),
                                    contentAlignment = Alignment.Center,
                                ) {
                                    Text(
                                        text = "${index + 1}",
                                        style = MaterialTheme.typography.labelSmall,
                                        fontWeight = FontWeight.SemiBold,
                                        color = palette.accent,
                                    )
                                }
                                Text(
                                    text = step,
                                    style = MaterialTheme.typography.bodyMedium,
                                    color = palette.textPrimary,
                                    modifier = Modifier.weight(1f),
                                )
                            }
                        }
                    }
                }
            }

            if (replacingInstance && guide.replaceNote.isNotBlank()) {
                ListGroup(modifier = Modifier.fillMaxWidth()) {
                    Box(
                        modifier = Modifier
                            .fillMaxWidth()
                            .background(palette.warning.copy(alpha = 0.08f))
                            .padding(horizontal = 16.dp, vertical = 14.dp),
                    ) {
                        Text(
                            text = guide.replaceNote,
                            style = MaterialTheme.typography.bodySmall,
                            color = palette.warning,
                        )
                    }
                }
            }
        }
    }
}
