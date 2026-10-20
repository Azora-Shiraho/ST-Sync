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
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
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
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.lifecycleScope
import stsync.android.ui.AccessibilitySettingsPage
import stsync.android.ui.ActivityPage
import stsync.android.ui.AuroraBackground
import stsync.android.ui.AppBottomNavigation
import stsync.android.ui.AppearanceSettingsPage
import stsync.android.ui.DeviceDetailPage
import stsync.android.ui.DevicePage
import stsync.android.ui.DiagnosticsPage
import stsync.android.ui.GlassTheme
import stsync.android.ui.ReceivePage
import stsync.android.ui.RuntimeSettingsPage
import stsync.android.ui.SettingsHomePage
import stsync.android.ui.TaskDetailPage
import stsync.android.ui.HelpSettingsPage
import stsync.android.ui.UiMaterial
import kotlinx.coroutines.launch
import kotlinx.coroutines.Job

class NativeNodeViewModel(application: Application) : AndroidViewModel(application) {
    val node = NativeNode(application)

    override fun onCleared() {
        node.release()
        super.onCleared()
    }
}

class MainActivity : ComponentActivity() {
    private val nodeModel: NativeNodeViewModel by viewModels()
    private var termuxStatus by mutableStateOf(
        TermuxHost.Status(
            installed = false,
            serviceAvailable = false,
            commandPermissionGranted = false,
            versionName = null,
            title = "正在检查",
            description = "正在读取本机 Termux 能力。",
        ),
    )
    private var termuxCommandText by mutableStateOf("尚未提交测试命令")
    private var termuxCommandJob: Job? = null
    private var termuxProxyState by mutableStateOf(TermuxProxyStatus(false, false, "代理尚未检查。"))
    private var termuxBusinessTasks by mutableStateOf<List<TermuxBusinessTask>>(emptyList())

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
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
            var material by remember {
                mutableStateOf(
                    if (preferences.material == AppPreferences.MATERIAL_GLASS) UiMaterial.Glass
                    else UiMaterial.Classic,
                )
            }
            val node = nodeModel.node
            GlassTheme(material = material) {
                var section by rememberSaveable {
                    mutableStateOf(if (diagnosticStart) "settings" else "devices")
                }
                val deviceStack = rememberSaveable(saver = routeStackSaver()) {
                    mutableStateListOf("devices")
                }
                val activityStack = rememberSaveable(saver = routeStackSaver()) {
                    mutableStateListOf("activity")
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
                    "activity" -> activityStack
                    "settings" -> settingsStack
                    else -> deviceStack
                }
                BackHandler(enabled = section != "devices" || currentStack.size > 1) {
                    if (currentStack.size > 1) currentStack.removeAt(currentStack.lastIndex)
                    else section = "devices"
                }

                AuroraBackground {
                    Column(Modifier.fillMaxSize()) {
                        Box(Modifier.weight(1f).fillMaxWidth()) {
                            val currentRoute = currentStack.lastOrNull() ?: when (section) {
                                "activity" -> "activity"
                                "settings" -> "settings"
                                else -> "devices"
                            }
                            stateHolder.SaveableStateProvider(currentRoute) {
                                val parsed = splitRoute(currentRoute)
                                when (section) {
                                    "devices" -> when (parsed.first) {
                                        "device-detail" -> DeviceDetailPage(
                                            node = node,
                                            peer = parsed.second,
                                            onReceive = { deviceStack.add(route("receive", parsed.second)) },
                                            onOpenTask = { taskId ->
                                                if (taskId.isNotEmpty()) activityStack.add(route("task", taskId))
                                                section = "activity"
                                            },
                                            onOpenActivity = { section = "activity" },
                                            onBack = { pop(deviceStack) },
                                        )
                                        "receive" -> ReceivePage(
                                            node = node,
                                            sourcePeer = parsed.second,
                                            onBack = { pop(deviceStack) },
                                            onOpenTask = { taskId ->
                                                if (taskId.isNotEmpty()) activityStack.add(route("task", taskId))
                                                section = "activity"
                                            },
                                        )
                                        else -> DevicePage(
                                            node = node,
                                            onAddDevice = { node.start() },
                                            onOpenDetail = { peer -> deviceStack.add(route("device-detail", peer)) },
                                            onOpenTask = { taskId ->
                                                if (taskId.isNotEmpty()) activityStack.add(route("task", taskId))
                                                section = "activity"
                                            },
                                        )
                                    }
                                    "activity" -> when (parsed.first) {
                                        "task" -> TaskDetailPage(
                                            node = node,
                                            taskId = parsed.second,
                                            onBack = { pop(activityStack) },
                                            onOpenDevice = { peer ->
                                                if (peer.isNotEmpty()) deviceStack.add(route("device-detail", peer))
                                                section = "devices"
                                            },
                                        )
                                        else -> ActivityPage(
                                            node = node,
                                            onOpenTask = { taskId -> activityStack.add(route("task", taskId)) },
                                            onRefresh = {
                                                node.push.loadLocalTasks()
                                                node.push.queryRemoteTasks()
                                            },
                                        )
                                    }
                                    else -> when (parsed.first) {
                                        "appearance" -> AppearanceSettingsPage(
                                            material = material,
                                            onMaterialChange = { chosen ->
                                                material = chosen
                                                preferences.material = if (chosen == UiMaterial.Classic) {
                                                    AppPreferences.MATERIAL_CLASSIC
                                                } else AppPreferences.MATERIAL_GLASS
                                            },
                                            onBack = { pop(settingsStack) },
                                        )
                                        "accessibility" -> AccessibilitySettingsPage(
                                            onBack = { pop(settingsStack) },
                                            onOpenSystemSettings = {
                                                startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS))
                                            },
                                        )
                                        "runtime" -> RuntimeSettingsPage(
                                            status = termuxStatus,
                                            proxyStatus = termuxProxyState,
                                            businessTasks = termuxBusinessTasks,
                                            onRefresh = { termuxStatus = TermuxHost.inspect(applicationContext) },
                                            onRefreshTasks = {
                                                coroutineScope.launch {
                                                    termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
                                                }
                                            },
                                            onSubmitRuntimeInspection = {
                                                coroutineScope.launch {
                                                    TermuxProxyClient.submitRuntimeInspection(applicationContext)
                                                    termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
                                                }
                                            },
                                            onCancelBusinessTask = { taskId ->
                                                coroutineScope.launch {
                                                    TermuxProxyClient.cancelTask(applicationContext, taskId)
                                                    termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
                                                }
                                            },
                                            commandText = termuxCommandText,
                                            onRequestCommandPermission = {
                                                permissionLauncher.launch(TermuxHost.RUN_COMMAND_PERMISSION)
                                            },
                                            onOpenTermux = {
                                                packageManager.getLaunchIntentForPackage(TermuxHost.PACKAGE_NAME)?.let(::startActivity)
                                            },
                                            onRunProbe = { probe ->
                                                termuxCommandJob?.cancel()
                                                termuxCommandJob = coroutineScope.launch {
                                                    var submitted = false
                                                    termuxCommandText = "正在提交固定测试命令"
                                                    try {
                                                        val result = TermuxCommandClient.runProbe(
                                                            applicationContext,
                                                            probe,
                                                            timeoutMillis = if (probe == TermuxHost.Probe.BOUNDED_TIMEOUT) 1_000 else 15_000,
                                                            onSubmitted = {
                                                                submitted = true
                                                                termuxCommandText = "命令已提交，正在等待回执"
                                                            },
                                                        )
                                                        termuxCommandText = when {
                                                            result.errorCode != null && result.errorCode != -1 ->
                                                                when {
                                                                    result.errorMessage.contains("executable regular file not found", ignoreCase = true) ->
                                                                        "已收到失败回执：Termux 找不到请求的命令入口。"
                                                                    result.errorMessage.contains("allow-external-apps", ignoreCase = true) ->
                                                                        "Termux 未允许外部应用调用，请检查 Termux 设置。"
                                                                    else -> "Termux 无法启动命令（错误码 ${result.errorCode}），详情见开发诊断。"
                                                                }
                                                            result.errorMessage.isNotEmpty() -> "命令服务失败：${result.errorMessage}"
                                                            result.exitCode == 0 -> "命令已完成 · 退出状态 0\n${result.stdout.trim()}"
                                                            result.exitCode != null -> "命令已完成 · 退出状态 ${result.exitCode}\n${result.stderr.trim()}"
                                                            else -> "收到回执，但缺少退出状态"
                                                        }
                                                    } catch (_: kotlinx.coroutines.TimeoutCancellationException) {
                                                        termuxCommandText = "本机等待超时；受限测试进程会在 Termux 端 3 秒后自行结束"
                                                    } catch (_: kotlinx.coroutines.CancellationException) {
                                                        termuxCommandText = if (submitted) {
                                                            "已停止等待回执；受限测试进程会在 Termux 端 3 秒后自行结束"
                                                        } else "已取消命令提交"
                                                    } catch (error: Exception) {
                                                        termuxCommandText = "Termux 调用失败：${error.javaClass.simpleName}"
                                                    }
                                                }
                                            },
                                            onCancelProbe = {
                                                termuxCommandJob?.cancel()
                                                termuxCommandJob = null
                                            },
                                            onEnsureProxy = {
                                                termuxProxyState = TermuxProxyStatus(false, false, "正在启动或复用本机代理。")
                                                coroutineScope.launch {
                                                    termuxProxyState = runCatching { TermuxProxyClient.ensure(applicationContext) }
                                                        .getOrElse { TermuxProxyStatus(false, false, "代理检查失败：${it.javaClass.simpleName}") }
                                                    if (termuxProxyState.ready) {
                                                        termuxBusinessTasks = TermuxProxyClient.queryTasks(applicationContext)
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
                                            onBack = { pop(settingsStack) },
                                        )
                                        "help" -> HelpSettingsPage(
                                            onBack = { pop(settingsStack) },
                                            onDiagnostics = { settingsStack.add("diagnostics") },
                                        )
                                        "diagnostics" -> DiagnosticsPage(node, onBack = { pop(settingsStack) })
                                        else -> SettingsHomePage(
                                            material = material,
                                            onOpen = { destination -> settingsStack.add(destination) },
                                        )
                                    }
                                }
                            }
                        }
                        val tasks = push.localTasks + push.remoteTasks
                        val pendingAttention = tasks
                            .distinctBy { it.taskId.ifEmpty { it.path + it.updatedUtc } }
                            .count { it.state == "failed" || it.state == "interrupted" }
                        AppBottomNavigation(
                            selected = section,
                            attentionCount = pendingAttention,
                            onSelect = { section = it },
                        )
                    }
                }

                LaunchedEffect(node) {
                    node.push.loadLocalTasks()
                    if (!diagnosticStart) node.start()
                }
            }
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            disableForceDark(window.decorView)
        }
    }

    override fun onResume() {
        super.onResume()
        termuxStatus = TermuxHost.inspect(applicationContext)
        if (!termuxStatus.commandPermissionGranted) {
            lifecycleScope.launch {
                termuxProxyState = TermuxProxyClient.stopAfterAuthorizationRevoked(applicationContext)
            }
        }
    }
}

private fun disableForceDark(view: View) {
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
