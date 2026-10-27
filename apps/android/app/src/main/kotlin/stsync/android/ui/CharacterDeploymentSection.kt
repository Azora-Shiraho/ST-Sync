package stsync.android.ui

import androidx.compose.runtime.*
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.launch
import stsync.android.CharacterDeployment
import stsync.android.CharacterDeploymentCoordinator
import stsync.android.TavernMaterial

@Composable
fun CharacterDeploymentSection(taskId: String) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var host by remember(taskId) { mutableStateOf("embedded") }
    var preview by remember(taskId) { mutableStateOf<CharacterDeployment.Preview?>(null) }
    var confirmed by remember(taskId) { mutableStateOf(false) }
    var settingsResolutions by remember(taskId) { mutableStateOf(emptyMap<String, String>()) }
    var busy by remember(taskId) { mutableStateOf(false) }
    var message by remember(taskId) { mutableStateOf("") }
    val cancelRequested = remember(taskId) { java.util.concurrent.atomic.AtomicBoolean(false) }
    DisposableEffect(taskId) { onDispose { cancelRequested.set(true) } }
    LaunchedEffect(taskId, host) {
        if (CharacterDeploymentCoordinator(context, host).verified(taskId)) message = "已写入并核验"
    }
    SectionHeader("写入酒馆资料")
    ListGroup {
        ListRow(title = "内置酒馆", subtitle = if (host == "embedded") "当前目标" else "选择后写入独立运行环境", onClick = {
            if (!busy && host != "embedded") { host = "embedded"; preview = null; confirmed = false; settingsResolutions = emptyMap(); message = "" }
        })
        ListRow(title = "Termux 酒馆", subtitle = if (host == "termux") "当前目标 · 可选运行方式" else "需要 Termux 命令授权", onClick = {
            if (!busy && host != "termux") { host = "termux"; preview = null; confirmed = false; settingsResolutions = emptyMap(); message = "" }
        })
        ListRow(title = "预览目标", subtitle = if (host == "embedded") "内置酒馆 · 默认用户" else "Termux 酒馆 · 默认用户", onClick = {
            if (!busy) scope.launch {
                busy = true
                runCatching { CharacterDeploymentCoordinator(context, host).preview(taskId, settingsResolutions = settingsResolutions) }
                    .onSuccess { preview = it; message = ""; confirmed = false }
                    .onFailure { message = it.message?.takeIf { detail -> detail.contains("暂存") }
                        ?: if (host == "termux") "Termux 酒馆暂不可用，请检查设置中的授权与运行状态" else "暂存已保留，请检查资料类型与酒馆状态" }
                busy = false
            }
        })
        preview?.let { current ->
            ListRow(
                title = current.relativePath,
                subtitle = if (current.kind == stsync.android.TavernMaterialKind.SETTINGS)
                    "设置 · ${current.conflicts.size} 项字段冲突 · ${current.preservedTargetFields.size} 项设备资料保留"
                else "${current.kind.label} · ${if (current.targetDigest == null) "新增" else "目标已有内容"}",
            )
            if (current.bundleItems.isNotEmpty()) {
                ListRow(title = "群组关联资料 · ${current.bundleItems.size} 项")
                current.bundleItems.forEach { item ->
                    ListRow(title = item.relativePath, subtitle = if (item.targetDigest == null) "新增" else "目标已有内容")
                }
            }
            current.unresolvedReferences.forEach { reference ->
                ListRow(title = "待处理关联：$reference", subtitle = "关联资料未齐全，暂不写入")
            }
            current.conflicts.filter { it.resolution == null }.forEach { conflict ->
                ListRow(title = "字段冲突：${conflict.path}", subtitle = "选择保留的内容")
                ListRow(title = "保留此设备", onClick = {
                    if (!busy) scope.launch {
                        val updated = settingsResolutions + (conflict.path to "target")
                        settingsResolutions = updated
                        busy = true
                        runCatching { CharacterDeploymentCoordinator(context, host).preview(taskId, settingsResolutions = updated) }
                            .onSuccess { preview = it; confirmed = false; message = "" }
                            .onFailure { message = "设置暂不可预览，暂存资料已保留" }
                        busy = false
                    }
                })
                ListRow(title = "采用接收内容", onClick = {
                    if (!busy) scope.launch {
                        val updated = settingsResolutions + (conflict.path to "incoming")
                        settingsResolutions = updated
                        busy = true
                        runCatching { CharacterDeploymentCoordinator(context, host).preview(taskId, settingsResolutions = updated) }
                            .onSuccess { preview = it; confirmed = false; message = "" }
                            .onFailure { message = "设置暂不可预览，暂存资料已保留" }
                        busy = false
                    }
                })
            }
            if (current.ready) ListRow(
                title = "已保存资料并关闭酒馆页面",
                subtitle = if (confirmed) "已确认；写入时会暂停酒馆并重新加载" else "保存并关闭页面后确认",
                onClick = { confirmed = !confirmed },
            )
            fun write(overwrite: Boolean) {
                if (busy || !confirmed) return
                scope.launch {
                    busy = true
                    cancelRequested.set(false)
                    runCatching { CharacterDeploymentCoordinator(context, host).deploy(current, confirmed, overwrite, openBrowser = false) { cancelRequested.get() } }
                        .onSuccess {
                            message = if (it.reloaded) "已写入、核验并重新加载" else if (host == "embedded") {
                                "资料已写入并核验；酒馆启动未完成，可在设置中重新打开"
                            } else "资料已写入并核验；酒馆启动未完成，可在设置中重新打开"
                            preview = null
                            confirmed = false
                        }
                        .onFailure { message = "写入暂未完成，暂存与备份已保留。请处理后重新预览" }
                    busy = false
                }
            }
            if (!current.ready) {
                ListRow(title = "完成待处理选择后再写入")
            } else if (current.requiresOverwrite) {
                if (TavernMaterial.canFork(current.relativePath)) ListRow(title = "保留两份", onClick = {
                    if (!busy) scope.launch {
                        busy = true
                        runCatching { CharacterDeploymentCoordinator(context, host).previewFork(taskId, current.relativePath) }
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
