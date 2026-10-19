package stsync.android

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import stsync.android.ui.DeviceDetailPage
import stsync.android.ui.DevicePage
import stsync.android.ui.DiagnosticsPage
import stsync.android.ui.GlassTheme
import stsync.android.ui.ReceivePage
import stsync.android.ui.SettingsPage
import stsync.android.ui.UiMaterial

// Native app shell: home, per-computer detail, computer-to-phone receiving,
// preferences and an explicitly opened development diagnostics screen.
class MainActivity : ComponentActivity() {
    private lateinit var nativeNode: NativeNode

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        nativeNode = NativeNode(applicationContext)
        val diagnosticStart = intent.getBooleanExtra("stsync.diagnostics", false)
        setContent {
            val preferences = remember { AppPreferences(applicationContext) }
            var material by remember {
                mutableStateOf(
                    if (preferences.material == AppPreferences.MATERIAL_GLASS) {
                        UiMaterial.Glass
                    } else {
                        UiMaterial.Classic
                    },
                )
            }
            GlassTheme(material = material) {
                var screen by remember {
                    mutableStateOf(if (diagnosticStart) Screen.Diagnostics else Screen.Device)
                }
                var detailPeer by remember { mutableStateOf("") }
                val goHome = { screen = Screen.Device }
                BackHandler(enabled = screen != Screen.Device) {
                    if (screen == Screen.Receive && detailPeer.isNotEmpty()) {
                        screen = Screen.Detail
                    } else {
                        screen = Screen.Device
                    }
                }
                Box(Modifier.fillMaxSize()) {
                    when (screen) {
                        Screen.Device -> DevicePage(
                            node = nativeNode,
                            onReceive = {
                                detailPeer = ""
                                screen = Screen.Receive
                            },
                            onSettings = { screen = Screen.Settings },
                            onOpenDetail = { peer ->
                                detailPeer = peer
                                screen = Screen.Detail
                            },
                            onDiagnostics = { screen = Screen.Diagnostics },
                        )
                        Screen.Detail -> DeviceDetailPage(
                            node = nativeNode,
                            peer = detailPeer,
                            onReceive = { screen = Screen.Receive },
                            onBack = { screen = Screen.Device },
                        )
                        Screen.Receive -> ReceivePage(nativeNode, onBack = {
                            if (detailPeer.isNotEmpty()) screen = Screen.Detail else goHome()
                        })
                        Screen.Settings -> SettingsPage(
                            material = material,
                            onMaterialChange = { chosen ->
                                material = chosen
                                preferences.material = if (chosen == UiMaterial.Classic) {
                                    AppPreferences.MATERIAL_CLASSIC
                                } else {
                                    AppPreferences.MATERIAL_GLASS
                                }
                            },
                            onDiagnostics = { screen = Screen.Diagnostics },
                            onBack = { screen = Screen.Device },
                        )
                        Screen.Diagnostics -> DiagnosticsPage(nativeNode, onBack = { screen = Screen.Device })
                    }
                }
                LaunchedEffect(Unit) {
                    if (!diagnosticStart) nativeNode.start()
                }
            }
        }
    }

    override fun onDestroy() {
        nativeNode.release()
        super.onDestroy()
    }

    private enum class Screen { Device, Detail, Receive, Settings, Diagnostics }
}
