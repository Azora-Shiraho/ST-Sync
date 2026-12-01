package stsync.android.ui

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.os.Handler
import android.os.Looper
import java.net.Inet4Address
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import stsync.android.NativeNode

@Composable
fun DevicePage(
    node: NativeNode,
    onAddDevice: () -> Unit,
    onOpenDetail: (String) -> Unit,
    onOpenTask: (String) -> Unit,
) {
    val status by node.status.collectAsState()
    val push by node.push.stateFlow.collectAsState()
    val palette = LocalGlassPalette.current
    var showConnectionMenu by remember { mutableStateOf(false) }
    var showAddInstructions by remember { mutableStateOf(false) }

    val confirming = status.pendingPeer.isNotEmpty()
    val connected = status.connectedPeer.isNotEmpty()
    val waitingForConnection = status.port > 0 && !status.preparing && !connected && !confirming
    val addresses = rememberConnectionAddresses(if (waitingForConnection) status.port else 0)
    val context = LocalContext.current
    val (statusText, statusTone, summary) = when {
        confirming -> Triple("等待确认", StatusTone.Waiting, "核对电脑名称和确认码后再允许连接。")
        status.preparing -> Triple("正在准备", StatusTone.Waiting, "正在打开此设备的连接服务。")
        connected -> Triple("已连接", StatusTone.Connected, "电脑已连接到这部手机。")
        status.certificateIssue.isNotEmpty() -> Triple("证书校验失败", StatusTone.Error, status.certificateIssue)
        status.port == 0 -> Triple("已暂停", StatusTone.Idle, "添加电脑时会按需打开连接服务。")
        else -> Triple("等待电脑", StatusTone.Waiting, "在电脑端选择这部手机即可连接。")
    }

    GlassScaffold(
        title = "同步",
        actions = {
            GlassTextButton(text = "添加电脑", onClick = {
                if (status.port == 0) onAddDevice() else showAddInstructions = true
            })
        },
    ) {
        if (confirming) {
            SectionHeader("连接请求")
            ListGroup {
                Column(
                    modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 20.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    Text(
                        text = status.pendingName,
                        style = MaterialTheme.typography.titleLarge,
                        color = palette.textPrimary,
                    )
                    Spacer(Modifier.height(8.dp))
                    Text(
                        text = "核对电脑上显示的确认码，两端一致后再允许连接。",
                        style = MaterialTheme.typography.bodyMedium,
                        color = palette.textSecondary,
                    )
                    if (status.confirmationCode.isNotEmpty()) {
                        Spacer(Modifier.height(20.dp))
                        CodeGrid(status.confirmationCode)
                        Spacer(Modifier.height(20.dp))
                        GlassPrimaryButton(
                            text = "允许",
                            onClick = { node.confirm(true, status.pendingPeer, status.confirmationCode) },
                            modifier = Modifier.fillMaxWidth(),
                        )
                    } else {
                        Spacer(Modifier.height(16.dp))
                        Text(
                            text = "目前无法核对连接信息。请在电脑更新应用后重新发起连接。",
                            style = MaterialTheme.typography.bodySmall,
                            color = palette.danger,
                        )
                    }
                    Spacer(Modifier.height(8.dp))
                    GlassTextButton(
                        text = "取消",
                        danger = true,
                        onClick = { node.confirm(false, status.pendingPeer, status.confirmationCode) },
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            }
            return@GlassScaffold
        }

        val heroShape = RoundedCornerShape(26.dp)
        val heroBrush = Brush.verticalGradient(
            colors = if (palette.dark) {
                listOf(palette.contentTint, palette.accent.copy(alpha = 0.14f))
            } else {
                listOf(palette.contentTint, palette.accent.copy(alpha = 0.05f))
            },
        )
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .clip(heroShape)
                .background(heroBrush)
                .border(1.dp, palette.hairline, heroShape)
                .padding(20.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Box(
                    modifier = Modifier
                        .size(48.dp)
                        .clip(RoundedCornerShape(15.dp))
                        .background(palette.accent.copy(alpha = if (palette.dark) 0.22f else 0.10f)),
                    contentAlignment = Alignment.Center,
                ) {
                    SetupLineIcon(SetupGlyph.Sync, Modifier.size(24.dp))
                }
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                    Text(
                        text = if (connected) node.peerName(status.connectedPeer) else statusText,
                        style = MaterialTheme.typography.titleLarge,
                        color = palette.textPrimary,
                    )
                    Text(
                        text = summary,
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textSecondary,
                    )
                }
                StateChip(statusText, statusTone)
            }
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                GlassPrimaryButton(
                    text = if (status.port == 0) "开启局域网发现" else if (connected) "添加新电脑" else "查看配对步骤",
                    onClick = {
                        if (status.port == 0) onAddDevice() else showAddInstructions = true
                    },
                    modifier = Modifier.weight(1f),
                )
                if (status.port != 0) {
                    GlassSecondaryButton(
                        text = "暂停发现",
                        onClick = { node.close() },
                    )
                }
            }
        }

        if (waitingForConnection && addresses.isNotEmpty()) {
            SectionHeader("手动连接")
            ListGroup {
                Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 12.dp)) {
                    Text("电脑未找到手机时，可输入以下地址连接。",
                        style = MaterialTheme.typography.bodySmall, color = palette.textSecondary)
                    addresses.forEach { address ->
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Text(address, modifier = Modifier.weight(1f),
                                style = MaterialTheme.typography.bodyMedium, color = palette.textPrimary)
                            GlassTextButton("复制", onClick = {
                                context.getSystemService(ClipboardManager::class.java)
                                    .setPrimaryClip(ClipData.newPlainText("手机连接地址", address))
                            })
                        }
                    }
                }
            }
        }

        SectionHeader("电脑")
        ListGroup {
            if (status.peers.isEmpty()) {
                EmptyState("尚未连接电脑。点击“添加设备”，再从电脑端选择这部手机。")
            } else {
                status.peers.forEachIndexed { index, peer ->
                    if (index > 0) RowDivider()
                    val isConnected = status.connectedPeer == peer
                    ListRow(
                        title = node.peerName(peer),
                        subtitle = if (isConnected) "当前已连接" else node.lastSeen(peer),
                        onClick = { onOpenDetail(peer) },
                        trailing = {
                            androidx.compose.foundation.layout.Column(horizontalAlignment = Alignment.End) {
                                StateChip(
                                    text = if (isConnected) "已连接" else "已断开",
                                    tone = if (isConnected) StatusTone.Connected else StatusTone.Idle,
                                )
                                Spacer(Modifier.height(2.dp))
                                TrailingChevron()
                            }
                        },
                    )
                }
            }
        }

        if (push.currentPath.isNotEmpty()) {
            SectionHeader("正在进行")
            ListGroup {
                val fraction = if (push.currentTotal > 0) {
                    (push.currentTransferred.toDouble() / push.currentTotal.toDouble()).coerceIn(0.0, 1.0)
                } else 0.0
                ListRow(
                    title = push.currentPath.substringAfterLast('/'),
                    subtitle = push.peerName.ifEmpty { "电脑" } + " · 接收中 · " + (fraction * 100).toInt() + "%",
                    onClick = { onOpenTask(push.currentTaskId) },
                    trailing = { TrailingChevron() },
                )
            }
        }
    }

    if (showAddInstructions) {
        AlertDialog(
            onDismissRequest = { showAddInstructions = false },
            title = { Text("添加设备") },
            text = { Text("此手机已准备好接受连接。请在电脑端选择这部手机，并核对两端显示的确认码。") },
            confirmButton = {
                TextButton(onClick = { showAddInstructions = false }) { Text("知道了") }
            },
        )
    }
}

