package stsync.android.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.unit.dp
import stsync.android.AppPreferences
import stsync.android.TermuxHost
import stsync.android.TermuxProxyStatus

@Composable
fun EnvironmentHomePage(
    runtimeMode: String,
    onSelectRuntimeMode: (String) -> Unit,
    termuxStatus: TermuxHost.Status,
    termuxProxyStatus: TermuxProxyStatus,
    onOpenTermux: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    val termuxSummary = when {
        !termuxStatus.installed -> "未安装"
        !termuxStatus.serviceAvailable -> "服务不可用"
        !termuxStatus.commandPermissionGranted -> "未授权"
        termuxProxyStatus.ready -> "已连接"
        else -> "已授权"
    }

    GlassScaffold(title = "环境") {
        SectionHeader("运行模式")
        ListGroup {
            ListRow(
                title = "内置运行",
                subtitle = "应用内嵌运行，开箱即用",
                onClick = { onSelectRuntimeMode(AppPreferences.RUNTIME_EMBEDDED) },
                trailing = if (runtimeMode == AppPreferences.RUNTIME_EMBEDDED) ({
                    SelectionCheckmark(palette.accent)
                }) else null,
            )
            RowDivider()
            ListRow(
                title = "Termux",
                subtitle = termuxSummary,
                onClick = onOpenTermux,
                trailing = { TrailingChevron() },
            )
            RowDivider()
            ListRow(
                title = "Shizuku",
                trailing = { StateChip("即将支持", StatusTone.Idle) },
            )
            RowDivider()
            ListRow(
                title = "Root",
                trailing = { StateChip("即将支持", StatusTone.Idle) },
            )
        }

        SectionHeader("运行环境")
        ListGroup {
            ListRow(
                title = "Node.js",
                subtitle = if (termuxProxyStatus.ready && termuxProxyStatus.runtime.isNotBlank()) {
                    "内置引擎 · Termux ${termuxProxyStatus.runtime}"
                } else {
                    "内置引擎"
                },
                trailing = { StateChip("已就绪", StatusTone.Connected) },
            )
            RowDivider()
            ListRow(
                title = "Git",
                trailing = { StateChip("即将支持", StatusTone.Idle) },
            )
        }
        Spacer(Modifier.height(8.dp))
    }
}

@Composable
private fun SelectionCheckmark(color: androidx.compose.ui.graphics.Color) {
    Canvas(Modifier.size(20.dp)) {
        val stroke = Stroke(
            width = size.minDimension * 0.13f,
            cap = StrokeCap.Round,
            join = StrokeJoin.Round,
        )
        val path = Path().apply {
            moveTo(size.width * 0.18f, size.height * 0.52f)
            lineTo(size.width * 0.42f, size.height * 0.76f)
            lineTo(size.width * 0.84f, size.height * 0.26f)
        }
        drawPath(path, color = color, style = stroke)
    }
}
