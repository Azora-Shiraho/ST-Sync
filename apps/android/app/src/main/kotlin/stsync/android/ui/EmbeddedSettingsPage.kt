package stsync.android.ui

import android.content.Intent
import android.net.Uri
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInHorizontally
import androidx.compose.animation.slideOutHorizontally
import androidx.compose.animation.togetherWith
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.tween
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.layout.heightIn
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
import androidx.compose.runtime.setValue
import androidx.compose.runtime.saveable.rememberSaveable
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
import stsync.android.EmbeddedHost
import stsync.android.NativeNode
import stsync.android.RuntimeInstance
import stsync.android.RuntimeStore
import stsync.android.RuntimeTask
import stsync.android.SetupTask
import stsync.android.setupSafStagingRequiresReimport

@Composable
fun EmbeddedSettingsPage(
    node: NativeNode,
    operations: TavernOperationModel,
    onOpenDevices: () -> Unit,
    onBack: (() -> Unit)? = null,
) {
    val activityContext = LocalContext.current
    val context = activityContext.applicationContext
    val scope = operations.scope
    val manager = remember(context) { AndroidSetupManager(context.applicationContext) }
    val preferences = remember(context) { AppPreferences(context) }
    var page by rememberSaveable { mutableStateOf("home") }
    var confirmDownload by remember { mutableStateOf(false) }
    val hasBundledTavern = remember(context) { EmbeddedHost.hasBundledTavern(context) }
    fun returnToParent() { page = if (page == "computer") "setup" else "home" }
    BackHandler(enabled = page != "home", onBack = ::returnToParent)
    var status by remember { mutableStateOf("正在检查") }
    var instance by remember { mutableStateOf<RuntimeInstance?>(null) }
    var runtimeTasks by remember { mutableStateOf(emptyList<RuntimeTask>()) }
    var setupTasks by remember { mutableStateOf(emptyList<SetupTask>()) }
    var sourceSwitchRecoveryNeeded by remember { mutableStateOf(false) }
    var showDownloadSettings by remember { mutableStateOf(false) }
    var githubMirror by remember { mutableStateOf(preferences.githubMirror) }
    var npmRegistry by remember { mutableStateOf(preferences.npmRegistry) }

    suspend fun refreshSetupHistory() {
        try {
            val latest = withContext(Dispatchers.IO) { manager.store.tasks() to manager.needsSourceSwitchRecovery() }
            setupTasks = latest.first
            sourceSwitchRecoveryNeeded = latest.second
        } catch (error: CancellationException) {
            throw error
        } catch (error: Exception) {
            sourceSwitchRecoveryNeeded = true
            operations.notice = error.message ?: "无法确认安装任务和恢复记录，原文件已保留。"
        }
    }

    fun launchTask(task: SetupTask) {
        if (operations.busy) return
        operations.activeTaskId = task.id
        operations.busy = true
        operations.notice = ""
        scope.launch {
            try {
                manager.run(task.id)
                val latest = manager.store.get(task.id)
                operations.notice = latest?.detail.orEmpty()
            } catch (error: CancellationException) {
                operations.notice = "任务已取消，已完成的文件仍保留。"
            } catch (error: Exception) {
                operations.notice = error.message ?: "任务未完成，可从最近任务继续。"
            } finally {
                operations.busy = false
                operations.activeTaskId = ""
                refreshSetupHistory()
                instance = withContext(Dispatchers.IO) { EmbeddedHost.snapshot(context) }
            }
        }
    }

    fun launchNewTask(create: () -> SetupTask) {
        if (operations.busy) return
        try { launchTask(create()) }
        catch (error: Exception) { operations.notice = error.message ?: "无法创建安装任务，原文件和记录已保留。" }
    }

    val folderPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        val replacingScan = operations.safSelection.scanning
        if (operations.busy && !replacingScan) return@rememberLauncherForActivityResult
        operations.safScanJob?.cancel()
        val selection = operations.safSelection.begin(uri)
        operations.safSelection = selection
        if (uri == null) {
            operations.safScanJob = null
            if (replacingScan) {
                operations.busy = false
                operations.notice = "目录检查已取消，请重新选择来源。"
            }
            return@rememberLauncherForActivityResult
        }
        val readAccess = Intent.FLAG_GRANT_READ_URI_PERMISSION
        runCatching { context.contentResolver.takePersistableUriPermission(uri, readAccess) }
        operations.busy = true
        operations.notice = "正在检查所选目录"
        operations.safScanJob = scope.launch {
            try {
                val found = manager.scanSaf(uri)
                if (operations.safSelection.generation == selection.generation) {
                    operations.safSelection = operations.safSelection.complete(selection.generation, found)
                    operations.notice = if (found.isEmpty()) "未找到完整的酒馆目录，请选择包含 server.js 和锁文件的目录。" else ""
                }
                // Selecting a source never starts an import without an explicit confirmation.
            } catch (error: CancellationException) {
                if (operations.safSelection.generation == selection.generation) {
                    operations.safSelection = operations.safSelection.fail(selection.generation)
                    operations.notice = "目录检查已取消，请重新选择来源。"
                }
                throw error
            } catch (error: Exception) {
                if (operations.safSelection.generation == selection.generation) {
                    operations.safSelection = operations.safSelection.fail(selection.generation)
                    operations.notice = error.message ?: "目录暂不可访问，请重新选择。"
                }
            } finally {
                if (operations.safSelection.generation == selection.generation) {
                    operations.busy = false
                    operations.safScanJob = null
                }
            }
        }
    }

    LaunchedEffect(Unit) {
        // Returning from another tab must not relabel live work as interrupted.
        if (!operations.recoveryChecked && !operations.busy) {
            try {
                withContext(Dispatchers.IO) { manager.store.recoverInterrupted() }
                operations.recoveryChecked = true
            } catch (error: CancellationException) {
                throw error
            } catch (error: Exception) {
                sourceSwitchRecoveryNeeded = true
                operations.notice = error.message ?: "无法确认安装任务和恢复记录，原文件已保留。"
            }
        }
        while (true) {
            val snapshot = withContext(Dispatchers.IO) { EmbeddedHost.snapshot(context) }
            instance = snapshot
            runtimeTasks = withContext(Dispatchers.IO) { RuntimeStore(context, "embedded").tasks() }
            refreshSetupHistory()
            if (!operations.busy) status = when (snapshot.state) {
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

    val currentTask = setupTasks.firstOrNull { it.id == operations.activeTaskId }
    val displaySource = when (instance?.source) {
        "github" -> "GitHub 下载"
        "computer" -> "电脑接收"
        "folder" -> "已有文件夹"
        "bundled" -> "随包版本"
        else -> ""
    }

    val reducedMotion = LocalReducedMotion.current
    AnimatedContent(
        targetState = page,
        transitionSpec = {
            fun depth(route: String) = when (route) { "home" -> 0; "computer" -> 2; else -> 1 }
            val direction = depth(targetState).compareTo(depth(initialState))
            val duration = if (reducedMotion) 0 else 180
            // Only deliberate navigation moves content. Status polling never changes
            // the target, and sibling pages fade without suggesting another depth.
            val enter = fadeIn(tween(duration)) + slideInHorizontally(
                tween(duration, easing = FastOutSlowInEasing),
            ) { width -> if (reducedMotion) 0 else direction * (width / 12) }
            val leave = fadeOut(tween(if (reducedMotion) 0 else 90)) + slideOutHorizontally(
                tween(duration, easing = FastOutSlowInEasing),
            ) { width -> if (reducedMotion) 0 else -direction * (width / 12) }
            (enter togetherWith leave).using(sizeTransform = null)
        },
        label = "tavern-page",
    ) { visiblePage ->
    GlassScaffold(
        title = when (visiblePage) {
            "setup" -> "添加酒馆"
            "computer" -> "从电脑初始化"
            "manage" -> "运行与更新"
            "history" -> "安装与运行记录"
            else -> "我的酒馆"
        },
        onBack = if (visiblePage == "home") onBack else (::returnToParent),
        actions = {
            if (visiblePage == "setup" || visiblePage == "manage") {
                GlassTextButton(text = "下载设置", onClick = { showDownloadSettings = true })
            }
        },
    ) {
        if (visiblePage == "home" || visiblePage == "manage") {
        SectionHeader("本机酒馆")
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

        }
        if (visiblePage == "home") {
            if (instance?.managed == true) {
                GlassPrimaryButton(
                    text = if (instance?.httpReady == true) "打开酒馆" else "管理本机酒馆",
                    enabled = !operations.busy,
                    onClick = {
                        if (instance?.httpReady == true) {
                            activityContext.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("http://127.0.0.1:${instance?.port ?: 18884}/")))
                        } else page = "manage"
                    },
                    modifier = Modifier.fillMaxWidth(),
                )
            } else {
                ListGroup {
                    ListRow(title = "开始使用", subtitle = "从网络获取或导入已有酒馆，原文件保留。电脑初始化的支持状态可在下一步查看。")
                }
                GlassPrimaryButton(text = "添加我的酒馆", enabled = instance != null && !operations.busy,
                    onClick = { page = "setup" }, modifier = Modifier.fillMaxWidth())
            }
            SectionHeader("管理")
            ListGroup {
                if (instance?.managed == true) {
                    ListRow(title = "运行与更新", subtitle = "启停服务、查看位置与更新版本",
                        onClick = { page = "manage" }, trailing = { TrailingChevron() })
                    RowDivider()
                }
                ListRow(title = "电脑与同步", subtitle = "连接设备、选择共享范围、接收后再确认导入",
                    onClick = onOpenDevices, trailing = { TrailingChevron() })
                RowDivider()
                ListRow(title = "安装与运行记录", subtitle = "查看进度、继续未完成任务或恢复版本",
                    onClick = { page = "history" }, trailing = { TrailingChevron() })
            }
        }

        if (visiblePage == "computer") {
            ComputerInitializationContent(node = node, onOpenDevices = onOpenDevices)
        }
        if (visiblePage == "setup" && instance?.managed == true) {
            ListGroup { ListRow(title = "酒馆已准备好", subtitle = "安装与资料保留在应用专属目录，现在可以启动服务。") }
            GlassPrimaryButton(text = "前往运行与更新", onClick = { page = "manage" }, modifier = Modifier.fillMaxWidth())
        }
        if (visiblePage == "setup" && instance?.managed != true) {
            SectionHeader("1 · 选择来源")
            ListGroup {
                ListRow(title = "来源与目标不同", subtitle = "网络下载、电脑接收和已有文件夹都是来源。当前运行目标固定为应用专属目录，不会把系统选择的文件夹作为安装目标。")
            }
            SectionHeader("推荐方式")
            ListGroup {
                ListRow(
                    title = "从网络获取",
                    subtitle = "下载酒馆源码与本机依赖，适合第一次使用",
                    onClick = if (operations.busy) null else ({ confirmDownload = true }),
                    trailing = { TrailingChevron() },
                )
                RowDivider()
                ListRow(
                    title = "从电脑初始化",
                    subtitle = "按实例与内容类别迁移，查看当前支持状态",
                    onClick = if (operations.busy) null else ({ page = "computer" }),
                    trailing = { TrailingChevron() },
                )
            }
            SectionHeader("已有文件")
            ListGroup {
                ListRow(title = "选择来源文件夹", subtitle = "读取已有酒馆并复制到应用专属目录；不改变原文件夹",
                    onClick = if (operations.busy) null else ({ folderPicker.launch(null) }), trailing = { TrailingChevron() })
            }
            SectionHeader("2 · 确认运行目标")
            ListGroup {
                ListRow(title = "应用专属运行副本", subtitle = "${context.filesDir.absolutePath}/embedded/tavern")
                RowDivider()
                ListRow(title = "资料单独保留", subtitle = "已有资料会保留在独立目录，导入完成后显示实际位置。外部文件夹仅用作读取来源，不会原位运行。")
                RowDivider()
                ListRow(title = "电脑接收说明", subtitle = "完整初始化需要专用实例传输流程，当前尚未启用。设备页的通用文件接收不能替代大实例初始化；源端清单限制也不等于手机暂存配额。")
            }
            if (hasBundledTavern) {
            SectionHeader("随包版本")
            ListGroup {
                ListRow(
                    title = "准备随包酒馆",
                    subtitle = "使用 APK 内的固定版本，之后可从 GitHub 更新",
                    onClick = if (operations.busy) null else ({
                        operations.busy = true
                        status = "正在准备随包版本"
                        scope.launch {
                            try {
                                withContext(Dispatchers.IO) { EmbeddedHost.prepare(context) }
                                operations.notice = "随包酒馆已准备，可以启动。"
                            } catch (error: Exception) {
                                operations.notice = error.message ?: "准备失败，可重试。"
                            } finally { operations.busy = false }
                        }
                    }),
                )
            }
            }
        }
        if (visiblePage == "manage" && instance?.managed == true) {
            SectionHeader("实例与位置")
            ListGroup {
                ListRow(title = "运行目录", subtitle = instance?.installPath?.ifBlank { "尚未建立" })
                RowDivider()
                ListRow(title = "资料目录", subtitle = instance?.dataRoot?.ifBlank { "尚未建立" })
            }
            SectionHeader("更新")
            ListGroup {
                ListRow(
                    title = "更新酒馆",
                    subtitle = if (instance?.source in AndroidSetupManager.UPDATEABLE_SOURCES) "检查本地改动并准备恢复点" else "当前实例暂不可更新",
                    onClick = if (operations.busy || instance?.source !in AndroidSetupManager.UPDATEABLE_SOURCES) null else ({
                        launchNewTask { manager.createGithubUpdate(githubMirror, npmRegistry) }
                    }),
                )
            }
        }

        if (visiblePage == "manage") {
        SectionHeader("酒馆操作")
        ListGroup {
            ListRow(
                title = "启动酒馆",
                subtitle = "启动本机服务",
                onClick = if (operations.busy || instance?.managed != true || instance?.httpReady == true) null else ({
                    operations.busy = true
                    scope.launch {
                        try { withContext(Dispatchers.IO) { EmbeddedHost.start(context) } }
                        catch (error: Exception) { operations.notice = error.message ?: "启动未完成，可重试。" }
                        finally { operations.busy = false }
                    }
                }),
            )
            RowDivider()
            ListRow(
                title = "停止酒馆",
                onClick = if (operations.busy || instance?.managed != true || instance?.state == "stopped") null else ({
                    operations.busy = true
                    scope.launch {
                        try { withContext(Dispatchers.IO) { EmbeddedHost.stop(context) } }
                        catch (error: Exception) { operations.notice = error.message ?: "停止未完成。" }
                        finally { operations.busy = false }
                    }
                }),
            )
            RowDivider()
            ListRow(
                title = "打开酒馆",
                subtitle = if (instance?.httpReady == true) "在浏览器中打开本机服务" else "服务就绪后可打开",
                onClick = if (instance?.httpReady == true) ({
                    activityContext.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("http://127.0.0.1:${instance?.port ?: 18884}/")))
                }) else null,
            )
        }

        }
        if (operations.busy) {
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
        if (operations.notice.isNotEmpty()) {
            SectionHeader("设置状态")
            ListGroup { ListRow(title = operations.notice) }
        }

        if (visiblePage == "history" && instance?.managed == true) {
            GlassSecondaryButton(text = "前往运行与更新", onClick = { page = "manage" }, modifier = Modifier.fillMaxWidth())
        }
        if (visiblePage == "history" && sourceSwitchRecoveryNeeded) {
            ListGroup {
                ListRow(title = "上次版本切换记录待核对", subtitle = "先停止酒馆并核对记录：未完成事务回滚，已完成事务保留当前版本。不会采用未核验暂存；原资料和导入副本保留。")
            }
            GlassPrimaryButton(
                text = "仅核对并恢复切换",
                enabled = !operations.busy,
                onClick = { launchNewTask { manager.createSourceSwitchRecovery() } },
                modifier = Modifier.fillMaxWidth(),
            )
        }
        val recent = setupTasks.take(5)
        val olderSafReimportNeeded = setupTasks.drop(5).any { task ->
            task.source == "folder" && task.state in setOf("failed", "interrupted", "cancelled") &&
                setupSafStagingRequiresReimport(task.stagingPath, task.safEnumerationVersion)
        }
        if (visiblePage == "history" && olderSafReimportNeeded) {
            GlassSecondaryButton(
                text = "重新选择旧导入的来源",
                enabled = !operations.busy && !sourceSwitchRecoveryNeeded,
                onClick = { folderPicker.launch(null) },
                modifier = Modifier.fillMaxWidth(),
            )
        }
        if (visiblePage == "history" && recent.isNotEmpty()) {
            SectionHeader("安装与更新")
            ListGroup {
                recent.forEachIndexed { index, task ->
                    if (index > 0) RowDivider()
                    val title = when (task.operation) {
                        "update" -> "酒馆更新"
                        "restore" -> "恢复酒馆版本"
                        "recover_pending" -> "恢复未完成切换"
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
                                enabled = !operations.busy,
                                onClick = {
                                    launchNewTask {
                                        manager.requestLocalChangeConfirmation(task.id)
                                        requireNotNull(manager.store.get(task.id)) { "任务记录已失效，原文件已保留" }
                                    }
                                },
                                modifier = Modifier.fillMaxWidth().padding(top = 8.dp),
                            )
                        } else if (task.state in setOf("failed", "interrupted", "cancelled")) {
                            val requiresSafReimport = task.source == "folder" &&
                                setupSafStagingRequiresReimport(task.stagingPath, task.safEnumerationVersion)
                            GlassSecondaryButton(
                                text = if (requiresSafReimport) "重新选择来源并导入" else "继续此任务",
                                enabled = !operations.busy && (!requiresSafReimport || !sourceSwitchRecoveryNeeded),
                                onClick = {
                                    if (requiresSafReimport) folderPicker.launch(null)
                                    else launchNewTask { requireNotNull(manager.resume(task.id, githubMirror, npmRegistry)) { "任务记录已失效，原文件已保留" } }
                                },
                                modifier = Modifier.fillMaxWidth().padding(top = 8.dp),
                            )
                            if (requiresSafReimport && sourceSwitchRecoveryNeeded) {
                                Text("请先恢复未完成的切换，再重新选择来源。", style = MaterialTheme.typography.bodySmall)
                            }
                        }
                        if (task.recoveryPath.isNotBlank()) {
                            GlassTextButton(
                                text = "恢复更新前版本",
                                enabled = !operations.busy,
                                onClick = {
                                    scope.launch {
                                        operations.busy = true
                                        try { manager.restoreRecovery(task.recoveryPath); operations.notice = "已恢复更新前版本。" }
                                        catch (error: Exception) { operations.notice = error.message ?: "恢复失败，当前文件已保留。" }
                                        finally { operations.busy = false; refreshSetupHistory() }
                                    }
                                },
                                modifier = Modifier.fillMaxWidth().padding(top = 4.dp),
                            )
                        }
                    }
                }
            }
        }

        if (visiblePage == "history") {
            BootstrapJobsSection(node)
        }
        if (visiblePage == "history" && recent.isEmpty() && runtimeTasks.isEmpty()) {
            ListGroup { EmptyState("还没有安装或运行记录。添加酒馆后，任务进度和恢复操作会显示在这里。") }
        }
        if (visiblePage == "history" && runtimeTasks.isNotEmpty()) {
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

    }
    if (confirmDownload) {
        AlertDialog(
            onDismissRequest = { confirmDownload = false },
            title = { Text("从网络获取酒馆") },
            text = { Text("将下载酒馆源码与依赖并准备应用专属运行副本。下载需要网络与可用空间；可在下载设置中选择镜像。任务记录会保留失败或中断后的继续入口。") },
            confirmButton = { TextButton(onClick = {
                confirmDownload = false
                launchNewTask { manager.createGithubInstall(githubMirror, npmRegistry) }
                page = "history"
            }) { Text("开始下载") } },
            dismissButton = { TextButton(onClick = { confirmDownload = false }) { Text("取消") } },
        )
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

    val selection = operations.safSelection
    if (!operations.busy && !selection.scanning && selection.tree != null && selection.candidates.isNotEmpty()) {
        AlertDialog(
            onDismissRequest = { operations.safSelection = operations.safSelection.clear(selection.generation) },
            title = { Text("确认导入来源") },
            text = {
                Column(Modifier.heightIn(max = 360.dp).verticalScroll(rememberScrollState())) {
                    Text("所选文件夹是来源，将复制到应用专属目录。原文件保留；点击下方目录开始导入。")
                    if (instance?.managed == true) {
                        Text("将停止当前酒馆、保留源码恢复点，并启用新导入的应用专属副本；已有用户资料保留。")
                    }
                    selection.candidates.forEach { candidate ->
                        TextButton(onClick = {
                            val uri = operations.safSelection.confirmedTree(selection.generation, candidate)
                            if (!operations.busy && uri != null) {
                                operations.safSelection = operations.safSelection.clear(selection.generation)
                                launchNewTask { manager.createSafImport(uri, candidate.relativePath) }
                                page = "history"
                            }
                        }) {
                            Text(candidate.relativePath.ifEmpty { "所选目录" })
                        }
                    }
                }
            },
            confirmButton = {},
        )
    }

}
