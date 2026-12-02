package stsync.android.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Checkbox
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import stsync.android.NativeInbox
import stsync.android.NativeNode

@Composable
fun ReceivePage(
    node: NativeNode,
    sourcePeer: String,
    onBack: () -> Unit,
    onOpenTask: (String) -> Unit,
) {
    val status by node.status.collectAsState()
    val received by node.push.stateFlow.collectAsState()
    val connected = status.connectedPeer.isNotEmpty() && received.attached
    val sourceName = if (connected && received.peerName.isNotEmpty()) received.peerName else node.peerName(sourcePeer)
    var selectedPaths by rememberSaveable { mutableStateOf(emptyList<String>()) }
    val entryPaths = received.entries.map { it.path }.toSet()
    val notVerified = received.entries.filter { it.state != "verified" }
    val selectablePaths = notVerified.map { it.path }.toSet()
    val selected = selectedPaths.toSet().intersect(selectablePaths)

    LaunchedEffect(entryPaths) {
        selectedPaths = selectedPaths.filter { it in entryPaths }
    }

    val canRetry = received.paused && received.entries.any {
        it.state == "failed" || it.state == "interrupted" || it.state == "none"
    }

    GlassScaffold(
        title = "文件接收",
        onBack = onBack,
        actions = {
            if (connected && !received.receiving) {
                GlassTextButton(
                    text = "刷新",
                    onClick = {
                        selectedPaths = emptyList()
                        node.push.refresh()
                    },
                )
            }
        },
    ) {
        ListGroup {
            ListRow(
                title = sourceName,
                subtitle = "接收至应用暂存区",
                trailing = {
                    StateChip(
                        text = if (connected) "已连接" else "已断开",
                        tone = if (connected) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
        }

        if (received.currentPath.isNotEmpty()) {
            SectionHeader("正在接收")
            ListGroup {
                val fraction = if (received.currentTotal > 0) {
                    (received.currentTransferred.toDouble() / received.currentTotal.toDouble()).coerceIn(0.0, 1.0)
                } else 0.0
                ListRow(
                    title = received.currentPath.substringAfterLast('/'),
                    subtitle = NativeInbox.formatBytes(received.currentTransferred) + " / " +
                        NativeInbox.formatBytes(received.currentTotal),
                    onClick = { onOpenTask(received.currentTaskId) },
                    trailing = { TrailingChevron() },
                )
                Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 4.dp)) {
                    GlassProgressBar(fraction.toFloat())
                }
                RowDivider()
                ListRow(
                    title = "取消接收",
                    danger = true,
                    onClick = { node.push.cancel() },
                )
            }
        }

        if (!connected) {
            ListGroup {
                EmptyState("电脑已断开连接，重新连接后可继续接收。")
            }
        } else if (!received.manifestAvailable) {
            ListGroup {
                EmptyState("这台电脑暂未共享文件目录。")
            }
        } else if (!received.scopeReady) {
            val failed = received.manifestState.startsWith("获取清单失败")
            ListGroup {
                ListRow(
                    title = if (failed) "读取共享清单失败" else "正在读取共享清单…",
                    subtitle = if (failed) received.message.ifEmpty { "请检查电脑共享设置后重试" } else null,
                    danger = failed,
                )
                if (failed) {
                    RowDivider()
                    ListRow(
                        title = "重新读取",
                        onClick = { node.push.refresh() },
                        trailing = { TrailingChevron() },
                    )
                }
            }
        } else if (received.entries.isEmpty()) {
            ListGroup {
                EmptyState("共享目录中没有可接收的文件。")
            }
        } else {
            SectionHeader(
                title = "共享文件（${received.entries.size}）",
                actionText = if (notVerified.isNotEmpty()) {
                    if (selected.size == selectablePaths.size) "取消全选" else "全选"
                } else null,
                onAction = {
                    selectedPaths = if (selected.size == selectablePaths.size) emptyList() else selectablePaths.toList()
                }.takeIf { notVerified.isNotEmpty() },
            )
            ReceiveSelectionActions(
                selectedCount = selected.size,
                stagedCount = received.stagedCount,
                receiving = received.currentPath.isNotEmpty(),
                canRetry = canRetry,
                enabled = if (canRetry) connected else connected && received.scopeReady && selected.isNotEmpty(),
                onReceive = {
                    if (canRetry) node.push.retryFailed()
                    else {
                        node.push.receive(selected.toList())
                        selectedPaths = emptyList()
                    }
                },
            )
            ListGroup {
                received.entries.forEachIndexed { index, file ->
                    if (index > 0) RowDivider()
                    val checked = file.path in selected
                    val enabled = file.state != "verified" && received.currentPath.isEmpty()
                    ListRow(
                        title = file.path,
                        subtitle = NativeInbox.formatBytes(file.sizeBytes) + " · " + taskStateLabel(file.state),
                        onClick = if (enabled) {
                            { selectedPaths = if (checked) selectedPaths - file.path else selectedPaths + file.path }
                        } else null,
                        trailing = {
                            if (file.state == "verified") {
                                StateChip("已暂存", StatusTone.Connected)
                            } else {
                                Checkbox(
                                    checked = checked,
                                    onCheckedChange = if (enabled) { value ->
                                        selectedPaths = if (value) selectedPaths + file.path else selectedPaths - file.path
                                    } else null,
                                    enabled = enabled,
                                )
                            }
                        },
                    )
                }
            }
        }

        if (received.lastError.isNotEmpty() && !received.manifestState.startsWith("获取清单失败")) {
            SetupNotice("接收异常", received.message.ifEmpty { "接收失败" }, warning = true)
        } else if (received.stagedCount > 0 && received.currentPath.isEmpty()) {
            SectionHeader("已暂存")
            ListGroup {
                ListRow(
                    title = "已校验 ${received.stagedCount} 项",
                    subtitle = NativeInbox.formatBytes(received.stagedBytes),
                    onClick = { onOpenTask(received.results.firstOrNull()?.taskId.orEmpty()) },
                    trailing = { TrailingChevron() },
                )
            }
        }
    }
}