@Composable
private fun rememberConnectionAddresses(port: Int): List<String> {
    val context = LocalContext.current.applicationContext
    var addresses by remember(port) { mutableStateOf(emptyList<String>()) }
    DisposableEffect(context, port) {
        val connectivity = context.getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager
        val networks = mutableMapOf<Network, List<String>>()
        var active = true
        fun refresh(network: Network, properties: LinkProperties? = connectivity.getLinkProperties(network)) {
            if (!active) return
            val capabilities = connectivity.getNetworkCapabilities(network)
            val local = capabilities != null && !capabilities.hasTransport(NetworkCapabilities.TRANSPORT_VPN) &&
                (capabilities.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) ||
                    capabilities.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET))
            networks[network] = if (local) properties?.linkAddresses.orEmpty().mapNotNull {
                val address = it.address
                if (address is Inet4Address && !address.isLoopbackAddress && !address.isLinkLocalAddress &&
                    !address.isAnyLocalAddress) "${address.hostAddress}:$port" else null
            } else emptyList()
            addresses = networks.values.flatten().distinct().sorted()
        }
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) = refresh(network)
            override fun onLinkPropertiesChanged(network: Network, properties: LinkProperties) = refresh(network, properties)
            override fun onCapabilitiesChanged(network: Network, capabilities: NetworkCapabilities) = refresh(network)
            override fun onLost(network: Network) {
                if (!active) return
                networks.remove(network)
                addresses = networks.values.flatten().distinct().sorted()
            }
        }
        if (port > 0) {
            val request = NetworkRequest.Builder().clearCapabilities()
                .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                .addTransportType(NetworkCapabilities.TRANSPORT_ETHERNET).build()
            connectivity.registerNetworkCallback(request, callback, Handler(Looper.getMainLooper()))
            connectivity.allNetworks.forEach { refresh(it) }
        }
        onDispose {
            active = false
            if (port > 0) connectivity.unregisterNetworkCallback(callback)
        }
    }
    return addresses
}
