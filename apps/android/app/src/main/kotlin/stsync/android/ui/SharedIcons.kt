// GENERATED FILE - DO NOT EDIT BY HAND.
// Source of truth: design/icons/icons.json
// Regenerate via: python tools/scripts/gen_icons.py --android
package stsync.android.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.withTransform
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

enum class SharedIconId { Tavern, Install, LanRadar, Download, Sync, Refresh, NavigationSettings, Device, Folder, External, Play, Stop, Copy, Check, Clock, ChevronDown, ChevronUp, ChevronRight, ChevronLeft, ArrowRight, Close, Plus, Trash, Link, Logs, Search, Filter, Phone, Task, Alert, Info, Shield, Settings, Pause, Github, More, Package }

private fun sharedIconPathData(id: SharedIconId): List<String> = when (id) {
        SharedIconId.Tavern -> listOf(
            "M5.8 4.2h3.2a1.6 1.6 0 0 1 1.6 1.6v3.2a1.6 1.6 0 0 1-1.6 1.6H5.8a1.6 1.6 0 0 1-1.6-1.6V5.8a1.6 1.6 0 0 1 1.6-1.6z",
            "M15 4.2h3.2a1.6 1.6 0 0 1 1.6 1.6v3.2a1.6 1.6 0 0 1-1.6 1.6H15a1.6 1.6 0 0 1-1.6-1.6V5.8a1.6 1.6 0 0 1 1.6-1.6z",
            "M5.8 13.4h3.2a1.6 1.6 0 0 1 1.6 1.6v3.2a1.6 1.6 0 0 1-1.6 1.6H5.8a1.6 1.6 0 0 1-1.6-1.6V15a1.6 1.6 0 0 1 1.6-1.6z",
            "M15 13.4h3.2a1.6 1.6 0 0 1 1.6 1.6v3.2a1.6 1.6 0 0 1-1.6 1.6H15a1.6 1.6 0 0 1-1.6-1.6V15a1.6 1.6 0 0 1 1.6-1.6z",
        )
        SharedIconId.Install -> listOf(
            "M5.4 4.3h13.2a2.2 2.2 0 0 1 2.2 2.2v11a2.2 2.2 0 0 1-2.2 2.2H5.4a2.2 2.2 0 0 1-2.2-2.2v-11a2.2 2.2 0 0 1 2.2-2.2z",
            "M7.4 9.2 10.6 12 7.4 14.8",
            "M12 14.8h4.4",
        )
        SharedIconId.LanRadar -> listOf(
            "M4 9V7a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2h-4",
            "M4 13a6 6 0 0 1 6 6",
            "M4 16.2a2.8 2.8 0 0 1 2.8 2.8",
            "M4.4 18.6h.01",
        )
        SharedIconId.Download -> listOf(
            "M12 4v9",
            "M8.4 9.6 12 13.2l3.6-3.6",
            "M5 16.4v1.4A2.2 2.2 0 0 0 7.2 20h9.6a2.2 2.2 0 0 0 2.2-2.2v-1.4",
        )
        SharedIconId.Sync -> listOf(
            "M4.6 12a7.4 7.4 0 0 1 12.4-5.4",
            "M17.6 4.4v3.4h-3.4",
            "M19.4 12a7.4 7.4 0 0 1-12.4 5.4",
            "M6.4 19.6v-3.4h3.4",
        )
        SharedIconId.Refresh -> listOf(
            "M4.6 12a7.4 7.4 0 0 1 12.4-5.4",
            "M17.6 4.4v3.4h-3.4",
            "M19.4 12a7.4 7.4 0 0 1-12.4 5.4",
            "M6.4 19.6v-3.4h3.4",
        )
        SharedIconId.NavigationSettings -> listOf(
            "M10 3.5h4l.5 2.4 1.3.8 2.3-.8 2 3.4-1.8 1.6v1.6l1.8 1.6-2 3.4-2.3-.8-1.3.8-.5 2.4h-4l-.5-2.4-1.3-.8-2.3.8-2-3.4 1.8-1.6v-1.6L3.9 9.3l2-3.4 2.3.8 1.3-.8z",
            "M15 11.5a3 3 0 1 1-6 0a3 3 0 1 1 6 0",
        )
        SharedIconId.Device -> listOf(
            "M4.9 5h8.6a1.5 1.5 0 0 1 1.5 1.5v5.6a1.5 1.5 0 0 1-1.5 1.5H4.9a1.5 1.5 0 0 1-1.5-1.5V6.5A1.5 1.5 0 0 1 4.9 5z",
            "M7.6 18h3.4",
            "M9.2 13.6V18",
            "M18 9.4h1.6a1.2 1.2 0 0 1 1.2 1.2v7.2a1.2 1.2 0 0 1-1.2 1.2H18a1.2 1.2 0 0 1-1.2-1.2v-7.2a1.2 1.2 0 0 1 1.2-1.2z",
        )
        SharedIconId.Folder -> listOf(
            "M4 7.6A1.6 1.6 0 0 1 5.6 6h3.1l1.8 2h7.9A1.6 1.6 0 0 1 20 9.6v6.8A1.6 1.6 0 0 1 18.4 18H5.6A1.6 1.6 0 0 1 4 16.4z",
        )
        SharedIconId.External -> listOf(
            "M14 5h5v5",
            "M19 5l-8 8",
            "M18 14.2v3.2A1.6 1.6 0 0 1 16.4 19H6.6A1.6 1.6 0 0 1 5 17.4V7.6A1.6 1.6 0 0 1 6.6 6h3.2",
        )
        SharedIconId.Play -> listOf(
            "M8.4 5.4 18 12l-9.6 6.6z",
        )
        SharedIconId.Stop -> listOf(
            "M8.6 7h6.8A1.6 1.6 0 0 1 17 8.6v6.8a1.6 1.6 0 0 1-1.6 1.6H8.6A1.6 1.6 0 0 1 7 15.4V8.6A1.6 1.6 0 0 1 8.6 7z",
        )
        SharedIconId.Copy -> listOf(
            "M11 9h6a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2h-6a2 2 0 0 1-2-2v-7a2 2 0 0 1 2-2z",
            "M15 6.6A2.6 2.6 0 0 0 12.4 4H6.6A2.6 2.6 0 0 0 4 6.6v6.8A2.6 2.6 0 0 0 6.6 16",
        )
        SharedIconId.Check -> listOf(
            "M5.4 12.6 10 17.2 18.6 8",
        )
        SharedIconId.Clock -> listOf(
            "M19.6 12a7.6 7.6 0 1 1-15.2 0a7.6 7.6 0 1 1 15.2 0",
            "M12 7.8v4.6l3 1.8",
        )
        SharedIconId.ChevronDown -> listOf(
            "M7 10.4 12 15l5-4.6",
        )
        SharedIconId.ChevronUp -> listOf(
            "M7 13.6 12 9l5 4.6",
        )
        SharedIconId.ChevronRight -> listOf(
            "M10 7l5 5-5 5",
        )
        SharedIconId.ChevronLeft -> listOf(
            "M14 7l-5 5 5 5",
        )
        SharedIconId.ArrowRight -> listOf(
            "M5 12h13",
            "M13 7l5 5-5 5",
        )
        SharedIconId.Close -> listOf(
            "M6.6 6.6 17.4 17.4",
            "M17.4 6.6 6.6 17.4",
        )
        SharedIconId.Plus -> listOf(
            "M12 6v12",
            "M6 12h12",
        )
        SharedIconId.Trash -> listOf(
            "M5.6 7.6h12.8",
            "M9.6 7.6V5.9h4.8v1.7",
            "M7.2 7.6 8.2 19h7.6l1-11.4",
            "M10.3 10.8l.3 5.2",
            "M13.7 10.8l-.3 5.2",
        )
        SharedIconId.Link -> listOf(
            "M10.2 13.8a3.4 3.4 0 0 0 4.8 0l2.9-3a3.4 3.4 0 0 0-4.8-4.8l-1 1",
            "M13.8 10.2a3.4 3.4 0 0 0-4.8 0l-2.9 3a3.4 3.4 0 0 0 4.8 4.8l1-1",
        )
        SharedIconId.Logs -> listOf(
            "M5 7h14",
            "M5 12h14",
            "M5 17h9",
        )
        SharedIconId.Search -> listOf(
            "M16.6 11a5.6 5.6 0 1 1-11.2 0a5.6 5.6 0 1 1 11.2 0",
            "M15.3 15.3 20 20",
        )
        SharedIconId.Filter -> listOf(
            "M5 7h14l-5.6 6.4V19l-2.8-1.6v-4z",
        )
        SharedIconId.Phone -> listOf(
            "M9.4 3h5.2a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H9.4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2z",
            "M11 18.4h2",
        )
        SharedIconId.Task -> listOf(
            "M4.6 7.4 6.6 9.4 9.6 6",
            "M4.6 17.4 6.6 19.4 9.6 16",
            "M12.4 8h7",
            "M12.4 18h7",
        )
        SharedIconId.Alert -> listOf(
            "M12 4.4 20.2 19H3.8z",
            "M12 9.6v4.2",
            "M12 16.4v.2",
        )
        SharedIconId.Info -> listOf(
            "M19.6 12a7.6 7.6 0 1 1-15.2 0a7.6 7.6 0 1 1 15.2 0",
            "M12 11.2v5",
            "M12 8.2v.2",
        )
        SharedIconId.Shield -> listOf(
            "M12 4 18.4 6.4v4.9c0 4-2.5 7.1-6.4 8.4-3.9-1.3-6.4-4.4-6.4-8.4V6.4z",
            "M9.4 12.2 11.4 14.2 14.8 10",
        )
        SharedIconId.Settings -> listOf(
            "M15.1 12a3.1 3.1 0 1 1-6.2 0a3.1 3.1 0 1 1 6.2 0",
            "M12 3.4v2.4",
            "M12 18.2v2.4",
            "M4.7 7.7l2 1.2",
            "M17.3 15.1l2 1.2",
            "M4.7 16.3l2-1.2",
            "M17.3 8.9l2-1.2",
        )
        SharedIconId.Pause -> listOf(
            "M9.6 6.4v11.2",
            "M14.4 6.4v11.2",
        )
        SharedIconId.Github -> listOf(
            "M9.2 19.4c-3.8 1-3.8-1.9-5.2-2.3",
            "M15 21.2v-3.3c0-1 .3-1.6-.4-2.3 2.7-.3 4.9-1.5 4.9-5.8a4.5 4.5 0 0 0-1.2-3.1 4.2 4.2 0 0 0-.1-3.1s-1.3-.4-4 1.6a10.2 10.2 0 0 0-5.1 0c-2.7-2-4-1.6-4-1.6a4.2 4.2 0 0 0-.1 3.1A4.5 4.5 0 0 0 3.7 9.8c0 4.3 2.2 5.5 4.9 5.8-.5.6-.6 1.2-.4 2.3v3.3",
        )
        SharedIconId.More -> listOf(
            "M7.3 12a1.3 1.3 0 1 1-2.6 0a1.3 1.3 0 1 1 2.6 0",
            "M13.3 12a1.3 1.3 0 1 1-2.6 0a1.3 1.3 0 1 1 2.6 0",
            "M19.3 12a1.3 1.3 0 1 1-2.6 0a1.3 1.3 0 1 1 2.6 0",
        )
        SharedIconId.Package -> listOf(
            "M12 3.2 4.5 7.4v9.2L12 20.8l7.5-4.2V7.4L12 3.2z",
            "M4.5 7.4 12 11.6l7.5-4.2",
            "M12 11.6v9.2",
            "M8.3 5.3 15.8 9.5",
        )
}

@Composable
fun SharedIcon(
    id: SharedIconId,
    tint: Color,
    modifier: Modifier = Modifier,
    size: Dp = 24.dp,
) {
    val paths = remember(id) {
        sharedIconPathData(id).map { data ->
            Path().also { target -> PathParser().parsePathString(data).toPath(target) }
        }
    }
    Canvas(modifier.size(size)) {
        val scale = this.size.minDimension / 24.0f
        val stroke = Stroke(
            width = 1.8f,
            cap = StrokeCap.Round,
            join = StrokeJoin.Round,
        )
        withTransform({ scale(scaleX = scale, scaleY = scale, pivot = androidx.compose.ui.geometry.Offset.Zero) }) {
            paths.forEach { path ->
                drawPath(path = path, color = tint, style = stroke)
            }
        }
    }
}
