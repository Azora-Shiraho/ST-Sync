package stsync.android.ui

import android.content.Intent
import android.net.Uri
import android.os.SystemClock
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Checkbox
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.ui.Alignment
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
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import stsync.android.AndroidSetupManager
import stsync.android.AppPreferences
import stsync.android.ArchiveInspection
import stsync.android.ArchivePackageManager
import stsync.android.EmbeddedHost
import stsync.android.NativeInbox
import stsync.android.NativeNode
import stsync.android.SetupTask
import stsync.android.setupSafStagingRequiresReimport

private data class EmbeddedSettingsSnapshot(
    val observation: EmbeddedSetupObservation,
    val setupTasks: List<SetupTask>,
    val sourceSwitchRecoveryNeeded: Boolean,
)

@Composable
fun EmbeddedSettingsPage(
    node: NativeNode,
    operations: TavernOperationModel,
    onOpenDevices: () -> Unit,
    onBack: (() -> Unit)? = null,
    onWizardVisibilityChanged: (Boolean) -> Unit = {},
    initialPage: String = "home",
    initialSetupTaskId: String = "",
    pendingSourceAction: OnboardingSource? = null,
    onConsumeSourceAction: () -> Unit = {},
) {
    val activityContext = LocalContext.current
    val context = activityContext.applicationContext
    val scope = operations.scope
    val manager = remember(context) { AndroidSetupManager(context.applicationContext) }
    val access = LocalEmbeddedSetupAccess.current ?: remember(context, manager) { EmbeddedSetupAccess(context, manager) }
    val preferences = remember(context) { AppPreferences(context) }
    val pageStack = rememberSaveable(
        initialPage,
        saver = androidx.compose.runtime.saveable.listSaver(
            save = { it.toList() },
            restore = { saved -> androidx.compose.runtime.mutableStateListOf<String>().apply { addAll(saved.ifEmpty { listOf(initialPage) }) } },
        ),
    ) { androidx.compose.runtime.mutableStateListOf(initialPage) }
    val page = pageStack.lastOrNull() ?: initialPage
    var enteredConfirmFromSource by rememberSaveable { mutableStateOf(false) }
    fun pushPage(target: String) {
        if (pageStack.lastOrNull() != target) pageStack.add(target)
    }
    fun resetToRoot() {
        while (pageStack.size > 1) pageStack.removeAt(pageStack.lastIndex)
        if (pageStack.isEmpty()) pageStack.add(initialPage)
        enteredConfirmFromSource = false
    }
    SideEffect { onWizardVisibilityChanged(initialPage == "home" && pageStack.size > 1) }
    DisposableEffect(Unit) { onDispose { onWizardVisibilityChanged(false) } }
    var snapshot by remember { mutableStateOf<EmbeddedSettingsSnapshot?>(null) }
    val observation = snapshot?.observation
    val instance = observation?.instance
    val runtimeTasks = observation?.runtimeTasks.orEmpty()
    val sourceReadPermissionValid = observation?.sourceReadPermission
    val setupTasks = snapshot?.setupTasks.orEmpty()
    val sourceSwitchRecoveryNeeded = snapshot?.sourceSwitchRecoveryNeeded == true
    val observationRequests = remember { Channel<Unit>(Channel.CONFLATED) }
    var observationRevision by remember { mutableStateOf(0L) }
    var recoveryRequested by remember { mutableStateOf(false) }
    fun requestObservation() {
        observationRevision++
        observationRequests.trySend(Unit)
    }
    var setupFlow by rememberSaveable(initialSetupTaskId, stateSaver = FirstSetupState.Saver) {
        mutableStateOf(
            if (initialSetupTaskId.isNotEmpty()) {
                FirstSetupState(step = FirstSetupStep.Progress, taskId = initialSetupTaskId)
            } else {
                FirstSetupState()
            },
        )
    }
    var pendingMigratedUpdateConfirm by remember { mutableStateOf(false) }
    var bundledProgress by remember { mutableStateOf<FirstSetupProgress?>(null) }
    var bundledJob by remember { mutableStateOf<kotlinx.coroutines.Job?>(null) }
    val hasBundledTavern = remember(context) { EmbeddedHost.hasBundledTavern(context) }
    fun prepareBundledTavern() {
        if (operations.busy || !operations.recoveryChecked) return
        operations.busy = true
        operations.notice = ""
        bundledProgress = FirstSetupProgress(
            state = "running",
            stage = "bundled",
            detail = "正在解压并准备随包酒馆…",
        )
        setupFlow = setupFlow.copy(
            step = FirstSetupStep.Progress,
            source = FirstSetupSource.Bundled,
            taskId = "",
        )
        if (page != "setup") pushPage("setup")
        bundledJob = scope.launch {
            try {
                withContext(Dispatchers.IO) { EmbeddedHost.prepare(context) }
                bundledProgress = FirstSetupProgress(
                    state = "succeeded",
                    stage = "complete",
                    detail = "酒馆已准备就绪，点击完成即可开始使用",
                )
                requestObservation()
            } catch (error: CancellationException) {
                bundledProgress = FirstSetupProgress(
                    state = "cancelled",
                    stage = "bundled",
                    detail = "已取消准备随包酒馆。",
                )
                throw error
            } catch (error: Exception) {
                val msg = error.message?.takeIf { it.isNotBlank() } ?: "准备随包酒馆失败，请重试。"
                bundledProgress = FirstSetupProgress(
                    state = "failed",
                    stage = "bundled",
                    detail = msg,
                )
                operations.notice = msg
            } finally {
                operations.busy = false
                bundledJob = null
            }
        }
    }
    fun returnToParent() {
        if (page == "setup" && setupFlow.step == FirstSetupStep.Confirm) {
            val scanning = operations.safSelection.scanning
            operations.safScanJob?.cancel()
            operations.safScanJob = null
            operations.safSelection = operations.safSelection.clear()
            if (scanning) operations.busy = false
            operations.notice = ""
            if (enteredConfirmFromSource) {
                enteredConfirmFromSource = false
                setupFlow = FirstSetupState()
                return
            }
        }
        if (pageStack.size > 1) {
            pageStack.removeAt(pageStack.lastIndex)
            enteredConfirmFromSource = false
            operations.notice = ""
        } else if (onBack != null) {
            onBack()
        }
    }
    BackHandler(
        enabled = pageStack.size > 1 || (page == "setup" && setupFlow.step == FirstSetupStep.Confirm && enteredConfirmFromSource),
        onBack = ::returnToParent,
    )
    val guideHost = LocalSetupGuideHost.current
    fun maybeShowGuide(guideKey: String) {
        if (!SetupGuideStore.isDismissed(context.applicationContext, guideKey)) {
            guideHost?.show(guideKey, replacing = instance?.managed == true)
        }
    }
    var setupHistoryLoaded by remember { mutableStateOf(false) }
    var observationError by remember { mutableStateOf("") }
    var githubMirror by remember { mutableStateOf(preferences.githubMirror) }
    var npmRegistry by remember { mutableStateOf(preferences.npmRegistry) }
    LaunchedEffect(page) {
        githubMirror = preferences.githubMirror
        npmRegistry = preferences.npmRegistry
    }
    fun openDownloadSettings() {
        pushPage("network")
    }

    fun cancelTask(task: SetupTask) {
        try {
            manager.cancel(task.id)
            EmbeddedHost.cancelTool(context)
        } catch (error: Exception) {
            operations.notice = error.message ?: "取消请求未确认，请检查安装记录。"
        } finally {
            requestObservation()
        }
    }

    fun launchTask(task: SetupTask) {
        if (operations.busy || !operations.recoveryChecked) return
        snapshot = snapshot?.let {
            it.copy(setupTasks = listOf(task) + it.setupTasks.filterNot { item -> item.id == task.id })
        }
        operations.activeTaskId = task.id
        operations.busy = true
        operations.notice = ""
        requestObservation()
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
                requestObservation()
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

    var pendingArchiveUri by remember { mutableStateOf<Uri?>(null) }
    var pendingArchiveInfo by remember { mutableStateOf<ArchiveInspection?>(null) }
    var archiveKeepRecovery by remember { mutableStateOf(true) }

    val archivePicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        if (operations.busy) return@rememberLauncherForActivityResult
        operations.busy = true
        operations.notice = "正在读取备份包信息…"
        scope.launch {
            val inspected = runCatching {
                withContext(Dispatchers.IO) { ArchivePackageManager.inspectUri(context, uri) }
            }
            operations.busy = false
            inspected.onSuccess { info ->
                operations.notice = ""
                pendingArchiveUri = uri
                pendingArchiveInfo = info
                archiveKeepRecovery = instance?.managed == true
            }.onFailure { err ->
                operations.notice = err.message ?: "无法识别所选文件，请确认它是 ST-Sync 备份包（.stsync.zip）。"
            }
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
        pushPage("setup")
        folderPicker.launch(null)
    }

    fun retryStartupRecovery() {
        if (operations.busy || operations.recoveryChecking) return
        recoveryRequested = true
        requestObservation()
    }

    var pendingTransition by remember { mutableStateOf<String?>(null) }
    var pendingTransitionSince by remember { mutableStateOf(0L) }
    val status = when (pendingTransition ?: instance?.state) {
        null -> "正在检查"
        "ready" -> "正在运行"
        "stopped" -> if (instance?.managed == true) "已停止" else "尚未设置"
        "not_prepared" -> "尚未准备"
        "starting" -> "正在启动"
        "stopping" -> "正在停止"
        else -> "需要恢复检查"
    }
    LaunchedEffect(pendingSourceAction, operations.recoveryChecked, operations.busy) {
        val action = pendingSourceAction ?: return@LaunchedEffect
        if (!operations.recoveryChecked || operations.busy) return@LaunchedEffect
        onConsumeSourceAction()
        when (action) {
            OnboardingSource.Computer -> {
                operations.notice = ""
                pushPage("computer")
                maybeShowGuide("computer")
            }
            OnboardingSource.Network -> {
                enteredConfirmFromSource = false
                setupFlow = FirstSetupState().choose(FirstSetupSource.Network)
                operations.notice = ""
                pushPage("setup")
                maybeShowGuide(FirstSetupSource.Network.guideKey)
            }
            OnboardingSource.Folder -> {
                enteredConfirmFromSource = false
                setupFlow = FirstSetupState().choose(FirstSetupSource.Folder)
                operations.notice = ""
                pushPage("setup")
                maybeShowGuide(FirstSetupSource.Folder.guideKey)
            }
            OnboardingSource.Archive -> {
                operations.notice = ""
                archivePicker.launch(arrayOf("application/zip", "application/octet-stream", "*/*"))
            }
        }
    }
    LaunchedEffect(access, operations) {
        while (true) {
            val initialRecovery = !operations.recoveryChecked && operations.recoveryError.isBlank()
            val recovering = (initialRecovery || recoveryRequested) && !operations.busy && !operations.recoveryChecking
            if (recovering) {
                recoveryRequested = false
                operations.busy = true
                operations.recoveryChecking = true
                operations.recoveryError = ""
                operations.recoveryChecked = false
                setupHistoryLoaded = false
            }
            if (recovering || !operations.recoveryChecking) {
                val revision = observationRevision
                try {
                    val (observed, history) = withContext(Dispatchers.IO) {
                        if (recovering) access.recoverInterrupted()
                        access.observe() to access.readHistory()
                    }
                    if (recovering || (revision == observationRevision && !operations.recoveryChecking)) {
                        observationError = ""
                        snapshot = EmbeddedSettingsSnapshot(observed, history.first, history.second)
                        setupHistoryLoaded = true
                        if (recovering) operations.recoveryChecked = true
                        val current = observed.instance.state
                        val target = pendingTransition
                        if (!operations.busy && ((target == "starting" && current in setOf("ready", "waiting_recovery")) ||
                            (target == "stopping" && current == "stopped") ||
                            (target != null && SystemClock.elapsedRealtime() - pendingTransitionSince > 22_000L))) {
                            if (target == "starting" && current == "waiting_recovery") {
                                val reason = withContext(Dispatchers.IO) { readEmbeddedStartFailureSummary(context) }
                                operations.notice = if (reason.isNotBlank()) {
                                    "酒馆启动失败：$reason（可在设置 › 运行记录查看完整日志）"
                                } else {
                                    "酒馆启动失败，进程已异常退出。请前往设置 › 运行记录查看详细日志。"
                                }
                            } else if (target == "starting" && current == "ready") {
                                operations.notice = ""
                            }
                            pendingTransition = null
                        }
                    }
                } catch (error: CancellationException) {
                    if (recovering) operations.recoveryError = "安装记录核对已中断，请重试。"
                    throw error
                } catch (error: Exception) {
                    if (recovering) {
                        operations.recoveryError = error.message?.takeIf { it.isNotBlank() } ?: "无法读取安装记录。"
                    } else if (revision == observationRevision && !operations.recoveryChecking) {
                        setupHistoryLoaded = false
                        observationError = error.message?.takeIf { it.isNotBlank() }
                            ?: "无法读取本机实例，原文件和任务保留。"
                    }
                } finally {
                    if (recovering) {
                        operations.recoveryChecking = false
                        operations.busy = false
                    }
                }
            }
            val fastPoll = pendingTransition != null || operations.busy ||
                snapshot?.observation?.instance?.state in setOf("starting", "stopping")
            withTimeoutOrNull(if (fastPoll) 350L else 1000L) { observationRequests.receive() }
        }
    }

    val displayNotice = observationError.ifBlank { operations.notice }
    val currentTask = setupTasks.firstOrNull { it.id == operations.activeTaskId }
    val displaySource = when (instance?.source) {
        "github" -> "GitHub 下载"
        "computer", AndroidSetupManager.BOOTSTRAP_SOURCE -> "电脑迁移"
        "folder" -> "已有文件夹"
        "bundled" -> "随包版本"
        "archive" -> "备份包导入"
        else -> ""
    }

    val pageStateHolder = androidx.compose.runtime.saveable.rememberSaveableStateHolder()
    val setupTask = setupTasks.firstOrNull { it.id == setupFlow.taskId }
    val route = if (page == "setup") "setup:${setupFlow.step.name}" else page
    val depth = pageStack.size - 1 + if (page == "setup" && enteredConfirmFromSource && setupFlow.step == FirstSetupStep.Confirm) 1 else 0
    NavigationMotion(NavigationLocation("tavern", route, depth)) {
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
            progress = if (setupFlow.source == FirstSetupSource.Bundled && setupFlow.taskId.isEmpty()) {
                bundledProgress
            } else {
                setupTask?.let { FirstSetupProgress(it.state, it.stage, it.detail, it.cancelRequested) }
            },
            recoveryNeeded = sourceSwitchRecoveryNeeded,
            contextReady = instance != null && setupHistoryLoaded && operations.recoveryChecked,
            notice = displayNotice,
            installPath = instance?.installPath?.takeIf { it.isNotBlank() } ?: "${context.filesDir.absolutePath}/embedded/tavern",
            replacingInstance = instance?.managed == true,
            downloadSource = MirrorPresets.githubLabel(githubMirror),
            dependencySource = MirrorPresets.npmLabel(npmRegistry),
            onStateChange = { next ->
                if (setupFlow.step == FirstSetupStep.Source && next.step == FirstSetupStep.Confirm) {
                    enteredConfirmFromSource = true
                    maybeShowGuide(next.source.guideKey)
                }
                if (next.step != FirstSetupStep.Progress) bundledProgress = null
                setupFlow = next
                operations.notice = ""
            },
            onChooseFolder = ::openFolderSource,
            onStart = {
                val currentSelection = operations.safSelection
                if (setupFlow.canStart(operations.busy, sourceSwitchRecoveryNeeded,
                        currentSelection.generation, currentSelection.candidates.map { it.relativePath },
                        instance != null && setupHistoryLoaded && operations.recoveryChecked)) {
                    if (setupFlow.source == FirstSetupSource.Bundled) {
                        prepareBundledTavern()
                        return@FirstSetupPage
                    }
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
                if (setupFlow.source == FirstSetupSource.Bundled && setupFlow.taskId.isEmpty()) {
                    val job = bundledJob
                    if (job != null && job.isActive) {
                        bundledProgress = bundledProgress?.copy(cancelRequested = true, detail = "正在取消")
                        job.cancel()
                    }
                    return@FirstSetupPage
                }
                val task = setupTask
                if (task != null && operations.activeTaskId == task.id && operations.busy && !task.cancelRequested) {
                    cancelTask(task)
                }
            },
            onBack = ::returnToParent,
            onFinish = {
                operations.notice = ""
                bundledProgress = null
                if (initialPage != "home" && onBack != null) {
                    onBack()
                } else {
                    resetToRoot()
                }
            },
            onDownloadSettings = ::openDownloadSettings,
            onComputerInfo = {
                operations.notice = ""
                pushPage("computer")
                maybeShowGuide("computer")
            },
            hasBundledTavern = hasBundledTavern,
            onPrepareBundled = ::prepareBundledTavern,
            onImportArchive = {
                if (!operations.busy && operations.recoveryChecked) {
                    archivePicker.launch(arrayOf("application/zip", "application/octet-stream", "*/*"))
                }
            },
            onDismissNotice = {
                observationError = ""
                operations.notice = ""
            },
            contextRecovery = {
                if (!operations.recoveryChecked) StartupRecoveryNotice(operations, ::retryStartupRecovery)
                else SectionCaption("正在读取酒馆状态，请稍候…")
            },
        )
    } else if (visiblePage == "network") {
        NetworkSettingsPage(
            onBack = {
                githubMirror = preferences.githubMirror
                npmRegistry = preferences.npmRegistry
                returnToParent()
            },
        )
    } else {
    GlassScaffold(
        title = when (visiblePage) {
            "computer" -> "从电脑迁移"
            "manage" -> "酒馆管理"
            else -> "我的酒馆"
        },
        onBack = if (pageStack.size <= 1 && onBack == null) null else (::returnToParent),
        actions = {
            if (visiblePage == "manage") {
                GlassTextButton(text = "网络设置", onClick = ::openDownloadSettings)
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
                    onClick = {
                        operations.notice = ""
                        pushPage("computer")
                        if (!bootstrapBusy) maybeShowGuide("computer")
                    },
                    recommended = true,
                )
                SetupChoice(
                    title = "在线下载",
                    description = "",
                    glyph = SetupGlyph.Download,
                    enabled = readyForSetup,
                    onClick = {
                        enteredConfirmFromSource = false
                        setupFlow = FirstSetupState().choose(FirstSetupSource.Network)
                        operations.notice = ""
                        pushPage("setup")
                        maybeShowGuide(FirstSetupSource.Network.guideKey)
                    },
                )
                SetupChoice(
                    title = "导入本地目录",
                    description = "",
                    glyph = SetupGlyph.Folder,
                    enabled = readyForSetup,
                    onClick = {
                        enteredConfirmFromSource = false
                        setupFlow = FirstSetupState().choose(FirstSetupSource.Folder)
                        operations.notice = ""
                        pushPage("setup")
                        maybeShowGuide(FirstSetupSource.Folder.guideKey)
                    },
                )
                SetupChoice(
                    title = "从备份包导入",
                    description = "",
                    glyph = SetupGlyph.Package,
                    enabled = readyForSetup,
                    onClick = {
                        operations.notice = ""
                        archivePicker.launch(arrayOf("application/zip", "application/octet-stream", "*/*"))
                    },
                )
                if (hasBundledTavern) {
                    SetupChoice(
                        title = "使用随包酒馆",
                        description = "",
                        glyph = SetupGlyph.Package,
                        enabled = readyForSetup,
                        onClick = {
                            enteredConfirmFromSource = false
                            setupFlow = FirstSetupState().choose(FirstSetupSource.Bundled)
                            operations.notice = ""
                            pushPage("setup")
                            maybeShowGuide(FirstSetupSource.Bundled.guideKey)
                        },
                    )
                }
            } else {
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
                            operations.notice = ""
                            pendingTransition = "starting"
                            pendingTransitionSince = SystemClock.elapsedRealtime()
                            operations.busy = true
                            requestObservation()
                            scope.launch {
                                try { withContext(Dispatchers.IO) { EmbeddedHost.start(context) } }
                                catch (error: CancellationException) {
                                    throw error
                                } catch (error: Exception) {
                                    pendingTransition = null
                                    operations.notice = error.message ?: "启动未完成，可重试。"
                                }
                                finally {
                                    operations.busy = false
                                    requestObservation()
                                }
                            }
                        }
                    },
                    secondaryAction = if (isRunning || isStopping) (if (isStopping) "停止中…" else "停止") else null,
                    secondaryEnabled = !isTransitioning,
                    onSecondaryAction = if (isRunning || isStopping) ({
                        pendingTransition = "stopping"
                        pendingTransitionSince = SystemClock.elapsedRealtime()
                        operations.busy = true
                        requestObservation()
                        scope.launch {
                            try { withContext(Dispatchers.IO) { EmbeddedHost.stop(context) } }
                            catch (error: CancellationException) {
                                throw error
                            } catch (error: Exception) {
                                pendingTransition = null
                                operations.notice = error.message ?: "停止未完成。"
                            }
                            finally {
                                operations.busy = false
                                requestObservation()
                            }
                        }
                    }) else null,
                )
                if (instance?.accessUri?.isNotBlank() == true && sourceReadPermissionValid != true) {
                    SetupNotice("来源授权已失效", "请重新选择来源文件夹。", warning = true)
                }
                if (!isTransitioning && instance?.state == "waiting_recovery") {
                    val failureText = displayNotice.ifBlank {
                        "上次启动未能完成，进程已异常退出。请前往设置 › 运行记录查看详细日志。"
                    }
                    SetupNotice("酒馆启动失败", failureText, warning = true)
                } else if (displayNotice.isNotBlank()) {
                    SetupNotice("提示", displayNotice, warning = true)
                }
            }
            if (setupFlow.taskId.isNotEmpty()) {
                GlassSecondaryButton(text = "查看本次安装进度与结果", onClick = {
                    setupFlow = setupFlow.copy(step = FirstSetupStep.Progress)
                    pushPage("setup")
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
                                pushPage("setup")
                                launchTask(task)
                            } catch (error: CancellationException) {
                                operations.busy = false
                                operations.notice = "导入已取消，已接收的文件仍保留。"
                                throw error
                            } catch (error: Exception) {
                                operations.busy = false
                                operations.notice = error.message ?: "无法导入手机酒馆，请重试。"
                            }
                        }
                    }
                },
            )
        }
        if (visiblePage == "manage" && instance?.managed == true) {
            val canManageSource = !operations.busy && operations.recoveryChecked && setupHistoryLoaded && !sourceSwitchRecoveryNeeded
            val isUpdateable = instance?.source in AndroidSetupManager.UPDATEABLE_SOURCES

            SectionHeader("版本与维护")
            ListGroup {
                if (isUpdateable) {
                    ListRow(
                        title = "检查更新",
                        onClick = if (operations.busy || !operations.recoveryChecked) null else ({
                            if (manager.isAlreadyAtVerifiedRelease(instance)) {
                                val ver = instance?.version?.takeIf { it.isNotBlank() }
                                operations.notice = if (ver != null) {
                                    "当前已是最新版本（$ver），无需更新。"
                                } else {
                                    "当前已是最新版本，无需更新。"
                                }
                            } else if (instance?.source in AndroidSetupManager.MIGRATED_SOURCES) {
                                pendingMigratedUpdateConfirm = true
                            } else {
                                val id = launchNewTask { manager.createGithubUpdate(githubMirror, npmRegistry) }
                                if (id != null) {
                                    setupFlow = FirstSetupState(step = FirstSetupStep.Progress, taskId = id)
                                    pushPage("setup")
                                }
                            }
                        }),
                        trailing = { TrailingChevron() },
                    )
                    RowDivider()
                }
                ListRow(
                    title = "更换酒馆",
                    onClick = if (!canManageSource) null else ({
                        enteredConfirmFromSource = false
                        setupFlow = FirstSetupState()
                        operations.notice = ""
                        pushPage("setup")
                    }),
                    trailing = { TrailingChevron() },
                )
            }
        }
        if (operations.busy && !operations.recoveryChecking) {
            currentTask?.let { task ->
                val palette = LocalGlassPalette.current
                SectionHeader("正在处理")
                ListGroup {
                    ListRow(
                        title = firstSetupStageLabel(task.stage),
                        subtitle = friendlySetupDetail(task.detail).ifEmpty { null },
                        onClick = {
                            setupFlow = FirstSetupState(step = FirstSetupStep.Progress, taskId = task.id)
                            pushPage("setup")
                        },
                        trailing = { TrailingChevron() },
                    )
                    if (!LocalReducedMotion.current) {
                        LinearProgressIndicator(
                            modifier = Modifier.fillMaxWidth().height(3.dp),
                            color = palette.accent,
                            trackColor = palette.accent.copy(alpha = 0.16f),
                        )
                    }
                    RowDivider()
                    ListRow(
                        title = "取消任务",
                        danger = true,
                        onClick = { cancelTask(task) },
                    )
                }
            }
        }
        if (displayNotice.isNotEmpty()) {
            SetupNotice(
                title = "提示",
                detail = displayNotice,
                warning = observationError.isNotBlank() || displayNotice.contains("失败") || displayNotice.contains("无法"),
                onDismiss = {
                    observationError = ""
                    operations.notice = ""
                },
            )
        }
    }
    }

    }
    }

    val archiveUri = pendingArchiveUri
    val archiveInfo = pendingArchiveInfo
    if (archiveUri != null && archiveInfo != null) {
        val m = archiveInfo.manifest
        val palette = LocalGlassPalette.current
        AlertDialog(
            onDismissRequest = {
                pendingArchiveUri = null
                pendingArchiveInfo = null
            },
            title = { Text("确认从备份包导入") },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text("文件：${archiveInfo.displayName}", style = MaterialTheme.typography.bodyMedium, color = palette.textPrimary)
                    if (archiveInfo.fileSizeBytes > 0L) {
                        Text("大小：${NativeInbox.formatBytes(archiveInfo.fileSizeBytes)}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    }
                    Text("用途：${m.kindDisplayName()}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    Text("内容：${m.layoutDisplayName()}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    if (m.sourceDevice.isNotBlank()) {
                        Text("来源设备：${m.sourceDevice}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    }
                    if (m.tavernVersion.isNotBlank()) {
                        Text("酒馆版本：${m.tavernVersion}", style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    }
                    if (instance?.managed == true) {
                        Spacer(Modifier.height(4.dp))
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clickable { archiveKeepRecovery = !archiveKeepRecovery },
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Checkbox(
                                checked = archiveKeepRecovery,
                                onCheckedChange = { archiveKeepRecovery = it },
                            )
                            Text(
                                text = "导入前将当前酒馆保存为还原点",
                                style = MaterialTheme.typography.bodyMedium,
                                color = palette.textPrimary,
                            )
                        }
                    }
                }
            },
            confirmButton = {
                androidx.compose.material3.Button(
                    onClick = {
                        val uriToImport = archiveUri
                        val keepRec = archiveKeepRecovery && instance?.managed == true
                        pendingArchiveUri = null
                        pendingArchiveInfo = null
                        operations.busy = true
                        operations.notice = "正在准备导入备份包…"
                        scope.launch {
                            val result = runCatching {
                                manager.importArchivePackage(uriToImport, keepRec) { stepMsg ->
                                    operations.notice = stepMsg
                                }
                            }
                            operations.busy = false
                            result.onSuccess { msg ->
                                operations.notice = msg
                                requestObservation()
                                if (initialPage != "home" && onBack != null) {
                                    onBack()
                                } else {
                                    resetToRoot()
                                }
                            }.onFailure { err ->
                                operations.notice = err.message ?: "导入备份包失败，请重试。"
                            }
                        }
                    },
                    colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) { Text("开始导入") }
            },
            dismissButton = {
                TextButton(
                    onClick = {
                        pendingArchiveUri = null
                        pendingArchiveInfo = null
                    },
                ) {
                    Text("取消", color = palette.textSecondary)
                }
            },
        )
    }

    if (pendingMigratedUpdateConfirm) {
        val palette = LocalGlassPalette.current
        AlertDialog(
            onDismissRequest = { pendingMigratedUpdateConfirm = false },
            title = { Text("确认检查更新") },
            text = {
                Text(
                    text = "当前酒馆迁移自其他设备，在线更新将拉取官方版本并自动保存还原点，是否继续？",
                    style = MaterialTheme.typography.bodyMedium,
                    color = palette.textSecondary,
                )
            },
            confirmButton = {
                androidx.compose.material3.Button(
                    onClick = {
                        pendingMigratedUpdateConfirm = false
                        val id = launchNewTask {
                            manager.createGithubUpdate(githubMirror, npmRegistry, keepRecoveryPoint = true)
                        }
                        if (id != null) {
                            setupFlow = FirstSetupState(step = FirstSetupStep.Progress, taskId = id)
                            pushPage("setup")
                        }
                    },
                    colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                        containerColor = palette.accent,
                        contentColor = palette.onAccent,
                    ),
                ) { Text("继续更新") }
            },
            dismissButton = {
                TextButton(onClick = { pendingMigratedUpdateConfirm = false }) {
                    Text("取消", color = palette.textSecondary)
                }
            },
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
            operations.recoveryChecking -> "正在检查上次未完成的安装记录，请稍候。"
            operations.recoveryError.isNotBlank() -> "${operations.recoveryError}\n请重试核对后再继续。"
            else -> "请等待当前任务结束后再核对安装记录。"
        })
    }
    if (!operations.recoveryChecking) {
        GlassSecondaryButton("重新核对安装记录", onRetry, enabled = !operations.busy,
            modifier = Modifier.fillMaxWidth())
    }
}

private fun readEmbeddedStartFailureSummary(context: android.content.Context): String = runCatching {
    val logFile = java.io.File(context.filesDir, "embedded/runtime.log")
    if (!logFile.isFile) return@runCatching ""
    val lines = logFile.readLines(Charsets.UTF_8)
        .map { it.trim() }
        .filter { it.isNotEmpty() }
        .takeLast(30)
    val errorLine = lines.lastOrNull { line ->
        line.contains("Error", ignoreCase = true) ||
            line.contains("ERR_", ignoreCase = false) ||
            line.contains("Cannot find", ignoreCase = true) ||
            line.contains("EADDRINUSE", ignoreCase = false)
    } ?: lines.lastOrNull().orEmpty()
    if (errorLine.length > 220) errorLine.take(220) + "…" else errorLine
}.getOrDefault("")
