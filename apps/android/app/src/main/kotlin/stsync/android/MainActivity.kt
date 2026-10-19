package stsync.android

import android.content.Context
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import stsync.bridge.OnDeviceCheck
import stsync.bridge.StsyncBridge

// P0 shell: it proves the native side is reachable from the application layer
// through the JNI bridge and runs the shared-sample verification on the device.
// The interface stage replaces this screen.
class MainActivity : ComponentActivity() {
    private lateinit var nativeNode: NativeNode

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        nativeNode = NativeNode(applicationContext)
        setContent {
            MaterialTheme {
                Surface(modifier = Modifier.fillMaxSize()) {
                    BridgeStatusScreen(applicationContext, nativeNode)
                }
            }
        }
    }
    override fun onDestroy() {
        nativeNode.close()
        super.onDestroy()
    }
}

// Result of one attempt to reach the shared core through the JNI bridge.
private data class BridgeStatus(
    val connected: Boolean,
    val protocol: String,
    val build: String,
    val capabilities: Int,
    val detail: String?,
)

@Composable
private fun BridgeStatusScreen(context: Context, nativeNode: NativeNode) {
    val status = remember { readBridgeStatus() }
    var summary by remember { mutableStateOf<OnDeviceCheck.Summary?>(null) }
    var running by remember { mutableStateOf(true) }
    var runCount by remember { mutableIntStateOf(0) }
    val node by nativeNode.status.collectAsState()

    LaunchedEffect(runCount) {
        running = true
        summary = withContext(Dispatchers.IO) { OnDeviceCheck.run(context) }
        running = false
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .safeDrawingPadding()
            .verticalScroll(rememberScrollState())
            .padding(24.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(
            text = stringResource(R.string.app_name),
            style = MaterialTheme.typography.headlineSmall,
        )
        Text(text = if (status.connected) "native bridge: connected" else "native bridge: unavailable")
        Text(text = "protocol: ${status.protocol}")
        Text(text = "known capabilities: ${status.capabilities}")
        Text(text = status.build, style = MaterialTheme.typography.bodySmall)
        status.detail?.let { detail ->
            Text(text = detail, style = MaterialTheme.typography.bodySmall)
        }

        HorizontalDivider(modifier = Modifier.padding(vertical = 12.dp))

        val current = summary
        when {
            running -> Text(text = "设备侧核对：进行中…")
            current == null -> Text(text = "设备侧核对：未取得结果")
            else -> Text(
                text = "设备侧核对：通过 ${current.passed} 项 / 失败 ${current.failed} 项" +
                    "（共 ${current.total} 项）",
            )
        }
        current?.failures?.take(8)?.forEach { failure ->
            Text(text = "· $failure", style = MaterialTheme.typography.bodySmall)
        }
        current?.let { result ->
            Text(text = "报告：${result.reportPath}", style = MaterialTheme.typography.bodySmall)
        }
        Button(
            onClick = { runCount += 1 },
            enabled = !running,
            modifier = Modifier.padding(top = 12.dp),
        ) {
            Text(text = "重新核对")
        }
        HorizontalDivider(modifier = Modifier.padding(vertical = 12.dp))
        Text(node.detail)
        if (node.port != 0) {
            Text("端口：${node.port}")
            SelectionContainer { Text("本机证书指纹：${node.fingerprint}", style = MaterialTheme.typography.bodySmall) }
        }
        if (node.pendingPeer.isNotEmpty()) {
            SelectionContainer { Text("对端证书指纹：${node.pendingPeer}", style = MaterialTheme.typography.bodySmall) }
            Button(onClick = { nativeNode.confirm(true) }) { Text("确认配对") }
            Button(onClick = { nativeNode.confirm(false) }) { Text("拒绝配对") }
        }
        Button(onClick = { nativeNode.start() }, enabled = node.port == 0) { Text("启动原生验证节点") }
        Button(onClick = { nativeNode.close() }, enabled = node.port != 0) { Text("停止节点") }
        node.peers.forEach { peer ->
            SelectionContainer { Text("已配对设备：$peer", style = MaterialTheme.typography.bodySmall) }
            Button(onClick = { nativeNode.revoke(peer) }) { Text("撤销配对 ${peer.take(12)}") }
        }
        Button(onClick = { nativeNode.resetUnpairedIdentity() }, enabled = node.port == 0 && node.peers.isEmpty()) {
            Text("清除未配对的验证身份")
        }
    }
}

private fun readBridgeStatus(): BridgeStatus = try {
    StsyncBridge.load()
    BridgeStatus(
        connected = true,
        protocol = StsyncBridge.protocolVersion(),
        build = StsyncBridge.nativeBuildInfo(),
        capabilities = StsyncBridge.knownCapabilities().size,
        detail = null,
    )
} catch (error: Throwable) {
    BridgeStatus(
        connected = false,
        protocol = "-",
        build = "-",
        capabilities = 0,
        detail = error.message ?: error.javaClass.simpleName,
    )
}
