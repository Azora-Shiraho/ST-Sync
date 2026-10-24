package stsync.android.ui

import androidx.compose.runtime.*
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import stsync.android.EmbeddedHost

@Composable
fun EmbeddedSettingsPage(onBack: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var status by remember { mutableStateOf("验证中") }
    var busy by remember { mutableStateOf(false) }
    var tasks by remember { mutableStateOf(emptyList<stsync.android.RuntimeTask>()) }
    LaunchedEffect(Unit) {
        while (true) {
            val snapshot = withContext(Dispatchers.IO) { EmbeddedHost.snapshot(context) }
            tasks = withContext(Dispatchers.IO) { stsync.android.RuntimeStore(context, "embedded").tasks() }
            if (!busy) status = when (snapshot.state) {
                "ready" -> "正在运行"
                "stopped" -> "已停止"
                "not_prepared" -> "请先准备组件"
                "stopping" -> "正在停止"
                "starting" -> "正在启动"
                else -> "需要重新检查运行状态"
            }
            delay(1500)
        }
    }
    GlassScaffold(title = "内置运行", onBack = onBack) {
        SectionHeader("酒馆")
        ListGroup {
            ListRow(title = "运行状态", subtitle = status)
            ListRow(title = "准备组件", onClick = if (busy) null else ({
                busy = true
                scope.launch {
                    status = withContext(Dispatchers.IO) { runCatching { EmbeddedHost.prepare(context); "组件已准备" }.getOrElse { "准备失败，请查看诊断" } }
                    busy = false
                }
            }))
            ListRow(title = "启动", onClick = if (busy) null else ({
                scope.launch { status = withContext(Dispatchers.IO) { runCatching { EmbeddedHost.start(context); "正在启动" }.getOrElse { "启动未完成，请检查组件" } } }
            }))
            ListRow(title = "停止", onClick = { EmbeddedHost.stop(context); status = "已请求停止" })
            ListRow(title = "打开酒馆", onClick = {
                context.startActivity(android.content.Intent(android.content.Intent.ACTION_VIEW, android.net.Uri.parse("http://127.0.0.1:18884/")))
            })
        }
        if (tasks.isNotEmpty()) {
            SectionHeader("最近任务")
            ListGroup {
                tasks.takeLast(5).asReversed().forEach { task ->
                    ListRow(title = when (task.operation) { "tavern.prepare" -> "准备组件"; "tavern.start" -> "启动酒馆"; "tavern.stop" -> "停止酒馆"; else -> "运行任务" },
                        subtitle = when (task.state) { "succeeded" -> "已完成"; "failed" -> "未完成，请检查运行状态"; "submitted", "running" -> "处理中"; else -> "需要核对" })
                }
            }
        }
    }
}
