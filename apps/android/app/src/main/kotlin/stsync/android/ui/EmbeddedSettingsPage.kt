package stsync.android.ui

import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import stsync.android.EmbeddedHost
import stsync.android.RuntimeInstance
import stsync.android.RuntimeStore
import stsync.android.RuntimeTask

@Composable
fun EmbeddedSettingsPage(onBack: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var status by remember { mutableStateOf("正在检查") }
    var busy by remember { mutableStateOf(false) }
    var instance by remember { mutableStateOf<RuntimeInstance?>(null) }
    var tasks by remember { mutableStateOf(emptyList<RuntimeTask>()) }
    LaunchedEffect(Unit) {
        while (true) {
            val snapshot = withContext(Dispatchers.IO) { EmbeddedHost.snapshot(context) }
            instance = snapshot
            tasks = withContext(Dispatchers.IO) { RuntimeStore(context, "embedded").tasks() }
            if (!busy) status = when (snapshot.state) {
                "ready" -> "正在运行"
                "stopped" -> "已停止"
                "not_prepared" -> "尚未准备"
                "stopping" -> "正在停止"
                "starting" -> "正在启动"
                else -> "需要恢复检查"
            }
            delay(1500)
        }
    }
    GlassScaffold(title = "内置酒馆", onBack = onBack) {
        SectionCaption("应用会在本机准备并运行酒馆，无需安装 Termux。")
        SectionHeader("运行状态")
        ListGroup {
            ListRow(
                title = status,
                subtitle = instance?.version?.takeIf { it.isNotBlank() }?.let { "版本 $it" },
            )
            RowDivider()
            ListRow(
                title = "准备内置组件",
                subtitle = if (busy) "正在处理，可留在此页查看结果。" else "首次使用或需要恢复时准备。",
                onClick = if (busy || instance?.httpReady == true) null else ({
                    busy = true
                    status = "正在准备组件"
                    scope.launch {
                        try {
                            status = withContext(Dispatchers.IO) {
                                runCatching { EmbeddedHost.prepare(context); "组件已准备" }
                                    .getOrElse { "准备失败，可重试" }
                            }
                        } finally {
                            busy = false
                        }
                    }
                }),
            )
            RowDivider()
            ListRow(
                title = "启动酒馆",
                subtitle = "组件准备完成后启动本机服务。",
                onClick = if (busy || instance?.managed != true || instance?.httpReady == true) null else ({
                    busy = true
                    status = "正在启动酒馆"
                    scope.launch {
                        try {
                            status = withContext(Dispatchers.IO) {
                                runCatching { EmbeddedHost.start(context); "正在启动" }
                                    .getOrElse { "启动未完成，可重试" }
                            }
                        } finally {
                            busy = false
                        }
                    }
                }),
            )
            RowDivider()
            ListRow(
                title = "停止酒馆",
                onClick = if (busy || instance?.managed != true || instance?.state == "stopped") null else ({
                    busy = true
                    status = "正在停止酒馆"
                    scope.launch {
                        try {
                            withContext(Dispatchers.IO) { EmbeddedHost.stop(context) }
                            status = "正在停止"
                        } finally {
                            busy = false
                        }
                    }
                }),
            )
            RowDivider()
            ListRow(
                title = "打开酒馆",
                subtitle = if (instance?.httpReady == true) "在浏览器中打开本机服务。" else "服务就绪后可打开。",
                onClick = if (instance?.httpReady == true) ({
                    context.startActivity(
                        android.content.Intent(
                            android.content.Intent.ACTION_VIEW,
                            android.net.Uri.parse("http://127.0.0.1:18884/"),
                        ),
                    )
                }) else null,
            )
        }
        if (busy) {
            LinearProgressIndicator(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp))
        }
        if (tasks.isNotEmpty()) {
            SectionHeader("最近任务")
            ListGroup {
                tasks.takeLast(5).asReversed().forEach { task ->
                    ListRow(
                        title = when (task.operation) {
                            "tavern.prepare" -> "准备组件"
                            "tavern.start" -> "启动酒馆"
                            "tavern.stop" -> "停止酒馆"
                            else -> "运行任务"
                        },
                        subtitle = when (task.state) {
                            "succeeded" -> "已完成"
                            "failed" -> "未完成，可重试"
                            "submitted", "running" -> "处理中"
                            "waiting_recovery" -> "应用重启后需要恢复检查"
                            else -> "需要核对"
                        },
                    )
                }
            }
        }
    }
}
