package stsync.android

import android.content.Context
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.TextButton
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Card
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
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

// Product connection UI with an explicitly entered development diagnostics screen.
class MainActivity : ComponentActivity() {
    private lateinit var nativeNode: NativeNode

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        nativeNode = NativeNode(applicationContext)
        setContent {
            MaterialTheme(colorScheme = if (isSystemInDarkTheme()) darkColorScheme() else lightColorScheme()) {
                Surface(modifier = Modifier.fillMaxSize()) {
                    ConnectionScreen(applicationContext, nativeNode, intent.getBooleanExtra("stsync.diagnostics", false))
                }
            }
        }
    }
    override fun onDestroy() {
        nativeNode.close()
        super.onDestroy()
    }
}

@Composable
private fun ConnectionScreen(context: Context, nativeNode: NativeNode, diagnosticStart: Boolean) {
    var diagnostics by remember { mutableStateOf(diagnosticStart) }
    var removePeer by remember { mutableStateOf<String?>(null) }
    var sharePeer by remember { mutableStateOf<String?>(null) }
    var shareError by remember { mutableStateOf<String?>(null) }
    val node by nativeNode.status.collectAsState()
    val folderPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        val peer = sharePeer
        if (uri != null && peer != null) {
            shareError = runCatching { nativeNode.shareFolder(peer, uri) }.exceptionOrNull()?.let {
                "无法访问此文件夹。请选择手机本地存储中的文件夹，并允许读取。"
            }
        }
        sharePeer = null
    }
    LaunchedEffect(Unit) { if (!diagnosticStart) nativeNode.start() }
    if (diagnostics) {
        Column(Modifier.fillMaxSize().safeDrawingPadding()) {
            TextButton(onClick = { diagnostics = false }) { Text("返回设备连接") }
            BridgeStatusScreen(context, nativeNode)
        }
    } else {
        Column(Modifier.fillMaxSize().safeDrawingPadding().verticalScroll(rememberScrollState()).padding(24.dp),
            verticalArrangement = Arrangement.spacedBy(16.dp)) {
            Text("设备连接", style = MaterialTheme.typography.headlineMedium)
            Text("在电脑上打开 ST-Sync，选择这部手机。首次连接需要在这里允许。")
            Card(Modifier.fillMaxWidth()) {
                Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    Text(node.detail, style = MaterialTheme.typography.titleMedium)
                    if (node.pendingPeer.isNotEmpty()) {
                        Text("${node.pendingName} 请求连接这部手机")
                        if (node.confirmationCode.isNotEmpty()) {
                            Text("请核对电脑上的确认码，两端一致后允许。不同请拒绝。")
                            Text(node.confirmationCode, style = MaterialTheme.typography.headlineSmall)
                            Button(onClick = { nativeNode.confirm(true, node.pendingPeer, node.confirmationCode) }) { Text("允许此电脑连接") }
                        } else {
                            Text("对方版本需要手动核对身份。请更新电脑应用，或打开开发诊断完成验证。")
                        }
                        TextButton(onClick = { nativeNode.confirm(false, node.pendingPeer, node.confirmationCode) }) { Text("拒绝连接") }
                    } else if (node.port == 0) {
                        Button(onClick = { nativeNode.start() }) { Text("允许电脑连接") }
                    } else {
                        Text(if (node.connectedPeer.isEmpty()) "请保持应用打开，并将两端连接到同一 Wi-Fi。" else "电脑已获准连接，下次会自动识别。")
                        TextButton(onClick = { nativeNode.close() }) { Text("暂停连接") }
                    }
                }
            }
            Text("共享内容", style = MaterialTheme.typography.titleLarge)
            Text("为每台电脑选择可读取的文件夹。接收内容会先校验并暂存，运行中的酒馆资料需要另行确认后部署。")
            shareError?.let { Text(it, color = MaterialTheme.colorScheme.error) }
            Text("已允许的电脑", style = MaterialTheme.typography.titleLarge)
            if (node.peers.isEmpty()) Text("连接确认后，电脑会出现在这里。")
            node.peers.forEach { peer ->
                Card(Modifier.fillMaxWidth()) {
                    Column(Modifier.padding(16.dp)) {
                        Text(nativeNode.peerName(peer), style = MaterialTheme.typography.titleMedium)
                        Text(if (node.connectedPeer == peer) "已连接" else "可重新连接")
                        Text("共享文件夹：${nativeNode.sharedName(peer)}")
                        TextButton(onClick = { sharePeer = peer; folderPicker.launch(null) }) { Text("选择同步内容") }
                        if (nativeNode.sharedName(peer) != "尚未选择") {
                            TextButton(onClick = {
                                shareError = runCatching { nativeNode.removeShare(peer) }.exceptionOrNull()?.let {
                                    "未能停止共享，请重试。"
                                }
                            }) { Text("停止共享") }
                        }
                        TextButton(onClick = { removePeer = peer }) { Text("移除设备") }
                    }
                }
            }
            Spacer(Modifier.height(8.dp))
            TextButton(onClick = { diagnostics = true }) { Text("开发诊断") }
        }
    }
    removePeer?.let { peer ->
        AlertDialog(onDismissRequest = { removePeer = null }, title = { Text("移除设备") },
            text = { Text("移除 ${nativeNode.peerName(peer)} 的连接权限。再次连接时需要重新允许，手机上的文件会保留。") },
            confirmButton = { TextButton(onClick = { nativeNode.revoke(peer); removePeer = null }) { Text("移除设备") } },
            dismissButton = { TextButton(onClick = { removePeer = null }) { Text("取消") } })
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
