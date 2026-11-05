package stsync.android.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Checkbox
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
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
    val palette = LocalGlassPalette.current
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
        title = "高级文件接收",
        onBack = onBack,
        bottomActions = {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(12.dp),
                verticalAlignment = androidx.compose.ui.Alignment.CenterVertically,
            ) {
                Column(Modifier.weight(1f)) {
                    Text("已选 ${selected.size} 项", style = MaterialTheme.typography.titleSmall, color = palette.textPrimary)
                    Text(
                        if (received.stagedCount > 0) "已校验暂存 ${received.stagedCount} 项" else "选择要接收的文件",
                        style = MaterialTheme.typography.bodySmall,
                        color = palette.textSecondary,
                    )
                }
                GlassPrimaryButton(
                    text = when {
                        received.currentPath.isNotEmpty() -> "正在接收"
                        canRetry -> "重试失败项"
                        else -> "接收"
                    },
                    enabled = when {
                        received.currentPath.isNotEmpty() -> false
                        canRetry -> connected
                        else -> connected && received.scopeReady && selected.isNotEmpty()
                    },
                    onClick = {
                        if (canRetry) node.push.retryFailed()
                        else {
                            node.push.receive(selected.toList())
                            selectedPaths = emptyList()
                        }
                    },
                )
            }
        },
    ) {
        SectionHeader("来源电脑")
        ListGroup {
            ListRow(
                title = sourceName,
                subtitle = "电脑端已授权的共享文件夹 · 列表显示范围内相对路径",
                trailing = {
                    StateChip(
                        text = if (connected) "已连接" else "已断开",
                        tone = if (connected) StatusTone.Connected else StatusTone.Idle,
                    )
                },
            )
        }

        SectionHeader("接收位置")
        ListGroup {
            ListRow(title = "应用暂存区", subtitle = "接收只保存并校验文件，不会覆盖酒馆。通用文件接收不是完整实例初始化；资料写入需要另外确认。")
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
                )
                Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 2.dp)) {
                    GlassProgressBar(fraction.toFloat())
                }
                RowDivider()
                GlassTextButton(
                    text = "取消接收",
                    danger = true,
                    onClick = { node.push.cancel() },
                    modifier = Modifier.fillMaxWidth(),
                )
            }
            SectionHeader("任务详情")
            ListGroup {
                ListRow(
                    title = "查看此任务",
                    subtitle = "进度、设备状态和恢复操作",
                    onClick = { onOpenTask(received.currentTaskId) },
                    trailing = { TrailingChevron() },
                )
            }
        }

        if (!connected) {
            SectionHeader("连接已中断")
            ListGroup {
                EmptyState("电脑连接已断开。已校验的文件保留在暂存区；重新连接后可以恢复接收。")
                RowDivider()
                ListRow(title = "下一步", subtitle = "返回设备详情，等待电脑重新连接后再查看共享清单。")
            }
            GlassSecondaryButton(text = "返回设备详情", onClick = onBack, modifier = Modifier.fillMaxWidth())
        } else if (!received.manifestAvailable) {
            SectionHeader("接收能力不可用")
            ListGroup {
                EmptyState("这台电脑当前未开放文件接收能力。请检查电脑端共享设置和应用版本。")
            }
        } else if (!received.scopeReady) {
            val failed = received.manifestState.startsWith("获取清单失败")
            SectionHeader(if (failed) "读取共享清单失败" else "正在读取共享清单")
            ListGroup {
                ListRow(
                    title = if (failed) "无法读取文件列表" else "请稍候",
                    subtitle = if (failed) received.message.ifEmpty { "检查连接和共享权限后重试。" }
                    else received.manifestState.ifEmpty { "正在读取电脑已授权的共享文件夹。" },
                    danger = failed,
                )
                if (failed) {
                    RowDivider()
                    ListRow(title = "先检查电脑共享范围", subtitle = "源端扫描有文件数、目录深度和大小限制，与手机接收配额不同。可以缩小共享目录后重新读取；仅凭清单失败无法判断手机磁盘不足。")
                }
                if (failed) {
                    RowDivider()
                    GlassTextButton(
                        text = "重新读取",
                        onClick = { node.push.refresh() },
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            }
        } else if (received.entries.isEmpty()) {
            SectionHeader("共享文件")
            ListGroup {
                EmptyState("这个共享文件夹中没有可接收的文件。")
            }
        } else {
            SectionHeader(
                title = "共享文件（${received.entries.size} 项）",
                actionText = if (notVerified.isNotEmpty()) {
                    if (selected.size == selectablePaths.size) "取消全选" else "全选"
                } else null,
                onAction = {
                    selectedPaths = if (selected.size == selectablePaths.size) emptyList() else selectablePaths.toList()
                }.takeIf { notVerified.isNotEmpty() },
            )
            GlassTextButton(
                text = "重新读取",
                onClick = {
                    selectedPaths = emptyList()
                    node.push.refresh()
                },
                modifier = Modifier.fillMaxWidth(),
                enabled = connected && !received.receiving,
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
            SectionHeader("接收状态")
            ListGroup {
                ListRow(
                    title = received.message.ifEmpty { "接收失败" },
                    subtitle = if (received.stagedCount > 0) "已校验的文件仍保留在暂存区。" else null,
                    danger = true,
                )
            }
        } else if (received.stagedCount > 0 && received.currentPath.isEmpty()) {
            SectionHeader("已接收")
            ListGroup {
                ListRow(
                    title = "已校验暂存 ${received.stagedCount} 项",
                    subtitle = NativeInbox.formatBytes(received.stagedBytes) + " · 文件已接收，尚未写入酒馆",
                    onClick = { onOpenTask(received.results.firstOrNull()?.taskId.orEmpty()) },
                    trailing = { TrailingChevron() },
                )
            }
        }
    }
}
