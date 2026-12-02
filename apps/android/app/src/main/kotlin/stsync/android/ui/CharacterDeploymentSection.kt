package stsync.android.ui

import androidx.compose.runtime.*
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.launch
import stsync.android.AppPreferences
import stsync.android.CharacterDeployment
import stsync.android.CharacterDeploymentCoordinator
import stsync.android.TavernMaterial

@Composable
fun CharacterDeploymentSection(taskId: String) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val host = remember(context) {
        if (AppPreferences(context.applicationContext).runtimeMode == AppPreferences.RUNTIME_TERMUX) "termux" else "embedded"
    }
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
        ListRow(
            title = "预览写入目标",
            subtitle = if (host == "embedded") "当前环境：内置运行" else "当前环境：Termux",
            onClick = {
                if (!busy) scope.launch {
                    busy = true
                    runCatching { CharacterDeploymentCoordinator(context, host).preview(taskId, settingsResolutions = settingsResolutions) }
                        .onSuccess { preview = it; message = ""; confirmed = false }
                        .onFailure {
                            message = it.message?.takeIf { detail -> detail.contains("暂存") }
                                ?: "目标酒馆暂不可用，请检查「环境」页状态"
                        }
                    busy = false
                }
            },
            trailing = { TrailingChevron() },
        )

        preview?.let { current ->
            RowDivider()
            ListRow(
                title = current.relativePath,
                subtitle = if (current.kind == stsync.android.TavernMaterialKind.SETTINGS) {
                    "设置 · ${current.conflicts.size} 项冲突"
                } else {
                    "${current.kind.label} · ${if (current.targetDigest == null) "新增" else "覆盖"}"
                },
            )
            if (current.bundleItems.isNotEmpty()) {
                current.bundleItems.forEach { item ->
                    RowDivider()
                    ListRow(
                        title = item.relativePath,
                        subtitle = if (item.targetDigest == null) "关联新增" else "关联覆盖",
                    )
                }
            }
            current.unresolvedReferences.forEach { reference ->
                RowDivider()
                ListRow(title = "缺少关联：$reference", danger = true)
            }
            current.conflicts.filter { it.resolution == null }.forEach { conflict ->
                RowDivider()
                ListRow(title = "字段冲突：${conflict.path}")
                RowDivider()
                ListRow(
                    title = "保留本机",
                    onClick = {
                        if (!busy) scope.launch {
                            val updated = settingsResolutions + (conflict.path to "target")
                            settingsResolutions = updated
                            busy = true
                            runCatching { CharacterDeploymentCoordinator(context, host).preview(taskId, settingsResolutions = updated) }
                                .onSuccess { preview = it; confirmed = false; message = "" }
                                .onFailure { message = "预览失败，暂存已保留" }
                            busy = false
                        }
                    },
                )
                RowDivider()
                ListRow(
                    title = "采用接收内容",
                    onClick = {
                        if (!busy) scope.launch {
                            val updated = settingsResolutions + (conflict.path to "incoming")
                            settingsResolutions = updated
                            busy = true
                            runCatching { CharacterDeploymentCoordinator(context, host).preview(taskId, settingsResolutions = updated) }
                                .onSuccess { preview = it; confirmed = false; message = "" }
                                .onFailure { message = "预览失败，暂存已保留" }
                            busy = false
                        }
                    },
                )
            }
            if (current.ready) {
                RowDivider()
                ListRow(
                    title = "已关闭酒馆页面并确认写入",
                    onClick = { confirmed = !confirmed },
                    trailing = if (confirmed) ({ SelectionCheckmark(LocalGlassPalette.current.accent) }) else null,
                )
            }
            fun write(overwrite: Boolean) {
                if (busy || !confirmed) return
                scope.launch {
                    busy = true
                    cancelRequested.set(false)
                    runCatching {
                        CharacterDeploymentCoordinator(context, host).deploy(current, confirmed, overwrite, openBrowser = false) { cancelRequested.get() }
                    }.onSuccess {
                        message = if (it.reloaded) "已写入并重新加载" else "已写入并核验"
                        preview = null
                        confirmed = false
                    }.onFailure { message = "写入未完成，暂存与备份已保留" }
                    busy = false
                }
            }
            if (current.ready) {
                if (current.requiresOverwrite && TavernMaterial.canFork(current.relativePath)) {
                    RowDivider()
                    ListRow(
                        title = "保留两份",
                        onClick = {
                            if (!busy) scope.launch {
                                busy = true
                                runCatching { CharacterDeploymentCoordinator(context, host).previewFork(taskId, current.relativePath) }
                                    .onSuccess { preview = it; confirmed = false }
                                    .onFailure { message = "请重新预览" }
                                busy = false
                            }
                        },
                    )
                }
                RowDivider()
                ListRow(
                    title = if (current.requiresOverwrite) "备份并替换" else "写入",
                    onClick = if (confirmed) ({ write(current.requiresOverwrite) }) else null,
                )
            }
        }
        if (busy) {
            RowDivider()
            ListRow(
                title = "取消写入",
                danger = true,
                onClick = {
                    cancelRequested.set(true)
                    if (host == "termux") scope.launch { CharacterDeploymentCoordinator(context, host).cancel(taskId) }
                },
            )
        }
        if (message.isNotEmpty()) {
            RowDivider()
            ListRow(title = message)
        }
    }
}
