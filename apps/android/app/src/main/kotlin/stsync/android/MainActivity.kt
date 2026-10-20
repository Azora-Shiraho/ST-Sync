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
import androidx.compose.runtime.saveable.Saver
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.saveable.rememberSaveableStateHolder
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshots.SnapshotStateList
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.ui.Modifier
import androidx.lifecycle.AndroidViewModel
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

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            window.decorView.setForceDarkAllowed(false)
        }
        termuxStatus = TermuxHost.inspect(applicationContext)
        val diagnosticStart = intent.getBooleanExtra("stsync.diagnostics", false)
        setContent {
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
                                            onRefresh = { termuxStatus = TermuxHost.inspect(applicationContext) },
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
