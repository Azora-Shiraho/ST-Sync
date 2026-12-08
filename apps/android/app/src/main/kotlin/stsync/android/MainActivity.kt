package stsync.android

import android.app.Application
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.view.View
import android.view.ViewGroup
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.viewModels
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.Saver
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.saveable.rememberSaveableStateHolder
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshots.SnapshotStateList
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.ui.Modifier
import androidx.compose.ui.zIndex
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.lifecycleScope
import stsync.android.ui.ActivityPage
import stsync.android.ui.AuroraBackground
import stsync.android.ui.AppBottomNavigation
import stsync.android.ui.AppearanceSettingsPage
import stsync.android.ui.DeviceDetailPage
import stsync.android.ui.DevicePage
import stsync.android.ui.DiagnosticsPage
import stsync.android.ui.EnvironmentHomePage
import stsync.android.ui.GlassTheme
import stsync.android.ui.liquidBackdropSource
import stsync.android.ui.ReceivePage
import stsync.android.ui.SettingsHomePage
import stsync.android.ui.TaskDetailPage
import stsync.android.ui.TermuxModePage
import androidx.compose.runtime.CompositionLocalProvider
import stsync.android.ui.AppPermissionsPage
import stsync.android.ui.HelpSettingsPage
import stsync.android.ui.LocalSetupGuideHost
import stsync.android.ui.SetupGuideHostState
import stsync.android.ui.SetupGuideOverlay
import stsync.android.ui.StorageManagementPage
import stsync.android.ui.UiMaterial
import kotlinx.coroutines.launch
import kotlinx.coroutines.Job
import kotlinx.coroutines.isActive
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.SupervisorJob
import java.util.concurrent.atomic.AtomicBoolean

class NativeNodeViewModel(application: Application) : AndroidViewModel(application) {
    val node = NativeNode(application)

    override fun onCleared() {
        node.release()
        super.onCleared()
    }
}

class MainActivity : ComponentActivity() {
    companion object {
        private val qaChecks = CoroutineScope(SupervisorJob() + kotlinx.coroutines.Dispatchers.IO)
        private val termuxCharacterCheckStarted = AtomicBoolean(false)
        private val termuxCharacterListCheckStarted = AtomicBoolean(false)
    }

