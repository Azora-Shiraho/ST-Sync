package stsync.android.ui

import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.setValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import stsync.android.NativeNode

/** Production bootstrap remains closed even when a peer advertises capability. */
@Composable
fun ComputerInitializationContent(node: NativeNode, onOpenDevices: () -> Unit) {
    val status by node.status.collectAsState()
    val connected = status.connectedPeer.isNotEmpty()
    val peerSupportsBootstrap = "instance.bootstrap.v1" in status.peerCapabilities
    var showJobs by rememberSaveable { mutableStateOf(false) }
    ComputerInitializationOverview(
        connection = if (connected) node.peerName(status.connectedPeer) else "尚未连接电脑",
        capabilityDetail = when {
            !connected -> "连接后仍需双方支持完整实例传输，并通过手机端正式流程验证。"
            !peerSupportsBootstrap -> "当前电脑未声明完整实例传输能力，手机端正式流程也尚未开放。"
            else -> "电脑已声明完整实例传输能力，但手机端正式流程仍未开放。"
        },
        showJobs = showJobs,
        onOpenDevices = onOpenDevices,
        onToggleJobs = { showJobs = !showJobs },
    )
    if (showJobs) BootstrapJobsSection(node)
}
