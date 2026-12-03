package stsync.android.ui

import android.content.Intent
import android.net.Uri
import androidx.activity.compose.BackHandler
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
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.SideEffect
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
import stsync.android.RuntimeTask
import stsync.android.SetupTask
import stsync.android.setupSafStagingRequiresReimport

@Composable
fun EmbeddedSettingsPage(
    node: NativeNode,
    operations: TavernOperationModel,
    onOpenDevices: () -> Unit,
    onBack: (() -> Unit)? = null,
    onWizardVisibilityChanged: (Boolean) -> Unit = {},
    initialPage: String = "home",
) {
    val activityContext = LocalContext.current
    val context = activityContext.applicationContext
    val scope = operations.scope
    val manager = remember(context) { AndroidSetupManager(context.applicationContext) }
    val access = LocalEmbeddedSetupAccess.current ?: remember(context, manager) { EmbeddedSetupAccess(context, manager) }
    val preferences = remember(context) { AppPreferences(context) }
    var page by rememberSaveable(initialPage) { mutableStateOf(initialPage) }
    SideEffect { onWizardVisibilityChanged(initialPage == "home" && page != "home") }
    DisposableEffect(Unit) { onDispose { onWizardVisibilityChanged(false) } }
    var setupFlow by rememberSaveable(stateSaver = FirstSetupState.Saver) { mutableStateOf(FirstSetupState()) }
    val hasBundledTavern = remember(context) { EmbeddedHost.hasBundledTavern(context) }
    fun returnToParent() {
        if (page == initialPage && onBack != null) {
            onBack()
            return
        }
        if (page == "setup" && setupFlow.step == FirstSetupStep.Confirm) {
            val scanning = operations.safSelection.scanning
            operations.safScanJob?.cancel()
            operations.safScanJob = null
            operations.safSelection = operations.safSelection.clear()
            if (scanning) operations.busy = false
            operations.notice = ""
            setupFlow = FirstSetupState()
        } else page = "home"
    }
    BackHandler(enabled = page != initialPage, onBack = ::returnToParent)
    var status by remember { mutableStateOf("正在检查") }
    var instance by remember { mutableStateOf<RuntimeInstance?>(null) }
    var runtimeTasks by remember { mutableStateOf(emptyList<RuntimeTask>()) }
    var setupTasks by remember { mutableStateOf(emptyList<SetupTask>()) }
    var sourceSwitchRecoveryNeeded by remember { mutableStateOf(false) }
    var setupHistoryLoaded by remember { mutableStateOf(false) }
    var sourceReadPermissionValid by remember { mutableStateOf<Boolean?>(null) }
    var observationError by remember { mutableStateOf("") }
    var showDownloadSettings by rememberSaveable { mutableStateOf(false) }
    var githubMirror by rememberSaveable { mutableStateOf(preferences.githubMirror) }
    var npmRegistry by rememberSaveable { mutableStateOf(preferences.npmRegistry) }
    var downloadMirrorDraft by rememberSaveable { mutableStateOf("") }
    var dependencyRegistryDraft by rememberSaveable { mutableStateOf("") }
    fun openDownloadSettings() {
        downloadMirrorDraft = githubMirror
        dependencyRegistryDraft = npmRegistry
        showDownloadSettings = true
    }

    suspend fun refreshSetupHistory() {
        if (operations.recoveryChecking) return
        val generation = operations.recoveryGeneration
        try {
            val latest = withContext(Dispatchers.IO) { access.readHistory() }
            if (generation != operations.recoveryGeneration || operations.recoveryChecking) return
            setupTasks = latest.first
            sourceSwitchRecoveryNeeded = latest.second
            setupHistoryLoaded = true
        } catch (error: CancellationException) {
            throw error
        } catch (error: Exception) {
            if (generation != operations.recoveryGeneration || operations.recoveryChecking) return
            setupHistoryLoaded = false
            sourceSwitchRecoveryNeeded = true
            operations.notice = error.message ?: "无法读取安装记录，请重试。"
        }
    }

    fun launchTask(task: SetupTask) {
        if (operations.busy || !operations.recoveryChecked) return
        setupTasks = listOf(task) + setupTasks.filterNot { it.id == task.id }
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
                try {
                    instance = withContext(Dispatchers.IO) { access.readInstance() }
                } catch (error: CancellationException) {
                    throw error
                } catch (error: Exception) {
                    setupHistoryLoaded = false
                    observationError = error.message?.takeIf { it.isNotBlank() }
                        ?: "任务已结束，但本机实例暂不可读取；原文件和任务记录保留。"
                }
            }
        }
    }

    fun launchNewTask(create: () -> SetupTask): String? {
        if (operations.busy || !operations.recoveryChecked) return null
        return try { create().also { launchTask(it) }.id }
        catch (error: Exception) {
            operations.notice = error.message ?: "无法创建安装任务，请重试。"
            null
        }
    }

    val folderPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        val replacingScan = operations.safSelection.scanning
        if (!operations.recoveryChecked) {
            operations.notice = "请先核对安装记录，再重新选择来源文件夹。"
            return@rememberLauncherForActivityResult
        }
        if (operations.busy && !replacingScan) return@rememberLauncherForActivityResult
        operations.safScanJob?.cancel()
        val selection = operations.safSelection.begin(uri)
        operations.safSelection = selection
        if (uri == null) {
            operations.safScanJob = null
            if (replacingScan) operations.busy = false
            operations.notice = "未选择来源文件夹。可以重新选择，或返回改用网络获取。"
            return@rememberLauncherForActivityResult
        }
        try {
            access.persistReadPermission(uri)
        } catch (error: Exception) {
            operations.safSelection = operations.safSelection.fail(selection.generation)
            operations.safScanJob = null
            if (replacingScan) operations.busy = false
            operations.notice = "无法保留来源文件夹的读取授权，未开始导入。请重新选择。${error.message?.let { "\n$it" }.orEmpty()}"
            return@rememberLauncherForActivityResult
        }
        operations.busy = true
        operations.notice = "正在检查所选目录"
        operations.safScanJob = scope.launch {
            try {
                val found = access.scanSaf(uri)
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

    fun openFolderSource() {
        if (!operations.recoveryChecked || (operations.busy && !operations.safSelection.scanning)) return
        val scanning = operations.safSelection.scanning
        operations.safScanJob?.cancel()
        operations.safScanJob = null
        operations.safSelection = operations.safSelection.clear()
        if (scanning) operations.busy = false
        operations.notice = ""
        setupFlow = setupFlow.choose(FirstSetupSource.Folder)
        page = "setup"
        folderPicker.launch(null)
    }

    fun retryStartupRecovery() {
        // Claim the same operation gate synchronously; a second tap or other page
        // must not create live work while old active records are being recovered.
        if (operations.busy || operations.recoveryChecking) return
        operations.busy = true
        operations.recoveryGeneration++
        operations.recoveryChecking = true
        operations.recoveryError = ""
        operations.recoveryChecked = false
        setupHistoryLoaded = false
        scope.launch {
            try {
                val recovered = withContext(Dispatchers.IO) {
                    access.recoverInterrupted()
                    access.observe() to access.readHistory()
                }
                instance = recovered.first.instance
                runtimeTasks = recovered.first.runtimeTasks
                sourceReadPermissionValid = recovered.first.sourceReadPermission
                setupTasks = recovered.second.first
                sourceSwitchRecoveryNeeded = recovered.second.second
                setupHistoryLoaded = true
                operations.recoveryChecked = true
            } catch (error: CancellationException) {
                operations.recoveryError = "安装记录核对已中断，原文件保留。请重试。"
                throw error
            } catch (error: Exception) {
                operations.recoveryError = error.message?.takeIf { it.isNotBlank() } ?: "无法读取安装记录。"
            } finally {
                operations.recoveryGeneration++
                operations.recoveryChecking = false
                operations.busy = false
            }
        }
    }

    LaunchedEffect(operations.busy) {
        // Initial work waits for an idle operation gate. Failure is retried only
        // through the visible action, never by the ordinary observation poll.
        if (!operations.busy && !operations.recoveryChecked && operations.recoveryError.isBlank()) {
            retryStartupRecovery()
        }
    }
    LaunchedEffect(Unit) {
        while (true) {
            if (!operations.recoveryChecking) {
                val generation = operations.recoveryGeneration
                try {
                    val observed = withContext(Dispatchers.IO) { access.observe() }
                    if (generation == operations.recoveryGeneration && !operations.recoveryChecking) {
                        observationError = ""
                        instance = observed.instance
                        runtimeTasks = observed.runtimeTasks
                        sourceReadPermissionValid = observed.sourceReadPermission
                        refreshSetupHistory()
                        if (!operations.busy) status = when (observed.instance.state) {
                            "ready" -> "正在运行"
                            "stopped" -> if (observed.instance.managed) "已停止" else "尚未设置"
                            "not_prepared" -> "尚未准备"
                            "stopping" -> "正在停止"
                            "starting" -> "正在启动"
                            else -> "需要恢复检查"
                        }
                    }
                } catch (error: CancellationException) {
                    throw error
                } catch (error: Exception) {
                    if (generation == operations.recoveryGeneration && !operations.recoveryChecking) {
                        setupHistoryLoaded = false
                        observationError = error.message?.takeIf { it.isNotBlank() }
                            ?: "无法读取本机实例，原文件和任务保留。"
                    }
                }
            }
            delay(1000)
        }
    }

    val displayNotice = observationError.ifBlank { operations.notice }
    val currentTask = setupTasks.firstOrNull { it.id == operations.activeTaskId }
    val displaySource = when (instance?.source) {
        "github" -> "GitHub 下载"
        "computer" -> "电脑接收"
        "folder" -> "已有文件夹"
        "bundled" -> "随包版本"
        else -> ""
    }

    val pageStateHolder = androidx.compose.runtime.saveable.rememberSaveableStateHolder()
    val setupTask = setupTasks.firstOrNull { it.id == setupFlow.taskId }
    val route = if (page == "setup") "setup:${setupFlow.step.name}" else page
    NavigationMotion(NavigationLocation("tavern", route, when {
        page == "home" -> 0
        page == "computer" -> 2
        page == "setup" -> setupFlow.step.ordinal + 1
        else -> 1
    })) {
    val visiblePage = page
    pageStateHolder.SaveableStateProvider(visiblePage) {
    if (visiblePage == "setup") {
        val selection = operations.safSelection
        FirstSetupPage(
            state = setupFlow,
            busy = operations.busy,
            scanning = selection.scanning,
            candidates = selection.candidates.map { it.relativePath },
            selectionGeneration = selection.generation,
            progress = setupTask?.let { FirstSetupProgress(it.state, it.stage, it.detail, it.cancelRequested) },
            recoveryNeeded = sourceSwitchRecoveryNeeded,
            contextReady = instance != null && setupHistoryLoaded && operations.recoveryChecked,
            notice = displayNotice,
            installPath = instance?.installPath?.takeIf { it.isNotBlank() } ?: "${context.filesDir.absolutePath}/embedded/tavern",
            replacingInstance = instance?.managed == true,
            downloadSource = githubMirror.ifBlank { "GitHub 官方源（应用已验证的版本）" },
            dependencySource = npmRegistry.ifBlank { "npm 官方源" },
            onStateChange = { setupFlow = it; operations.notice = "" },
            onChooseFolder = ::openFolderSource,
            onStart = {
                val currentSelection = operations.safSelection
                if (setupFlow.canStart(operations.busy, sourceSwitchRecoveryNeeded,
                        currentSelection.generation, currentSelection.candidates.map { it.relativePath },
                        instance != null && setupHistoryLoaded && operations.recoveryChecked)) {
                    val id = if (setupFlow.source == FirstSetupSource.Network) {
                        launchNewTask { manager.createGithubInstall(githubMirror, npmRegistry) }
                    } else {
                        val candidate = currentSelection.candidates.singleOrNull { it.relativePath == setupFlow.candidatePath }
                        val uri = candidate?.let { currentSelection.confirmedTree(setupFlow.candidateGeneration, it) }
                        if (candidate != null && uri != null && runCatching { access.hasPersistedReadPermission(uri) }.getOrDefault(false)) {
                            launchNewTask { manager.createSafImport(uri, candidate.relativePath) }?.also {
                                operations.safSelection = operations.safSelection.clear(currentSelection.generation)
                            }
                        } else {
                            operations.safSelection = operations.safSelection.clear(currentSelection.generation)
                            operations.notice = "来源文件夹读取授权已失效或无法核对，未开始导入。请重新选择来源。"
                            null
                        }
                    }
                    if (id != null) setupFlow = setupFlow.copy(step = FirstSetupStep.Progress, taskId = id)
                }
            },
            onCancel = {
                val task = setupTask
                if (task != null && operations.activeTaskId == task.id && operations.busy && !task.cancelRequested) {
                    try {
                        manager.cancel(task.id)
                        EmbeddedHost.cancelTool(context)
                        setupTasks = setupTasks.map { if (it.id == task.id) it.copy(cancelRequested = true, detail = "正在取消") else it }
                    } catch (error: Exception) {
                        operations.notice = error.message ?: "取消请求未确认，请检查安装记录。"
                    }
                }
            },
            onBack = ::returnToParent,
            onHistory = { page = "history" },
            onManage = { page = "manage" },
            onDownloadSettings = ::openDownloadSettings,
            onComputerInfo = { page = "computer" },
            contextRecovery = {
                if (!operations.recoveryChecked) StartupRecoveryNotice(operations, ::retryStartupRecovery)
                else SectionCaption("正在读取本机实例与安装记录，完成前不会创建任务。")
            },
        )
    } else {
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
                GlassTextButton(text = "下载设置", onClick = ::openDownloadSettings)
            }
        },
    ) {
        StartupRecoveryNotice(operations, ::retryStartupRecovery)
        if (visiblePage == "manage") {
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
                ListRow(title = "文件访问", subtitle = when (sourceReadPermissionValid) {
                    true -> "来源文件夹读取授权有效；运行使用应用专属副本"
                    false -> "来源文件夹读取授权已失效；已有运行副本保留，重新导入前需重新授权"
                    null -> "来源文件夹读取授权尚未核实；已有运行副本保留"
                })
            }
        }

        }
        if (visiblePage == "home") {
            val isManaged = instance?.managed == true
            val isRunning = instance?.httpReady == true
            val liveBootstrap by node.bootstrap.stateFlow.collectAsState()
            val bootstrapBusy = liveBootstrap.phase in setOf("preparing", "indexing", "receiving", "verifying")
            val installInProgress = operations.busy || bootstrapBusy || currentTask != null
            if (!isManaged) {
                val readyForSetup = !installInProgress && instance != null && operations.recoveryChecked
                SetupChoice(
                    title = "从电脑迁移",
                    description = "",
                    glyph = SetupGlyph.Sync,
                    enabled = readyForSetup || bootstrapBusy,
                    onClick = { operations.notice = ""; page = "computer" },
                    recommended = true,
                )
                SetupChoice(
                    title = "在线下载",
                    description = "",
                    glyph = SetupGlyph.Download,
                    enabled = readyForSetup,
                    onClick = {
                        setupFlow = FirstSetupState().choose(FirstSetupSource.Network)
                        operations.notice = ""
                        page = "setup"
                    },
                )
                SetupChoice(
                    title = "导入本地目录",
                    description = "",
                    glyph = SetupGlyph.Folder,
                    enabled = readyForSetup,
                    onClick = {
                        setupFlow = FirstSetupState().choose(FirstSetupSource.Folder)
                        operations.notice = ""
                        page = "setup"
                        folderPicker.launch(null)
                    },
                )
            } else {
                var pendingTransition by remember { mutableStateOf<String?>(null) }
                LaunchedEffect(instance?.state) {
                    val cur = instance?.state
                    if ((pendingTransition == "starting" && cur in setOf("ready", "waiting_recovery")) ||
                        (pendingTransition == "stopping" && cur == "stopped")) {
                        pendingTransition = null
                    }
                }
                LaunchedEffect(pendingTransition) {
                    val target = pendingTransition ?: return@LaunchedEffect
                    repeat(60) {
                        kotlinx.coroutines.delay(350L)
                        val snap = runCatching { withContext(Dispatchers.IO) { EmbeddedHost.snapshot(context) } }.getOrNull()
                        if (snap != null) {
                            instance = snap
                            if ((target == "starting" && snap.state in setOf("ready", "waiting_recovery")) ||
                                (target == "stopping" && snap.state == "stopped")) {
                                pendingTransition = null
                                return@LaunchedEffect
                            }
                        }
                    }
                    pendingTransition = null
                }
                val isStarting = instance?.state == "starting" || pendingTransition == "starting"
                val isStopping = instance?.state == "stopping" || pendingTransition == "stopping"
                val isTransitioning = isStarting || isStopping || operations.busy
                TavernHomeSummary(
                    status = when {
                        isStopping -> "正在停止酒馆"
                        isStarting -> "正在启动酒馆"
                        isRunning -> "酒馆运行中"
                        else -> status
                    },
                    managed = true,
                    running = isRunning && !isStopping,
                    transitioning = isTransitioning,
                    version = instance?.version.orEmpty(),
                    source = displaySource,
                    port = instance?.port ?: 18884,
                    action = when {
                        isStopping -> "正在停止…"
                        isStarting -> "正在启动…"
                        isRunning -> "打开酒馆"
                        else -> "启动酒馆"
                    },
                    enabled = !isTransitioning,
                    onAction = {
                        if (isRunning) {
                            activityContext.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("http://127.0.0.1:${instance?.port ?: 18884}/")))
                        } else {
                            pendingTransition = "starting"
                            operations.busy = true
                            scope.launch {
                                try { withContext(Dispatchers.IO) { EmbeddedHost.start(context) } }
                                catch (error: Exception) {
                                    pendingTransition = null
                                    operations.notice = error.message ?: "启动未完成，可重试。"
                                }
                                finally { operations.busy = false }
                            }
                        }
                    },
                    secondaryAction = if (isRunning || isStopping) (if (isStopping) "停止中…" else "停止") else null,
                    secondaryEnabled = !isTransitioning,
                    onSecondaryAction = if (isRunning || isStopping) ({
                        pendingTransition = "stopping"
                        operations.busy = true
                        scope.launch {
                            try { withContext(Dispatchers.IO) { EmbeddedHost.stop(context) } }
                            catch (error: Exception) {
                                pendingTransition = null
                                operations.notice = error.message ?: "停止未完成。"
                            }
                            finally { operations.busy = false }
                        }
                    }) else null,
                )
                if (instance?.accessUri?.isNotBlank() == true && sourceReadPermissionValid != true) {
                    SetupNotice("来源授权已失效", "请重新选择来源文件夹。", warning = true)
                }
                ListGroup {
                    ListRow(
                        title = "版本更新与目录",
                        onClick = { page = "manage" },
                        trailing = { TrailingChevron() },
                    )
                }
            }
            if (setupFlow.taskId.isNotEmpty()) {
                GlassSecondaryButton(text = "查看本次安装进度与结果", onClick = {
                    setupFlow = setupFlow.copy(step = FirstSetupStep.Progress)
                    page = "setup"
                }, modifier = Modifier.fillMaxWidth())
            }
        }

        if (visiblePage == "computer") {
            val computerSource by node.bootstrapSource.collectAsState()
            ComputerInitializationContent(
                node = node, source = computerSource, onRefreshSource = { node.refreshBootstrapSource() },
                onOpenDevices = onOpenDevices,
                canImport = !operations.busy && operations.recoveryChecked && !sourceSwitchRecoveryNeeded,
                currentInstancePresent = instance?.managed == true,
                onImport = { jobId, replaceConfirmed, keepRecoveryPoint ->
                    if (!operations.busy && operations.recoveryChecked && !sourceSwitchRecoveryNeeded) {
                        operations.busy = true
                        operations.notice = "正在准备导入到手机酒馆"
                        scope.launch {
                            try {
                                val task = manager.createBootstrapImport(jobId, replaceConfirmed, keepRecoveryPoint)
                                operations.busy = false
                                setupFlow = FirstSetupState(step = FirstSetupStep.Progress, taskId = task.id)
                                page = "setup"
                                launchTask(task)
                            } catch (error: CancellationException) {
                                operations.busy = false
                                operations.notice = "导入已取消，已接收的文件仍保留。"
                                throw error
                            } catch (error: Exception) {
                                operations.busy = false
                                operations.notice = error.message ?: "无法导入手机酒馆，原实例保持不变。"
                            }
                        }
                    }
                },
            )
            if (operations.notice.isNotBlank()) SetupNotice("准备情况", operations.notice)
        }
        if (visiblePage == "home" && instance?.managed != true) {
            if (hasBundledTavern) {
            SetupDetails("其他安装方式 · 随包版本") {
            ListGroup {
                ListRow(
                    title = "准备随包酒馆",
                    subtitle = "使用 APK 内的固定版本，之后可从 GitHub 更新",
                    onClick = if (operations.busy || !operations.recoveryChecked) null else ({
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
        }
        if (visiblePage == "manage" && instance?.managed == true) {
            SectionHeader("版本与来源")
            ListGroup {
                ListRow(
                    title = "更新酒馆",
                    subtitle = if (instance?.source in AndroidSetupManager.UPDATEABLE_SOURCES) "检查并更新版本" else "当前来源暂不支持在线更新",
                    onClick = if (operations.busy || !operations.recoveryChecked || instance?.source !in AndroidSetupManager.UPDATEABLE_SOURCES) null else ({
                        launchNewTask { manager.createGithubUpdate(githubMirror, npmRegistry) }
                    }),
                    trailing = { TrailingChevron() },
                )
                RowDivider()
                ListRow(
                    title = "更换酒馆来源",
                    onClick = if (operations.busy || !operations.recoveryChecked || !setupHistoryLoaded || sourceSwitchRecoveryNeeded) null else ({
                        if (!operations.busy && operations.recoveryChecked && setupHistoryLoaded && !sourceSwitchRecoveryNeeded) {
                            setupFlow = FirstSetupState()
                            operations.notice = ""
                            page = "setup"
                        }
                    }),
                    trailing = { TrailingChevron() },
                )
            }
            SectionHeader("目录位置")
            ListGroup {
                ListRow(title = "运行目录", subtitle = instance?.installPath?.ifBlank { "尚未建立" })
                RowDivider()
                ListRow(title = "资料目录", subtitle = instance?.dataRoot?.ifBlank { "尚未建立" })
            }
        }
        if (operations.busy && !operations.recoveryChecking) {
            LinearProgressIndicator(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp))
            currentTask?.let { task ->
                SectionHeader("正在处理")
                ListGroup {
                    ListRow(
                        title = firstSetupStageLabel(task.stage),
                        subtitle = friendlySetupDetail(task.detail).ifEmpty { null },
                    )
                    RowDivider()
                    ListRow(
                        title = "取消任务",
                        danger = true,
                        onClick = { manager.cancel(task.id); EmbeddedHost.cancelTool(context) },
                    )
                }
            }
        }
        if (displayNotice.isNotEmpty()) {
            SetupNotice("状态", displayNotice)
        }

        if (visiblePage == "history" && sourceSwitchRecoveryNeeded) {
            SetupNotice("上次版本切换待核对", "将先核对记录并恢复，原资料保持不变。", warning = true)
            GlassPrimaryButton(
                text = "核对并恢复切换",
                enabled = !operations.busy && operations.recoveryChecked,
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
                text = "重新选择旧导入来源",
                enabled = !operations.busy && operations.recoveryChecked && !sourceSwitchRecoveryNeeded,
                onClick = ::openFolderSource,
                modifier = Modifier.fillMaxWidth(),
            )
        }
        if (visiblePage == "history" && recent.isEmpty()) {
            ListGroup {
                EmptyState("暂无安装与恢复记录。")
            }
        }
        if (visiblePage == "history" && recent.isNotEmpty()) {
            SectionHeader("安装与更新")
            recent.forEach { task ->
                val title = when (task.operation) {
                    "update" -> "酒馆更新"
                    "restore" -> "恢复版本"
                    "recover_pending" -> "恢复未完成切换"
                    else -> when (task.source) {
                        "github" -> "在线安装"
                        "computer", "computer_bootstrap" -> "电脑迁移"
                        "folder" -> "目录导入"
                        else -> "酒馆安装"
                    }
                }
                val timeText = task.updatedAt.take(16).replace('T', ' ')
                val detailText = buildString {
                    val clean = friendlySetupDetail(task.detail)
                    if (clean.isNotBlank()) append(clean)
                    if (timeText.isNotBlank()) {
                        if (isNotEmpty()) append("\n")
                        append(timeText)
                    }
                }.ifBlank { null }
                ListGroup {
                    ListRow(
                        title = title,
                        subtitle = detailText,
                        danger = task.state == "failed",
                        trailing = { StateChip(taskStateLabel(task.state), taskStateTone(task.state)) },
                    )
                    if (task.state == "needs_confirmation") {
                        RowDivider()
                        ListRow(
                            title = "保存恢复点并继续更新",
                            onClick = if (!operations.busy && operations.recoveryChecked) ({
                                launchNewTask {
                                    manager.requestLocalChangeConfirmation(task.id)
                                    requireNotNull(manager.store.get(task.id)) { "任务记录已失效，请重新开始" }
                                }
                            }) else null,
                            trailing = { TrailingChevron() },
                        )
                    } else if (task.state in setOf("failed", "interrupted", "cancelled")) {
                        val requiresSafReimport = task.source == "folder" &&
                            setupSafStagingRequiresReimport(task.stagingPath, task.safEnumerationVersion)
                        RowDivider()
                        ListRow(
                            title = if (requiresSafReimport) "重新选择来源" else "重试此任务",
                            onClick = if (!operations.busy && operations.recoveryChecked && (!requiresSafReimport || !sourceSwitchRecoveryNeeded)) ({
                                if (requiresSafReimport) openFolderSource()
                                else launchNewTask { requireNotNull(manager.resume(task.id, githubMirror, npmRegistry)) { "任务记录已失效，请重新开始" } }
                            }) else null,
                            trailing = { TrailingChevron() },
                        )
                    }
                    if (task.recoveryPath.isNotBlank()) {
                        RowDivider()
                        ListRow(
                            title = "恢复更新前版本",
                            onClick = if (!operations.busy && operations.recoveryChecked) ({
                                operations.busy = true
                                scope.launch {
                                    try { manager.restoreRecovery(task.recoveryPath); operations.notice = "已恢复更新前版本。" }
                                    catch (error: Exception) { operations.notice = error.message ?: "恢复失败，请重试。" }
                                    finally { operations.busy = false; refreshSetupHistory() }
                                }
                            }) else null,
                            trailing = { TrailingChevron() },
                        )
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

    }
    }
    if (showDownloadSettings) {
        AlertDialog(
            onDismissRequest = { showDownloadSettings = false },
            title = { Text("下载设置") },
            text = {
                Column {
                    OutlinedTextField(
                        value = downloadMirrorDraft,
                        onValueChange = { downloadMirrorDraft = it },
                        label = { Text("GitHub 镜像") },
                        placeholder = { Text("留空使用官方源") },
                        singleLine = true,
                    )
                    OutlinedTextField(
                        value = dependencyRegistryDraft,
                        onValueChange = { dependencyRegistryDraft = it },
                        label = { Text("npm 源") },
                        singleLine = true,
                        modifier = Modifier.padding(top = 8.dp),
                    )
                }
            },
            confirmButton = {
                TextButton(onClick = {
                    githubMirror = downloadMirrorDraft
                    npmRegistry = dependencyRegistryDraft
                    preferences.githubMirror = githubMirror
                    preferences.npmRegistry = npmRegistry
                    showDownloadSettings = false
                }) { Text("保存") }
            },
            dismissButton = { TextButton(onClick = { showDownloadSettings = false }) { Text("取消") } },
        )
    }

}

@Composable
private fun StartupRecoveryNotice(operations: TavernOperationModel, onRetry: () -> Unit) {
    if (operations.recoveryChecked) return
    ListGroup {
        ListRow(title = when {
            operations.recoveryChecking -> "正在核对安装记录"
            operations.recoveryError.isNotBlank() -> "安装记录核对失败"
            else -> "安装记录尚未核对"
        }, subtitle = when {
            operations.recoveryChecking -> "只核对中断任务与当前记录，不会下载、导入或采用未核验暂存。"
            operations.recoveryError.isNotBlank() -> "${operations.recoveryError}\n原文件和资料保留。请重试核对，成功前不会创建新安装任务。"
            else -> "当前任务结束后才能核对记录。不会把正在执行的任务标记为中断。"
        })
    }
    if (!operations.recoveryChecking) {
        GlassSecondaryButton("重新核对安装记录", onRetry, enabled = !operations.busy,
            modifier = Modifier.fillMaxWidth())
    }
}
