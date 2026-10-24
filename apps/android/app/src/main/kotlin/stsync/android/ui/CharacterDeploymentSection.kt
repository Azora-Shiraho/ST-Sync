package stsync.android.ui

import androidx.compose.runtime.*
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.launch
import stsync.android.CharacterDeployment
import stsync.android.CharacterDeploymentCoordinator

@Composable
fun CharacterDeploymentSection(taskId: String) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var host by remember(taskId) { mutableStateOf("embedded") }
    var preview by remember(taskId) { mutableStateOf<CharacterDeployment.Preview?>(null) }
    var confirmed by remember(taskId) { mutableStateOf(false) }
    var busy by remember(taskId) { mutableStateOf(false) }
    var message by remember(taskId) { mutableStateOf("") }
    val cancelRequested = remember(taskId) { java.util.concurrent.atomic.AtomicBoolean(false) }
    DisposableEffect(taskId) { onDispose { cancelRequested.set(true) } }
    LaunchedEffect(taskId, host) {
        if (CharacterDeploymentCoordinator(context, host).verified(taskId)) message = "已写入并核验"
    }
    SectionHeader("写入酒馆")
    ListGroup {
        ListRow(title = "内置酒馆", subtitle = if (host == "embedded") "当前目标" else "选择后写入独立运行环境", onClick = {
            if (!busy && host != "embedded") { host = "embedded"; preview = null; confirmed = false; message = "" }
        })
        ListRow(title = "Termux 酒馆", subtitle = if (host == "termux") "当前目标 · 可选运行方式" else "需要 Termux 命令授权", onClick = {
            if (!busy && host != "termux") { host = "termux"; preview = null; confirmed = false; message = "" }
        })
        ListRow(title = "预览目标", subtitle = if (host == "embedded") "内置酒馆 · 默认用户" else "Termux 酒馆 · 默认用户", onClick = {
            if (!busy) scope.launch {
                busy = true
                runCatching { CharacterDeploymentCoordinator(context, host).preview(taskId) }
                    .onSuccess { preview = it; message = ""; confirmed = false }
                    .onFailure { message = if (host == "termux") "Termux 酒馆暂不可用，请检查设置中的授权与运行状态" else "暂存已保留，请检查角色卡与酒馆资料" }
                busy = false
            }
        })
        preview?.let { current ->
            ListRow(title = current.name, subtitle = if (current.targetDigest == null) "新增角色" else "已有同名角色")
            ListRow(title = "已保存并关闭酒馆页面", subtitle = if (confirmed) "已确认" else "保存后停止酒馆，再确认此项", onClick = { confirmed = !confirmed })
            fun write(overwrite: Boolean) {
                if (busy || !confirmed) return
                scope.launch {
                    busy = true
                    cancelRequested.set(false)
                    runCatching { CharacterDeploymentCoordinator(context, host).deploy(current, confirmed, overwrite) { cancelRequested.get() } }
                        .onSuccess { message = "已写入并核验"; preview = null; confirmed = false }
                        .onFailure { message = if (host == "termux") "写入未完成，暂存与备份已保留。请检查酒馆状态后重新预览" else "写入未完成，暂存与备份已保留。请停止酒馆并重新预览" }
                    busy = false
                }
            }
            if (current.targetDigest != null && current.targetDigest != current.receivedDigest) {
                ListRow(title = "保留两份", onClick = {
                    if (!busy) scope.launch {
                        busy = true
                        val name = current.name.removeSuffix(".png") + "-" + java.util.UUID.randomUUID().toString().take(8) + ".png"
                        runCatching { CharacterDeploymentCoordinator(context, host).preview(taskId, name) }
                            .onSuccess { preview = it; confirmed = false }
                            .onFailure { message = "请重新预览" }
                        busy = false
                    }
                })
                ListRow(title = "备份并替换", onClick = { write(true) })
            } else ListRow(title = "写入", onClick = { write(false) })
            ListRow(title = "核对上次写入", onClick = {
                if (!busy && confirmed) scope.launch {
                    busy = true
                    runCatching { CharacterDeploymentCoordinator(context, host).recover(taskId, confirmed) }
                        .onSuccess { message = if (it.startsWith("restored:")) "原资料已保留，请重新预览" else "已写入并核验"; preview = null; confirmed = false }
                        .onFailure { message = "需要重新预览并裁决，暂存与事务记录已保留" }
                    busy = false
                }
            })
        }
        if (busy) ListRow(title = "取消写入", onClick = {
            cancelRequested.set(true)
            if (host == "termux") scope.launch { CharacterDeploymentCoordinator(context, host).cancel(taskId) }
        })
        if (message.isNotEmpty()) ListRow(title = message)
    }
}
