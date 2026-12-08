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
import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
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
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import stsync.android.NativeNode
import stsync.android.PairedWholeEndpoint

@Composable
fun DevicePage(
    node: NativeNode,
    onAddDevice: () -> Unit,
    onOpenDetail: (String) -> Unit,
    onOpenTask: (String) -> Unit,
    title: String = "同步",
    onClose: (() -> Unit)? = null,
) {
    val status by node.status.collectAsState()
    val push by node.push.stateFlow.collectAsState()
    val palette = LocalGlassPalette.current
    val scope = rememberCoroutineScope()
    var syncRequestBusy by remember { mutableStateOf(false) }
    var syncRequestFeedback by remember { mutableStateOf("") }
    var pairedExpanded by remember { mutableStateOf(false) }

    val context = LocalContext.current
    var phoneHasTavern by remember { mutableStateOf(false) }
    val confirming = status.pendingPeer.isNotEmpty()
    val connected = status.connectedPeer.isNotEmpty()
    LaunchedEffect(connected, status.connectedPeer) {
        if (!connected) syncRequestFeedback = ""
        phoneHasTavern = withContext(Dispatchers.IO) {
            runCatching { stsync.android.EmbeddedHost.snapshot(context.applicationContext).managed }.getOrDefault(false)
        }
    }
    val waitingForConnection = status.port > 0 && !status.preparing && !connected && !confirming
    val addresses = rememberConnectionAddresses(if (waitingForConnection) status.port else 0)
    val (statusText, statusTone, summary) = when {
        confirming -> Triple("等待确认", StatusTone.Waiting, "核对两端确认码")
        status.preparing -> Triple("准备中", StatusTone.Waiting, "")
        connected -> Triple("已连接", StatusTone.Connected, "")
        status.certificateIssue.isNotEmpty() -> Triple("证书异常", StatusTone.Error, status.certificateIssue)
        status.port == 0 -> Triple("未开启", StatusTone.Idle, "")
        else -> Triple("等待连接", StatusTone.Waiting, "在电脑端「连接手机」中选择本机")
    }

    val body: @Composable ColumnScope.() -> Unit = body@{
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
            return@body
        }

        val heroShape = RoundedCornerShape(22.dp)
        val material = LocalUiMaterial.current
        val heroBg = if (material == UiMaterial.Classic) palette.solidSurface else palette.contentTint
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .clip(heroShape)
                .background(heroBg)
                .border(1.dp, palette.hairline, heroShape)
                .padding(20.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                val iconTint = when {
                    connected || waitingForConnection -> palette.accent
                    else -> palette.textSecondary
                }
                val iconBg = when {
                    connected || waitingForConnection -> palette.accent.copy(alpha = if (palette.dark) 0.22f else 0.10f)
                    else -> palette.textSecondary.copy(alpha = if (palette.dark) 0.16f else 0.08f)
                }
                Box(
                    modifier = Modifier
                        .size(48.dp)
                        .clip(RoundedCornerShape(15.dp))
                        .background(iconBg),
                    contentAlignment = Alignment.Center,
                ) {
                    when {
                        connected -> SharedIcon(
                            id = SharedIconId.Sync,
                            tint = iconTint,
                            size = 24.dp,
                        )
                        waitingForConnection && !LocalReducedMotion.current -> {
                            LanCastWaitingIcon(tint = iconTint, size = 24.dp)
                        }
                        else -> SharedIcon(
                            id = SharedIconId.LanRadar,
                            tint = iconTint,
                            size = 24.dp,
                        )
                    }
                }
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                    Text(
                        text = if (connected) node.peerName(status.connectedPeer) else statusText,
                        style = MaterialTheme.typography.titleLarge,
                        color = palette.textPrimary,
                    )
                    if (status.certificateIssue.isNotEmpty() || summary.isNotEmpty()) {
                        Text(
                            text = if (status.certificateIssue.isNotEmpty()) status.certificateIssue else summary,
                            style = MaterialTheme.typography.bodySmall,
                            color = if (status.certificateIssue.isNotEmpty()) palette.danger else palette.textSecondary,
                        )
                    }
                }
                if (connected) {
                    StateChip(statusText, statusTone)
                }
            }
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                if (status.port == 0) {
                    GlassPrimaryButton(
                        text = "开启局域网发现",
                        onClick = onAddDevice,
                        modifier = Modifier.weight(1f),
                    )
                } else if (connected) {
                    if (PairedWholeEndpoint.LIVE) {
                        GlassPrimaryButton(
                            text = if (syncRequestBusy) "请求中…" else "发起同步",
                            enabled = phoneHasTavern && !syncRequestBusy,
                            onClick = {
                                val targetPeer = status.connectedPeer
                                if (!phoneHasTavern || targetPeer.isEmpty() || syncRequestBusy) return@GlassPrimaryButton
                                syncRequestBusy = true
                                syncRequestFeedback = ""
                                scope.launch {
                                    val ok = withContext(Dispatchers.IO) { node.requestRemoteSync(targetPeer) }
                                    syncRequestFeedback = if (ok) "已请求电脑端开始同步" else "发送同步请求失败，请确认连接正常"
                                    syncRequestBusy = false
                                }
                            },
                            modifier = Modifier.weight(1f),
                        )
                        GlassSecondaryButton(
                            text = "详情",
                            onClick = { onOpenDetail(status.connectedPeer) },
                        )
                        GlassSecondaryButton(
                            text = "断开",
                            onClick = { node.close() },
                        )
                    } else {
                        GlassPrimaryButton(
                            text = "授权与共享设置",
                            onClick = { onOpenDetail(status.connectedPeer) },
                            modifier = Modifier.weight(1f),
                        )
                        GlassSecondaryButton(
                            text = "断开连接",
                            onClick = { node.close() },
                        )
                    }
                } else {
                    GlassSecondaryButton(
                        text = "暂停发现",
                        onClick = { node.close() },
                        modifier = Modifier.weight(1f),
                    )
                }
            }
            if (connected && PairedWholeEndpoint.LIVE && !phoneHasTavern) {
                Text(
                    text = "手机尚未初始化酒馆，请先在「主页」完成配置或从电脑迁移。",
                    style = MaterialTheme.typography.bodySmall,
                    color = palette.textSecondary,
                )
            } else if (connected && syncRequestFeedback.isNotEmpty()) {
                Text(
                    text = syncRequestFeedback,
                    style = MaterialTheme.typography.bodySmall,
                    color = if (syncRequestFeedback.contains("失败")) palette.danger else palette.accent,
                )
            }
        }

        if (waitingForConnection && addresses.isNotEmpty()) {
            SectionHeader("本机地址")
            ListGroup {
                Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp)) {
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

        // In the "连接电脑" modal sheet (onClose != null), keep the view focused on connecting
        // without showing offline paired devices. On the main Sync tab, collapse them behind a
        // quiet "管理已配对设备" toggle so offline devices are never mistaken for live peers.
        val otherPeers = if (connected) status.peers.filter { it != status.connectedPeer } else status.peers
        if (onClose == null && otherPeers.isNotEmpty()) {
            ListGroup {
                ListRow(
                    title = "管理已配对设备（${otherPeers.size}）",
                    onClick = { pairedExpanded = !pairedExpanded },
                    trailing = {
                        SharedIcon(
                            id = if (pairedExpanded) SharedIconId.ChevronUp else SharedIconId.ChevronDown,
                            tint = palette.textSecondary,
                            modifier = Modifier.size(16.dp),
                        )
                    },
                )
                if (pairedExpanded) {
                    otherPeers.forEach { peer ->
                        RowDivider()
                        ListRow(
                            title = node.peerName(peer),
                            subtitle = node.lastSeen(peer),
                            onClick = { onOpenDetail(peer) },
                            trailing = { TrailingChevron() },
                        )
                    }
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
                    subtitle = "${push.peerName.ifEmpty { "电脑" }}  接收中 ${(fraction * 100).toInt()}%",
                    onClick = { onOpenTask(push.currentTaskId) },
                    trailing = { TrailingChevron() },
                )
            }
        }
    }

    if (onClose != null) {
        Column(modifier = Modifier.fillMaxSize()) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(start = 20.dp, end = 12.dp, top = 22.dp, bottom = 8.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween,
            ) {
                Text(
                    text = title,
                    style = MaterialTheme.typography.headlineSmall,
                    color = palette.textPrimary,
                )
                GlassTextButton(text = "完成", onClick = onClose)
            }
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f)
                    .verticalScroll(rememberScrollState())
                    .padding(start = 20.dp, end = 20.dp, top = 4.dp, bottom = 24.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp),
                content = body,
            )
        }
    } else {
        GlassScaffold(title = title, content = body)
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

@Composable
private fun LanCastWaitingIcon(
    tint: androidx.compose.ui.graphics.Color,
    size: androidx.compose.ui.unit.Dp = 24.dp,
) {
    val transition = androidx.compose.animation.core.rememberInfiniteTransition(label = "lan-cast-wave")
    val phase by transition.animateFloat(
        initialValue = 0f,
        targetValue = 1f,
        animationSpec = androidx.compose.animation.core.infiniteRepeatable(
            animation = androidx.compose.animation.core.tween(
                durationMillis = 1600,
                easing = androidx.compose.animation.core.LinearEasing,
            ),
            repeatMode = androidx.compose.animation.core.RepeatMode.Restart,
        ),
        label = "lan-cast-phase",
    )

    fun pulseAlpha(offset: Float): Float {
        val p = ((phase - offset) % 1f + 1f) % 1f
        val wave = if (p < 0.6f) {
            kotlin.math.sin((p / 0.6f) * kotlin.math.PI).toFloat()
        } else {
            0f
        }
        return 0.24f + 0.76f * wave
    }

    val dotAlpha = pulseAlpha(0.0f)
    val innerAlpha = pulseAlpha(0.18f)
    val outerAlpha = pulseAlpha(0.36f)

    androidx.compose.foundation.Canvas(modifier = Modifier.size(size)) {
        val s = this.size.minDimension / 24f
        val stroke = androidx.compose.ui.graphics.drawscope.Stroke(
            width = 1.8f * s,
            cap = androidx.compose.ui.graphics.StrokeCap.Round,
            join = androidx.compose.ui.graphics.StrokeJoin.Round,
        )

        // Device frame: M4 9 V7 a2 2 0 0 1 2-2 h12 a2 2 0 0 1 2 2 v10 a2 2 0 0 1-2 2 h-4
        val framePath = androidx.compose.ui.graphics.Path().apply {
            moveTo(4f * s, 9f * s)
            lineTo(4f * s, 7f * s)
            arcTo(
                rect = androidx.compose.ui.geometry.Rect(4f * s, 5f * s, 8f * s, 9f * s),
                startAngleDegrees = 180f,
                sweepAngleDegrees = 90f,
                forceMoveTo = false,
            )
            lineTo(18f * s, 5f * s)
            arcTo(
                rect = androidx.compose.ui.geometry.Rect(16f * s, 5f * s, 20f * s, 9f * s),
                startAngleDegrees = 270f,
                sweepAngleDegrees = 90f,
                forceMoveTo = false,
            )
            lineTo(20f * s, 17f * s)
            arcTo(
                rect = androidx.compose.ui.geometry.Rect(16f * s, 15f * s, 20f * s, 19f * s),
                startAngleDegrees = 0f,
                sweepAngleDegrees = 90f,
                forceMoveTo = false,
            )
            lineTo(14f * s, 19f * s)
        }
        drawPath(path = framePath, color = tint, style = stroke)

        // Outer quarter-circle wave: center (4, 19), radius 6
        drawArc(
            color = tint.copy(alpha = outerAlpha),
            startAngle = -90f,
            sweepAngle = 90f,
            useCenter = false,
            topLeft = androidx.compose.ui.geometry.Offset(-2f * s, 13f * s),
            size = androidx.compose.ui.geometry.Size(12f * s, 12f * s),
            style = stroke,
        )

        // Inner quarter-circle wave: center (4, 19), radius 2.8
        drawArc(
            color = tint.copy(alpha = innerAlpha),
            startAngle = -90f,
            sweepAngle = 90f,
            useCenter = false,
            topLeft = androidx.compose.ui.geometry.Offset(1.2f * s, 16.2f * s),
            size = androidx.compose.ui.geometry.Size(5.6f * s, 5.6f * s),
            style = stroke,
        )

        // Corner origin dot
        drawCircle(
            color = tint.copy(alpha = dotAlpha),
            radius = 1.05f * s,
            center = androidx.compose.ui.geometry.Offset(4.4f * s, 18.6f * s),
        )
    }
}

@Composable
fun ConnectComputerSheetOverlay(
    visible: Boolean,
    node: NativeNode,
    onDismiss: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    val status by node.status.collectAsState()
    var openedDisconnected by remember { mutableStateOf(false) }

    LaunchedEffect(visible) {
        if (visible) {
            openedDisconnected = status.connectedPeer.isEmpty()
            if (status.port == 0 && status.connectedPeer.isEmpty()) {
                node.start()
            }
        }
    }
    LaunchedEffect(visible, status.connectedPeer) {
        if (visible && openedDisconnected && status.connectedPeer.isNotEmpty()) {
            delay(450)
            onDismiss()
        }
    }

    BackHandler(enabled = visible) { onDismiss() }

    Box(modifier = Modifier.fillMaxSize()) {
        AnimatedVisibility(
            visible = visible,
            enter = fadeIn(tween(220)),
            exit = fadeOut(tween(180)),
        ) {
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .background(Color.Black.copy(alpha = 0.42f))
                    .clickable(
                        interactionSource = remember { MutableInteractionSource() },
                        indication = null,
                        onClick = onDismiss,
                    ),
            )
        }

        AnimatedVisibility(
            visible = visible,
            modifier = Modifier.align(Alignment.BottomCenter),
            enter = slideInVertically(
                animationSpec = spring(
                    dampingRatio = Spring.DampingRatioNoBouncy,
                    stiffness = Spring.StiffnessMediumLow,
                ),
                initialOffsetY = { it },
            ) + fadeIn(tween(160)),
            exit = slideOutVertically(
                animationSpec = tween(220),
                targetOffsetY = { it },
            ) + fadeOut(tween(180)),
        ) {
            val sheetShape = RoundedCornerShape(topStart = 28.dp, topEnd = 28.dp)
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .fillMaxHeight(0.9f)
                    .statusBarsPadding()
                    .clip(sheetShape)
                    .background(palette.solidSurface)
                    .clickable(
                        interactionSource = remember { MutableInteractionSource() },
                        indication = null,
                        onClick = {},
                    )
                    .navigationBarsPadding(),
            ) {
                DevicePage(
                    node = node,
                    onAddDevice = { node.start() },
                    onOpenDetail = {
                        if (status.port == 0 && status.connectedPeer.isEmpty()) {
                            node.start()
                        }
                    },
                    onOpenTask = {},
                    title = "连接电脑",
                    onClose = onDismiss,
                )
                Box(
                    modifier = Modifier
                        .align(Alignment.TopCenter)
                        .padding(top = 10.dp)
                        .width(36.dp)
                        .height(4.dp)
                        .clip(RoundedCornerShape(2.dp))
                        .background(palette.hairline),
                )
            }
        }
    }
}