    private val nodeModel: NativeNodeViewModel by viewModels()
    private val tavernOperations: stsync.android.ui.TavernOperationModel by viewModels()
    private var termuxStatus by mutableStateOf(
        TermuxHost.Status(
            installed = false,
            serviceAvailable = false,
            commandPermissionGranted = false,
            versionName = null,
            title = "正在检查",
            description = "正在检查 Termux 环境…",
        ),
    )
    private var termuxProxyState by mutableStateOf(TermuxProxyStatus(false, false, "管理服务尚未检查。"))
    private var termuxBusinessTasks by mutableStateOf<List<TermuxBusinessTask>>(emptyList())
    private var termuxTavernState by mutableStateOf(TermuxTavernStatus())
    private var termuxTavernLogs by mutableStateOf<List<String>>(emptyList())
    private var termuxTaskWaitJob: Job? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        lifecycleScope.launch(kotlinx.coroutines.Dispatchers.IO) {
            NoMediaGuard.ensureForAppRoots(applicationContext)
        }
        // Notifications are optional; do not force-prompt on launch. Users can manage
        // notification permission anytime in Settings -> About -> App Permissions.
        if (BuildConfig.APPLICATION_ID.endsWith(".layoutqa") && intent.getBooleanExtra("stsync.embeddedCheck", false)) {
            lifecycleScope.launch(kotlinx.coroutines.Dispatchers.IO) { EmbeddedHostCheck.run(applicationContext) }
        }
        if (BuildConfig.APPLICATION_ID.endsWith(".layoutqa") && intent.getBooleanExtra("stsync.termuxCharacterCheck", false) &&
            termuxCharacterCheckStarted.compareAndSet(false, true)) {
            qaChecks.launch { TermuxCharacterCheck.run(applicationContext) }
        }
        if (BuildConfig.APPLICATION_ID.endsWith(".layoutqa") && intent.getBooleanExtra("stsync.termuxCharacterListCheck", false) &&
            termuxCharacterListCheckStarted.compareAndSet(false, true)) {
            qaChecks.launch { TermuxCharacterCheck.readOnlyCharacterList(applicationContext) }
        }
        if (BuildConfig.APPLICATION_ID.endsWith(".layoutqa") && intent.getBooleanExtra("stsync.hostCheck", false)) {
            lifecycleScope.launch { HostCheck.run(applicationContext) }
        }
        if (BuildConfig.APPLICATION_ID.endsWith(".layoutqa") && intent.getBooleanExtra("stsync.deploymentCheck", false)) {
            Thread { DeploymentCheck.run(applicationContext) }.start()
        }
        enableEdgeToEdge()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            window.decorView.setForceDarkAllowed(false)
        }
        termuxStatus = TermuxHost.inspect(applicationContext)
        val diagnosticStart = intent.getBooleanExtra("stsync.diagnostics", false)
        setContent {
            val permissionLauncher = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) {
                termuxStatus = TermuxHost.inspect(applicationContext)
            }
            val coroutineScope = rememberCoroutineScope()
            val preferences = remember { AppPreferences(applicationContext) }
            var colorPreset by remember {
                mutableStateOf(stsync.android.ui.ColorPreset.fromKey(preferences.colorPreset))
            }
            var themeMode by remember {
                mutableStateOf(stsync.android.ui.ThemeMode.fromKey(preferences.themeMode))
            }
            var uiMaterial by remember {
                mutableStateOf(
                    if (preferences.material == AppPreferences.MATERIAL_GLASS) UiMaterial.Glass
                    else UiMaterial.Classic,
                )
            }
            var developerModeEnabled by remember {
                mutableStateOf(preferences.developerModeEnabled)
            }
            var strictLanOnly by remember {
                mutableStateOf(preferences.strictLanOnly)
            }
            var runtimeMode by remember {
                mutableStateOf(preferences.runtimeMode)
            }
            val node = nodeModel.node
            GlassTheme(material = uiMaterial, colorPreset = colorPreset, themeMode = themeMode) {
                val guideHostState = remember { SetupGuideHostState() }
                CompositionLocalProvider(LocalSetupGuideHost provides guideHostState) {
                Box(modifier = Modifier.fillMaxSize()) {
                var section by rememberSaveable {
                    mutableStateOf(if (diagnosticStart) "settings" else "tavern")
                }
                var tavernWizardVisible by rememberSaveable { mutableStateOf(false) }
                var showConnectSheet by remember { mutableStateOf(false) }
                var showOnboardingSheet by remember { mutableStateOf(false) }
                var pendingOnboardingSource by remember { mutableStateOf<stsync.android.ui.OnboardingSource?>(null) }
                var installHistoryEpoch by remember { mutableStateOf(0) }
                var runtimeHistoryEpoch by remember { mutableStateOf(0) }
                val deviceStack = rememberSaveable(saver = routeStackSaver()) {
                    mutableStateListOf("devices")
                }
                val runtimeStack = rememberSaveable(saver = routeStackSaver()) {
                    mutableStateListOf("runtime")
                }
                val settingsStack = rememberSaveable(saver = routeStackSaver()) {
                    mutableStateListOf<String>().apply {
                        add("settings")
                        if (diagnosticStart) add("diagnostics")
                    }
                }
                val stateHolder = rememberSaveableStateHolder()
                val push by node.push.stateFlow.collectAsState()

                val currentStack = when (section) {
                    "runtime" -> runtimeStack
                    "settings" -> settingsStack
                    else -> deviceStack
                }
                BackHandler(enabled = section != "tavern") {
                    if (currentStack.size > 1) currentStack.removeAt(currentStack.lastIndex)
                    else section = "tavern"
                }

                val liquidBackdrop = if (uiMaterial == UiMaterial.Glass) stsync.android.ui.rememberLiquidBackdropState() else null
                val overlayHostState = remember { stsync.android.ui.OverlayHostState() }
                androidx.compose.runtime.CompositionLocalProvider(
                    stsync.android.ui.LocalLiquidBackdrop provides liquidBackdrop,
                    stsync.android.ui.LocalOverlayHost provides overlayHostState,
                ) {
                AuroraBackground {
                    val isGlass = uiMaterial == UiMaterial.Glass
                    val tasks = push.localTasks + push.remoteTasks
                    val pendingAttention = tasks
                        .distinctBy { it.taskId.ifEmpty { it.path + it.updatedUtc } }
                        .count { it.state == "failed" || it.state == "interrupted" }
                    val atRoot = when (section) {
                        "tavern" -> !tavernWizardVisible
                        "devices" -> deviceStack.size <= 1
                        "runtime" -> runtimeStack.size <= 1
                        "settings" -> settingsStack.size <= 1
                        else -> false
                    }
                    Box(Modifier.fillMaxSize()) {
                        Column(
                            Modifier
                                .fillMaxSize()
                                .then(if (isGlass) Modifier.liquidBackdropSource(liquidBackdrop) else Modifier),
                        ) {
                        Box(Modifier.weight(1f).fillMaxWidth()) {
                            val currentRoute = if (section == "tavern") "tavern" else currentStack.lastOrNull() ?: when (section) {
                                "runtime" -> "runtime"
                                "settings" -> "settings"
                                else -> "devices"
                            }
                            stsync.android.ui.NavigationMotion(
                                stsync.android.ui.NavigationLocation(section, currentRoute, if (section == "tavern") 0 else currentStack.size - 1),
                            ) {
                            stateHolder.SaveableStateProvider("$section:$currentRoute") {
                                val parsed = splitRoute(currentRoute)
                                when (section) {
                                    "tavern" -> stsync.android.ui.EmbeddedSettingsPage(
                                        node = node,
                                        operations = tavernOperations,
                                        onOpenDevices = { showConnectSheet = true },
                                        onBack = null,
                                        onWizardVisibilityChanged = { tavernWizardVisible = it },
                                        pendingSourceAction = pendingOnboardingSource,
                                        onConsumeSourceAction = { pendingOnboardingSource = null },
                                    )
                                    "devices" -> when (parsed.first) {
                                        "device-detail" -> DeviceDetailPage(
                                            node = node,
                                            peer = parsed.second,
                                            onReceive = { deviceStack.add(route("receive", parsed.second)) },
                                            onOpenTask = { taskId ->
                                                if (taskId.isNotEmpty()) deviceStack.add(route("task", taskId))
                                            },
                                            onOpenActivity = { deviceStack.add("activity") },
                                            onBack = { pop(deviceStack) },
                                            onOpenComputerInit = { deviceStack.add(route("computer-init", parsed.second)) },
                                        )
                                        "computer-init" -> stsync.android.ui.EmbeddedSettingsPage(
                                            node = node,
                                            operations = tavernOperations,
                                            onOpenDevices = { showConnectSheet = true },
                                            onBack = { pop(deviceStack) },
                                            initialPage = "computer",
                                        )
                                        "receive" -> ReceivePage(
                                            node = node,
                                            sourcePeer = parsed.second,
                                            onBack = { pop(deviceStack) },
                                            onOpenTask = { taskId ->
                                                if (taskId.isNotEmpty()) deviceStack.add(route("task", taskId))
                                            },
                                        )
                                        "activity" -> ActivityPage(
                                            node = node,
                                            onOpenTask = { taskId -> deviceStack.add(route("task", taskId)) },
                                            onRefresh = {
                                                node.push.loadLocalTasks()
                                                node.push.queryRemoteTasks()
                                            },
                                            onBack = { pop(deviceStack) },
                                        )
                                        "task" -> TaskDetailPage(
                                            node = node,
                                            taskId = parsed.second,
                                            onBack = { pop(deviceStack) },
                                            onOpenDevice = { peer ->
                                                if (peer.isNotEmpty()) {
                                                    val target = route("device-detail", peer)
                                                    if (deviceStack.lastOrNull() != target) deviceStack.add(target)
                                                }
                                            },
                                        )
                                        else -> DevicePage(
                                            node = node,
                                            onAddDevice = { node.start() },
                                            onOpenDetail = { peer -> deviceStack.add(route("device-detail", peer)) },
                                            onOpenTask = { taskId ->
                                                if (taskId.isNotEmpty()) deviceStack.add(route("task", taskId))
                                            },
                                        )
                                    }
                                    "runtime" -> when (parsed.first) {
                                        "termux" -> TermuxModePage(
                                            activeMode = runtimeMode == AppPreferences.RUNTIME_TERMUX,
                                            onUseTermuxMode = {
                                                runtimeMode = AppPreferences.RUNTIME_TERMUX
                                                preferences.runtimeMode = AppPreferences.RUNTIME_TERMUX
                                            },
                                            status = termuxStatus,
                                            proxyStatus = termuxProxyState,
                                            tavernStatus = termuxTavernState,
                                            tavernLogs = termuxTavernLogs,
                                            businessTasks = termuxBusinessTasks,
                                            onRefresh = {
                                                coroutineScope.launch {
                                                    termuxStatus = TermuxHost.inspect(applicationContext)
                                                    if (termuxStatus.commandPermissionGranted) {
                                                        termuxProxyState = runCatching { TermuxProxyClient.ensure(applicationContext) }
                                                            .getOrElse { TermuxProxyStatus(false, false, "本机运行服务暂不可用。") }
                                                    }
                                                    termuxTavernState = TermuxProxyClient.tavernStatus(applicationContext)
                                                    termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
                                                }
                                            },
                                            onPrepareTavern = { submitTavernTask("tavern.prepare", coroutineScope) },
                                            onStartTavern = { submitTavernTask("tavern.start", coroutineScope) },
                                            onStopTavern = { submitTavernTask("tavern.stop", coroutineScope) },
                                            onRefreshTavern = {
                                                coroutineScope.launch {
                                                    termuxTavernState = TermuxProxyClient.tavernStatus(applicationContext)
                                                    termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
                                                }
                                            },
                                            onOpenTavern = {
                                                startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("http://127.0.0.1:${termuxTavernState.port}/")))
                                            },
                                            onRefreshTavernLogs = {
                                                coroutineScope.launch { termuxTavernLogs = TermuxProxyClient.tavernLogs(applicationContext) }
                                            },
                                            onStopWaiting = {
                                                termuxTaskWaitJob?.cancel()
                                                termuxTaskWaitJob = null
                                            },
                                            onRefreshTasks = {
                                                coroutineScope.launch {
                                                    termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
                                                }
                                            },
                                            onCancelBusinessTask = { taskId ->
                                                coroutineScope.launch {
                                                    TermuxProxyClient.cancelTask(applicationContext, taskId)
                                                    termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
                                                }
                                            },
                                            onRequestCommandPermission = {
                                                permissionLauncher.launch(TermuxHost.RUN_COMMAND_PERMISSION)
                                            },
                                            onOpenTermux = {
                                                packageManager.getLaunchIntentForPackage(TermuxHost.PACKAGE_NAME)?.let(::startActivity)
                                            },
                                            onEnsureProxy = {
                                                termuxProxyState = TermuxProxyStatus(false, false, "正在启动或复用本机代理。")
                                                coroutineScope.launch {
                                                    termuxProxyState = runCatching { TermuxProxyClient.ensure(applicationContext) }
                                                        .getOrElse { TermuxProxyStatus(false, false, "代理检查失败：${it.javaClass.simpleName}") }
                                                    if (termuxProxyState.ready) {
                                                        termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
                                                        termuxTavernState = TermuxProxyClient.tavernStatus(applicationContext)
                                                    }
                                                }
                                            },
                                            onStopProxy = {
                                                coroutineScope.launch {
                                                    termuxProxyState = runCatching { TermuxProxyClient.stop(applicationContext) }
                                                        .getOrElse { TermuxProxyStatus(false, false, "停止代理失败：${it.javaClass.simpleName}") }
                                                }
                                            },
                                            onOpenAppPermissions = {
                                                startActivity(
                                                    Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS).apply {
                                                        data = Uri.fromParts("package", packageName, null)
                                                    },
                                                )
                                            },
                                            onBack = { pop(runtimeStack) },
                                        )
                                        "tavern-config" -> stsync.android.ui.TavernConfigPage(
                                            onBack = { pop(runtimeStack) },
                                        )
                                        "tavern-replace" -> stsync.android.ui.EmbeddedSettingsPage(
                                            node = node,
                                            operations = tavernOperations,
                                            onOpenDevices = { showConnectSheet = true },
                                            onBack = { pop(runtimeStack) },
                                            initialPage = "setup",
                                        )
                                        "tavern-update" -> stsync.android.ui.EmbeddedSettingsPage(
                                            node = node,
                                            operations = tavernOperations,
                                            onOpenDevices = { showConnectSheet = true },
                                            onBack = { pop(runtimeStack) },
                                            initialPage = "setup",
                                            initialSetupTaskId = parsed.second,
                                        )
                                        else -> EnvironmentHomePage(
                                            operations = tavernOperations,
                                            runtimeMode = runtimeMode,
                                            onSelectRuntimeMode = { mode ->
                                                runtimeMode = mode
                                                preferences.runtimeMode = mode
                                            },
                                            termuxStatus = termuxStatus,
                                            termuxProxyStatus = termuxProxyState,
                                            onOpenTermux = { runtimeStack.add("termux") },
                                            onGoHome = { section = "tavern" },
                                            onOpenTavernConfig = { runtimeStack.add("tavern-config") },
                                            onReplaceTavern = { runtimeStack.add("tavern-replace") },
                                            onOpenUpdateProgress = { taskId ->
                                                if (taskId.isNotEmpty()) runtimeStack.add(route("tavern-update", taskId))
                                            },
                                        )
                                    }
                                    else -> when (parsed.first) {
                                        "network" -> stsync.android.ui.NetworkSettingsPage(
                                            onBack = { pop(settingsStack) },
                                        )
                                        "advanced" -> stsync.android.ui.AdvancedSettingsPage(
                                            onBack = { pop(settingsStack) },
                                        )
                                        "appearance" -> AppearanceSettingsPage(
                                            colorPreset = colorPreset,
                                            onColorPresetChange = { chosen ->
                                                colorPreset = chosen
                                                preferences.colorPreset = chosen.key
                                            },
                                            themeMode = themeMode,
                                            onThemeModeChange = { chosen ->
                                                themeMode = chosen
                                                preferences.themeMode = chosen.key
                                            },
                                            liquidGlassEnabled = uiMaterial == UiMaterial.Glass,
                                            onLiquidGlassChange = { enabled ->
                                                uiMaterial = if (enabled) UiMaterial.Glass else UiMaterial.Classic
                                                preferences.material = if (enabled) AppPreferences.MATERIAL_GLASS else AppPreferences.MATERIAL_CLASSIC
                                            },
                                            onBack = { pop(settingsStack) },
                                        )
                                        "install_history" -> stsync.android.ui.InstallHistoryPage(
                                            node = node,
                                            refreshEpoch = installHistoryEpoch,
                                            onBack = { pop(settingsStack) },
                                            onOpenDetail = { taskId -> settingsStack.add(route("install_detail", taskId)) },
                                            onOpenBootstrapDetail = { jobId -> settingsStack.add(route("bootstrap_detail", jobId)) },
                                        )
                                        "runtime_history" -> stsync.android.ui.RuntimeHistoryPage(
                                            refreshEpoch = runtimeHistoryEpoch,
                                            onBack = { pop(settingsStack) },
                                            onOpenDetail = { taskId -> settingsStack.add(route("runtime_detail", taskId)) },
                                        )
                                        "install_detail" -> stsync.android.ui.InstallRecordDetailPage(
                                            taskId = parsed.second,
                                            onBack = { pop(settingsStack) },
                                        )
                                        "bootstrap_detail" -> stsync.android.ui.BootstrapRecordDetailPage(
                                            node = node,
                                            jobId = parsed.second,
                                            onBack = { pop(settingsStack) },
                                        )
                                        "runtime_detail" -> stsync.android.ui.RuntimeRecordDetailPage(
                                            taskId = parsed.second,
                                            onBack = { pop(settingsStack) },
                                        )
                                        "help" -> HelpSettingsPage(
                                            developerModeEnabled = developerModeEnabled,
                                            onDeveloperModeChange = { enabled ->
                                                developerModeEnabled = enabled
                                                preferences.developerModeEnabled = enabled
                                            },
                                            strictLanOnly = strictLanOnly,
                                            onStrictLanOnlyChange = { enabled ->
                                                strictLanOnly = enabled
                                                preferences.strictLanOnly = enabled
                                            },
                                            onBack = { pop(settingsStack) },
                                            onOpenPermissions = { settingsStack.add("permissions") },
                                            onOpenLicenses = { settingsStack.add("licenses") },
                                            onDiagnostics = { settingsStack.add("diagnostics") },
                                        )
                                        "permissions" -> AppPermissionsPage(
                                            onBack = { pop(settingsStack) },
                                        )
                                        "licenses" -> stsync.android.ui.OpenSourceLicensesPage(
                                            onBack = { pop(settingsStack) },
                                        )
                                        "storage" -> StorageManagementPage(
                                            node = node,
                                            onBack = { pop(settingsStack) },
                                            onDeleteTavernInstance = {
                                                kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                                                    runCatching { EmbeddedHost.stop(this@MainActivity) }
                                                    runCatching { EmbeddedHost.cancelTool(this@MainActivity) }
                                                    val deadline = android.os.SystemClock.elapsedRealtime() + 8_000L
                                                    val am = getSystemService(android.app.ActivityManager::class.java)
                                                    while (android.os.SystemClock.elapsedRealtime() < deadline) {
                                                        val alive = am?.runningAppProcesses.orEmpty().any {
                                                            it.uid == android.os.Process.myUid() &&
                                                                it.processName == "${packageName}:tavern"
                                                        }
                                                        if (!alive) break
                                                        kotlinx.coroutines.delay(150L)
                                                    }
                                                    val stillAlive = am?.runningAppProcesses.orEmpty().any {
                                                        it.uid == android.os.Process.myUid() &&
                                                            it.processName == "${packageName}:tavern"
                                                    }
                                                    if (stillAlive) {
                                                        return@withContext "酒馆仍在停止中，未能删除文件，请稍后重试。"
                                                    }
                                                    val deleted = runCatching {
                                                        RuntimeLease.exclusive(this@MainActivity) {
                                                            java.io.File(filesDir, "embedded").deleteRecursively()
                                                            java.io.File(filesDir, "setup").deleteRecursively()
                                                        }
                                                    }
                                                    if (deleted.isFailure) {
                                                        return@withContext "酒馆仍在运行或部署中，未能删除文件，请稍后重试。"
                                                    }
                                                    runCatching {
                                                        RuntimeStore(this@MainActivity, "embedded").update {
                                                            it.copy(
                                                                managed = false,
                                                                state = "not_prepared",
                                                                desiredState = "stopped",
                                                                httpReady = false,
                                                                processId = null,
                                                                processStartTicks = "",
                                                                installPath = "",
                                                                dataRoot = "",
                                                                version = "",
                                                                source = "",
                                                                commit = "",
                                                                recoveryPath = "",
                                                                accessUri = "",
                                                            )
                                                        }
                                                    }
                                                    "已删除手机上的酒馆及数据。"
                                                }
                                            },
                                            onDeleteAllSyncFiles = {
                                                kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                                                    runCatching { node.bootstrap.cancel() }
                                                    val bootstrapIdle = runCatching {
                                                        node.bootstrap.awaitIdle(5_000L)
                                                    }.getOrDefault(false) && !node.bootstrap.isActive()
                                                    java.io.File(filesDir, "receive").deleteRecursively()
                                                    java.io.File(filesDir, "receive-manifests").deleteRecursively()
                                                    java.io.File(filesDir, "paired-whole-files-v1").deleteRecursively()
                                                    java.io.File(filesDir, "paired-sync-journal").deleteRecursively()
                                                    java.io.File(filesDir, "instance-bootstrap").deleteRecursively()
                                                    if (bootstrapIdle) {
                                                        runCatching { deleteDatabase("instance-bootstrap.db") }
                                                        "已清除所有同步与迁移缓存文件。"
                                                    } else {
                                                        "已清除同步缓存目录，但仍有迁移任务正在停止，数据库暂未删除，请稍后重试。"
                                                    }
                                                }
                                            },
                                        )
                                        "diagnostics" -> DiagnosticsPage(node, onBack = { pop(settingsStack) })
                                        else -> SettingsHomePage(
                                            colorPreset = colorPreset,
                                            themeMode = themeMode,
                                            liquidGlassEnabled = uiMaterial == UiMaterial.Glass,
                                            onOpen = { destination ->
                                                if (destination == "install_history") installHistoryEpoch++
                                                if (destination == "runtime_history") runtimeHistoryEpoch++
                                                settingsStack.add(destination)
                                            },
                                        )
                                    }
                                }
                            }
                        }
                        }
                        if (!isGlass) {
                            if (atRoot) AppBottomNavigation(
                                selected = section,
                                attentionCount = pendingAttention,
                                onSelect = { section = it },
                            )
                            else Spacer(Modifier.fillMaxWidth().navigationBarsPadding())
                        }
                        }
                        if (isGlass && atRoot) {
                            AppBottomNavigation(
                                selected = section,
                                attentionCount = pendingAttention,
                                onSelect = { section = it },
                                modifier = Modifier
                                    .align(androidx.compose.ui.Alignment.BottomCenter)
                                    .navigationBarsPadding(),
                            )
                        }
                    }
                }
                }

                LaunchedEffect(node) {
                    node.push.loadLocalTasks()
                    if (!diagnosticStart) node.start()
                }
                LaunchedEffect(Unit) {
                    if (!diagnosticStart && !preferences.onboardingCompleted) {
                        val managed = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                            runCatching { EmbeddedHost.snapshot(applicationContext).managed }.getOrDefault(false)
                        }
                        if (managed) {
                            preferences.onboardingCompleted = true
                        } else {
                            showOnboardingSheet = true
                        }
                    }
                }
                stsync.android.ui.ConnectComputerSheetOverlay(
                    visible = showConnectSheet,
                    node = node,
                    onDismiss = { showConnectSheet = false },
                )
                stsync.android.ui.OnboardingSheetOverlay(
                    visible = showOnboardingSheet,
                    themeMode = themeMode,
                    onThemeModeChange = { chosen ->
                        themeMode = chosen
                        preferences.themeMode = chosen.key
                    },
                    liquidGlassEnabled = uiMaterial == UiMaterial.Glass,
                    onLiquidGlassChange = { enabled ->
                        uiMaterial = if (enabled) UiMaterial.Glass else UiMaterial.Classic
                        preferences.material = if (enabled) AppPreferences.MATERIAL_GLASS else AppPreferences.MATERIAL_CLASSIC
                    },
                    colorPreset = colorPreset,
                    onColorPresetChange = { chosen ->
                        colorPreset = chosen
                        preferences.colorPreset = chosen.key
                    },
                    onSelectSource = { chosen ->
                        preferences.onboardingCompleted = true
                        showOnboardingSheet = false
                        section = "tavern"
                        pendingOnboardingSource = chosen
                    },
                    onDismiss = {
                        preferences.onboardingCompleted = true
                        showOnboardingSheet = false
                    },
                )
                stsync.android.ui.OverlayHost(overlayHostState)
                Box(Modifier.fillMaxSize().zIndex(35f)) {
                    SetupGuideOverlay(guideHostState)
                }
                }
                }
            }
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            disableForceDark(window.decorView)
        }
    }

    private fun submitTavernTask(operation: String, scope: kotlinx.coroutines.CoroutineScope) {
        termuxTaskWaitJob?.cancel()
        termuxTaskWaitJob = scope.launch {
            val submitted = TermuxProxyClient.submitOperation(applicationContext, operation)
            if (submitted == null) {
                termuxTavernState = termuxTavernState.copy(detail = "任务未能提交，请检查 Termux 授权和本机服务。")
                termuxTaskWaitJob = null
                return@launch
            }
            termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
            while (kotlinx.coroutines.currentCoroutineContext().isActive) {
                kotlinx.coroutines.delay(750)
                termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
                termuxTavernState = TermuxProxyClient.tavernStatus(applicationContext)
                val current = termuxBusinessTasks.firstOrNull { it.id == submitted.id }
                if (current == null || current.state in setOf("succeeded", "failed", "cancelled", "waiting_recovery")) break
            }
            termuxTavernLogs = TermuxProxyClient.tavernLogs(applicationContext)
            termuxTaskWaitJob = null
        }
    }

    override fun onResume() {
        super.onResume()
        termuxStatus = TermuxHost.inspect(applicationContext)
        lifecycleScope.launch {
            if (!termuxStatus.commandPermissionGranted) {
                termuxProxyState = TermuxProxyClient.stopAfterAuthorizationRevoked(applicationContext)
            }
            termuxTavernState = TermuxProxyClient.tavernStatus(applicationContext)
            termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
        }
    }
}

private fun disableForceDark(view: View) {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) return
    view.setForceDarkAllowed(false)
    if (view is ViewGroup) {
        for (index in 0 until view.childCount) disableForceDark(view.getChildAt(index))
    }
}

private fun route(name: String, argument: String = ""): String =
    if (argument.isEmpty()) name else name + "|" + Uri.encode(argument)

private fun splitRoute(value: String): Pair<String, String> {
    val separator = value.indexOf('|')
    return if (separator < 0) value to "" else value.substring(0, separator) to Uri.decode(value.substring(separator + 1))
}

private fun pop(stack: SnapshotStateList<String>) {
    if (stack.size > 1) stack.removeAt(stack.lastIndex)
}

private fun routeStackSaver(): Saver<SnapshotStateList<String>, Any> =
    listSaver(
        save = { it.toList() },
        restore = { saved -> mutableStateListOf<String>().apply { addAll(saved) } },
    )
