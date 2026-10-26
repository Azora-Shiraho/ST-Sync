package stsync.android.ui

import android.content.Intent
import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import stsync.android.AndroidSetupManager
import stsync.android.AppPreferences
import stsync.android.ComputerSourceGroup
import stsync.android.EmbeddedHost
import stsync.android.NativeNode
import stsync.android.RuntimeInstance
import stsync.android.RuntimeStore
import stsync.android.RuntimeTask
import stsync.android.SafTavernCandidate
import stsync.android.SetupTask

@Composable
fun EmbeddedSettingsPage(
    node: NativeNode,
    onOpenDevices: () -> Unit,
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val manager = remember(context) { AndroidSetupManager(context) }
    val preferences = remember(context) { AppPreferences(context) }
    var status by remember { mutableStateOf("正在检查") }
    var busy by remember { mutableStateOf(false) }
    var instance by remember { mutableStateOf<RuntimeInstance?>(null) }
    var runtimeTasks by remember { mutableStateOf(emptyList<RuntimeTask>()) }
    var setupTasks by remember { mutableStateOf(emptyList<SetupTask>()) }
    var sourceGroups by remember { mutableStateOf(emptyList<ComputerSourceGroup>()) }
    var notice by remember { mutableStateOf("") }
    var activeTaskId by remember { mutableStateOf("") }
    var showDownloadSettings by remember { mutableStateOf(false) }
    var githubMirror by remember { mutableStateOf(preferences.githubMirror) }
    var npmRegistry by remember { mutableStateOf(preferences.npmRegistry) }
    var pendingTree by remember { mutableStateOf<Uri?>(null) }
    var candidates by remember { mutableStateOf(emptyList<SafTavernCandidate>()) }
    var pendingComputerGroup by remember { mutableStateOf<ComputerSourceGroup?>(null) }
    var computerRoots by remember { mutableStateOf(emptyList<String>()) }

    fun launchTask(task: SetupTask) {
        if (busy) return
        activeTaskId = task.id
        busy = true
        notice = ""
        scope.launch {
            try {
                manager.run(task.id)
                val latest = manager.store.get(task.id)
                notice = latest?.detail.orEmpty()
            } catch (error: CancellationException) {
                notice = "任务已取消，已完成的文件仍保留。"
            } catch (error: Exception) {
                notice = error.message ?: "任务未完成，可从最近任务继续。"
            } finally {
                busy = false
                activeTaskId = ""
                setupTasks = manager.store.tasks()
                instance = withContext(Dispatchers.IO) { EmbeddedHost.snapshot(context) }
            }
        }
    }

    val folderPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        val readWrite = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
        runCatching { context.contentResolver.takePersistableUriPermission(uri, readWrite) }
        pendingTree = uri
        scope.launch {
            busy = true
            notice = "正在检查所选目录"
            try {
                candidates = manager.scanSaf(uri)
                notice = if (candidates.isEmpty()) "未找到完整的酒馆目录，请选择包含 server.js 和锁文件的目录。" else ""
                if (candidates.size == 1) {
                    val task = manager.createSafImport(uri, candidates.single().relativePath)
                    busy = false
                    launchTask(task)
                }
            } catch (error: Exception) {
                notice = error.message ?: "目录暂不可访问，请重新选择。"
                pendingTree = null
            } finally {
                if (candidates.size != 1) busy = false
            }
        }
    }

    LaunchedEffect(Unit) {
        withContext(Dispatchers.IO) { manager.store.recoverInterrupted() }
        while (true) {
            val snapshot = withContext(Dispatchers.IO) { EmbeddedHost.snapshot(context) }
            instance = snapshot
            runtimeTasks = withContext(Dispatchers.IO) { RuntimeStore(context, "embedded").tasks() }
            setupTasks = manager.store.tasks()
            sourceGroups = withContext(Dispatchers.IO) { manager.computerGroups() }
            if (!busy) status = when (snapshot.state) {
                "ready" -> "正在运行"
                "stopped" -> if (snapshot.managed) "已停止" else "尚未设置"
                "not_prepared" -> "尚未准备"
                "stopping" -> "正在停止"
                "starting" -> "正在启动"
                else -> "需要恢复检查"
            }
            delay(1000)
        }
    }

    val currentTask = setupTasks.firstOrNull { it.id == activeTaskId }
    val displaySource = when (instance?.source) {
        "github" -> "GitHub 下载"
        "computer" -> "电脑接收"
        "folder" -> "已有文件夹"
        "bundled" -> "随包版本"
        else -> ""
    }

    GlassScaffold(
        title = "酒馆",
        onBack = onBack,
        actions = {
            GlassTextButton(text = "下载设置", onClick = { showDownloadSettings = true })
        },
    ) {
        SectionHeader("运行状态")
        ListGroup {
            ListRow(
                title = status,
                subtitle = instance?.version?.takeIf { it.isNotBlank() }?.let { "版本 $it" },
            )
            if (displaySource.isNotEmpty()) {
                RowDivider()
                ListRow(title = "来源", subtitle = displaySource)
            }
            if (instance?.accessUri?.isNotBlank() == true) {
                RowDivider()
                ListRow(title = "文件访问", subtitle = "已保存所选目录授权；运行使用应用专属副本")
            }
        }

        if (instance?.managed != true) {
            SectionHeader("首次设置")
            ListGroup {
                ListRow(
                    title = "已有文件夹",
                    subtitle = "选择可访问的酒馆目录，导入到内置运行位置",
                    onClick = if (busy) null else ({ folderPicker.launch(null) }),
                )
                RowDivider()
                ListRow(
                    title = "GitHub 下载",
                    subtitle = "获取官方 release 并准备本机依赖",
                    onClick = if (busy) null else ({
                        launchTask(manager.createGithubInstall(githubMirror, npmRegistry))
                    }),
                )
                RowDivider()
                ListRow(
                    title = "从电脑初始化",
                    subtitle = if (sourceGroups.isEmpty()) "连接电脑并接收完整酒馆目录后继续" else "选择已校验接收的酒馆目录",
                    onClick = if (busy) null else ({
                        if (sourceGroups.isEmpty()) {
                            node.start()
                            notice = "请在电脑上连接此设备并共享完整酒馆目录，接收完成后返回此页。"
                            onOpenDevices()
                        } else if (sourceGroups.size == 1) {
                            val group = sourceGroups.single()
                            val roots = manager.computerRoots(group)
                            when {
                                roots.isEmpty() -> notice = "接收内容中没有完整的酒馆实例。"
                                roots.size == 1 -> launchTask(manager.createComputerImport(group, roots.single()))
                                else -> {
                                    pendingComputerGroup = group
                                    computerRoots = roots
                                }
                            }
                        } else {
                            pendingComputerGroup = null
                            notice = "选择一组已校验的电脑接收内容。"
                        }
                    }),
                )
            }
            SectionHeader("随包版本")
            ListGroup {
                ListRow(
                    title = "准备随包酒馆",
                    subtitle = "使用 APK 内的固定版本，之后可从 GitHub 更新",
                    onClick = if (busy) null else ({
                        busy = true
                        status = "正在准备随包版本"
                        scope.launch {
                            try {
                                withContext(Dispatchers.IO) { EmbeddedHost.prepare(context) }
                                notice = "随包酒馆已准备，可以启动。"
                            } catch (error: Exception) {
                                notice = error.message ?: "准备失败，可重试。"
                            } finally { busy = false }
                        }
                    }),
                )
            }
        } else {
            SectionHeader("实例")
            ListGroup {
                ListRow(
                    title = "更新酒馆",
                    subtitle = if (instance?.source in AndroidSetupManager.UPDATEABLE_SOURCES) "检查本地改动并准备恢复点" else "当前实例暂不可更新",
                    onClick = if (busy || instance?.source !in AndroidSetupManager.UPDATEABLE_SOURCES) null else ({
                        launchTask(manager.createGithubUpdate(githubMirror, npmRegistry))
                    }),
                )
            }
        }

        SectionHeader("酒馆操作")
        ListGroup {
            ListRow(
                title = "启动酒馆",
                subtitle = "启动本机服务",
                onClick = if (busy || instance?.managed != true || instance?.httpReady == true) null else ({
                    busy = true
                    scope.launch {
                        try { withContext(Dispatchers.IO) { EmbeddedHost.start(context) } }
                        catch (error: Exception) { notice = error.message ?: "启动未完成，可重试。" }
                        finally { busy = false }
                    }
                }),
            )
            RowDivider()
            ListRow(
                title = "停止酒馆",
                onClick = if (busy || instance?.managed != true || instance?.state == "stopped") null else ({
                    busy = true
                    scope.launch {
                        try { withContext(Dispatchers.IO) { EmbeddedHost.stop(context) } }
                        catch (error: Exception) { notice = error.message ?: "停止未完成。" }
                        finally { busy = false }
                    }
                }),
            )
            RowDivider()
            ListRow(
                title = "打开酒馆",
                subtitle = if (instance?.httpReady == true) "在浏览器中打开本机服务" else "服务就绪后可打开",
                onClick = if (instance?.httpReady == true) ({
                    context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("http://127.0.0.1:${instance?.port ?: 18884}/")))
                }) else null,
            )
        }

        if (busy) {
            LinearProgressIndicator(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp))
            currentTask?.let { task ->
                SectionHeader("正在处理")
                ListGroup {
                    ListRow(title = task.detail, subtitle = task.stage)
                    RowDivider()
                    GlassTextButton(
                        text = "取消任务",
                        danger = true,
                        onClick = { manager.cancel(task.id); EmbeddedHost.cancelTool(context) },
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            }
        }
        if (notice.isNotEmpty()) {
            SectionHeader("设置状态")
            ListGroup { ListRow(title = notice) }
        }

        val recent = setupTasks.take(5)
        if (recent.isNotEmpty()) {
            SectionHeader("安装与更新")
            ListGroup {
                recent.forEachIndexed { index, task ->
                    if (index > 0) RowDivider()
                    val title = when (task.operation) {
                        "update" -> "酒馆更新"
                        "restore" -> "恢复酒馆版本"
                        else -> when (task.source) {
                            "github" -> "GitHub 安装"
                            "computer" -> "电脑目录导入"
                            "folder" -> "已有目录导入"
                            else -> "酒馆设置"
                        }
                    }
                    Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 10.dp)) {
                        Text(title, style = MaterialTheme.typography.titleSmall)
                        Text(task.detail, style = MaterialTheme.typography.bodySmall)
                        if (task.state == "needs_confirmation") {
                            GlassPrimaryButton(
                                text = "保存恢复点并继续更新",
                                enabled = !busy,
                                onClick = {
                                    manager.requestLocalChangeConfirmation(task.id)
                                    launchTask(manager.store.get(task.id) ?: task.copy(allowLocalChanges = true))
                                },
                                modifier = Modifier.fillMaxWidth().padding(top = 8.dp),
                            )
                        } else if (task.state in setOf("failed", "interrupted", "cancelled")) {
                            GlassSecondaryButton(
                                text = "继续此任务",
                                enabled = !busy,
                                onClick = {
                                    manager.resume(task.id, githubMirror, npmRegistry)?.let(::launchTask)
                                },
                                modifier = Modifier.fillMaxWidth().padding(top = 8.dp),
                            )
                        }
                        if (task.recoveryPath.isNotBlank()) {
                            GlassTextButton(
                                text = "恢复更新前版本",
                                enabled = !busy,
                                onClick = {
                                    scope.launch {
                                        busy = true
                                        try { manager.restoreRecovery(task.recoveryPath); notice = "已恢复更新前版本。" }
                                        catch (error: Exception) { notice = error.message ?: "恢复失败，当前文件已保留。" }
                                        finally { busy = false; setupTasks = manager.store.tasks() }
                                    }
                                },
                                modifier = Modifier.fillMaxWidth().padding(top = 4.dp),
                            )
                        }
                    }
                }
            }
        }

        if (runtimeTasks.isNotEmpty()) {
            SectionHeader("运行记录")
            ListGroup {
                runtimeTasks.takeLast(3).asReversed().forEachIndexed { index, task ->
                    if (index > 0) RowDivider()
                    ListRow(
                        title = when (task.operation) {
                            "tavern.prepare" -> "准备随包组件"
                            "tavern.start" -> "启动酒馆"
                            "tavern.stop" -> "停止酒馆"
                            "tavern.install" -> "初始化酒馆"
                            "material.write" -> "写入酒馆资料"
                            "material.recover" -> "核对资料写入"
                            "tavern.reload" -> "重新加载酒馆"
                            else -> "酒馆任务"
                        },
                        subtitle = task.detail.ifEmpty { task.state },
                    )
                }
            }
        }
    }

    if (showDownloadSettings) {
        AlertDialog(
            onDismissRequest = { showDownloadSettings = false },
            title = { Text("下载设置") },
            text = {
                Column {
                    OutlinedTextField(
                        value = githubMirror,
                        onValueChange = { githubMirror = it },
                        label = { Text("GitHub 镜像") },
                        placeholder = { Text("留空使用官方源") },
                        singleLine = true,
                    )
                    OutlinedTextField(
                        value = npmRegistry,
                        onValueChange = { npmRegistry = it },
                        label = { Text("npm 源") },
                        singleLine = true,
                        modifier = Modifier.padding(top = 8.dp),
                    )
                }
            },
            confirmButton = {
                TextButton(onClick = {
                    preferences.githubMirror = githubMirror
                    preferences.npmRegistry = npmRegistry
                    showDownloadSettings = false
                }) { Text("保存") }
            },
            dismissButton = { TextButton(onClick = { showDownloadSettings = false }) { Text("取消") } },
        )
    }

    if (pendingTree != null && candidates.size > 1) {
        AlertDialog(
            onDismissRequest = { pendingTree = null; candidates = emptyList() },
            title = { Text("选择酒馆目录") },
            text = {
                Column {
                    candidates.forEach { candidate ->
                        TextButton(onClick = {
                            val uri = pendingTree
                            pendingTree = null
                            candidates = emptyList()
                            if (uri != null) launchTask(manager.createSafImport(uri, candidate.relativePath))
                        }) {
                            Text(candidate.relativePath.ifEmpty { "所选目录" })
                        }
                    }
                }
            },
            confirmButton = {},
        )
    }

    if (sourceGroups.isNotEmpty() && pendingComputerGroup == null && notice == "选择一组已校验的电脑接收内容。") {
        AlertDialog(
            onDismissRequest = { notice = "" },
            title = { Text("选择电脑目录") },
            text = {
                Column {
                    sourceGroups.forEach { group ->
                        TextButton(onClick = {
                            pendingComputerGroup = group
                            computerRoots = manager.computerRoots(group)
                            notice = ""
                            if (computerRoots.size == 1) {
                                val task = manager.createComputerImport(group, computerRoots.single())
                                pendingComputerGroup = null
                                launchTask(task)
                            }
                        }) {
                            Text("${node.peerName(group.peerId)} · ${group.files.size} 项 · ${stsync.android.NativeInbox.formatBytes(group.totalBytes)}")
                        }
                    }
                }
            },
            confirmButton = {},
        )
    }

    if (pendingComputerGroup != null && computerRoots.size > 1) {
        val group = pendingComputerGroup!!
        AlertDialog(
            onDismissRequest = { pendingComputerGroup = null; computerRoots = emptyList() },
            title = { Text("选择酒馆实例") },
            text = {
                Column {
                    computerRoots.forEach { path ->
                        TextButton(onClick = {
                            pendingComputerGroup = null
                            computerRoots = emptyList()
                            launchTask(manager.createComputerImport(group, path))
                        }) { Text(path.ifEmpty { "共享目录根目录" }) }
                    }
                }
            },
            confirmButton = {},
        )
    }

}
