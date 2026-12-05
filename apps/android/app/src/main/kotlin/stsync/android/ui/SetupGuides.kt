package stsync.android.ui

import android.content.Context
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.expandVertically
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.shrinkVertically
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
import androidx.compose.ui.unit.dp
import org.json.JSONObject

/**
 * Modular setup guide model loaded from `assets/setup_guides.json`.
 * Update `assets/setup_guides.json` to revise guide copy/steps without editing Kotlin,
 * or customize [SetupGuideCard] here to enhance visuals without touching [FirstSetupPage].
 */
data class SetupGuideSpec(
    val key: String,
    val title: String,
    val summary: String,
    val steps: List<String>,
    val replaceNote: String,
)

private object SetupGuideStore {
    @Volatile
    private var cached: Map<String, SetupGuideSpec>? = null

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
    private const val PREFS_NAME = "stsync.setup_guides"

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

@Composable
fun SetupGuideCard(
    guideKey: String,
    replacingInstance: Boolean,
    modifier: Modifier = Modifier,
) {
    val context = LocalContext.current
    val palette = LocalGlassPalette.current
    val guide = remember(guideKey) { SetupGuideStore.load(context.applicationContext)[guideKey] } ?: return
    var dismissed by remember(guideKey) {
        mutableStateOf(SetupGuideStore.isDismissed(context.applicationContext, guideKey))
    }

    AnimatedVisibility(
        visible = !dismissed,
        enter = fadeIn() + expandVertically(),
        exit = fadeOut() + shrinkVertically(),
    ) {
        ListGroup(modifier = modifier.fillMaxWidth()) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 16.dp, vertical = 16.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween,
                    ) {
                        Text(
                            text = guide.title,
                            style = MaterialTheme.typography.titleMedium,
                            fontWeight = FontWeight.SemiBold,
                            color = palette.textPrimary,
                            modifier = Modifier.weight(1f),
                        )
                        Text(
                            text = "不再显示",
                            style = MaterialTheme.typography.labelMedium,
                            color = palette.textSecondary,
                            modifier = Modifier
                                .clip(RoundedCornerShape(6.dp))
                                .clickable {
                                    dismissed = true
                                    SetupGuideStore.setDismissed(context.applicationContext, guideKey, true)
                                }
                                .padding(horizontal = 6.dp, vertical = 2.dp),
                        )
                    }
                    if (guide.summary.isNotBlank()) {
                        Text(
                            text = guide.summary,
                            style = MaterialTheme.typography.bodySmall,
                            color = palette.textSecondary,
                        )
                    }
                }

                if (guide.steps.isNotEmpty()) {
                    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                        guide.steps.forEachIndexed { index, step ->
                            Row(
                                verticalAlignment = Alignment.Top,
                                horizontalArrangement = Arrangement.spacedBy(10.dp),
                            ) {
                                Box(
                                    modifier = Modifier
                                        .padding(top = 1.dp)
                                        .size(20.dp)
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
                                    style = MaterialTheme.typography.bodySmall,
                                    color = palette.textPrimary,
                                    modifier = Modifier.weight(1f),
                                )
                            }
                        }
                    }
                }

                if (replacingInstance && guide.replaceNote.isNotBlank()) {
                    Box(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(10.dp))
                            .background(palette.warning.copy(alpha = 0.10f))
                            .padding(horizontal = 12.dp, vertical = 10.dp),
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
