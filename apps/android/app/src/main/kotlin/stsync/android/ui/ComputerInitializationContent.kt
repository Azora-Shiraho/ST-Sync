package stsync.android.ui

import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.material3.Checkbox
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.setValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Modifier
import stsync.android.NativeNode

/** The category workflow stays gated until the production orchestration is verified. */
@Composable
fun ComputerInitializationContent(node: NativeNode, onOpenDevices: () -> Unit) {
    val status by node.status.collectAsState()
    val connected = status.connectedPeer.isNotEmpty()
    val peerSupportsBootstrap = "instance.bootstrap.v1" in status.peerCapabilities

    var showJobs by rememberSaveable { mutableStateOf(false) }

    ListGroup {
        ListRow(title = "从电脑迁移已有酒馆", subtitle = "先了解来源、运行位置和内容类别。完整初始化暂未开放；连接电脑不会自动传输或安装。")
    }
    SectionHeader("1 · 来源电脑")
    ListGroup {
        ListRow(
            title = if (connected) node.peerName(status.connectedPeer) else "尚未连接电脑",
            subtitle = "完整初始化应由系统识别电脑上的酒馆实例，不要求逐个选择源码文件。",
        )
    }
    GlassSecondaryButton(text = "选择或连接电脑", onClick = onOpenDevices, modifier = Modifier.fillMaxWidth())

    SectionHeader("2 · 目标位置")
    ListGroup {
        ListRow(title = "手机应用专属目录", subtitle = "当前内置宿主的固定运行目标。自选外部运行目录尚不支持，文件夹授权不能替代运行权限。")
    }

    SectionHeader("3 · 初始化内容")
    ListGroup {
        ListRow(title = "酒馆程序", subtitle = "必需。源码、配置及关联文件作为整体处理；电脑端依赖不能直接当作手机依赖。",
            trailing = { Checkbox(checked = true, onCheckedChange = null, enabled = false) })
        RowDivider()
        ListRow(title = "用户资料", subtitle = "角色、聊天、世界书、预设及其他资料按关联关系处理，不逐文件询问。",
            trailing = { Checkbox(checked = true, onCheckedChange = null, enabled = false) })
        RowDivider()
        ListRow(title = "插件与扩展", subtitle = "迁移相关文件并检查手机兼容性。本机依赖由系统准备。",
            trailing = { Checkbox(checked = true, onCheckedChange = null, enabled = false) })
    }
    SectionHeader("启用状态")
    ListGroup {
        ListRow(
            title = "完整初始化暂不可用",
            subtitle = when {
                !connected -> "连接电脑后还需双方支持完整实例传输。当前手机的正式初始化编排尚未开放。"
                !peerSupportsBootstrap -> "当前连接未声明完整实例传输能力；手机端正式流程也尚未开放。旧版逐文件清单不能保证大实例完整初始化。"
                else -> "电脑已声明完整实例传输能力，但当前手机的正式初始化编排尚未开放。不会退回旧版逐文件接收。"
            },
        )
        RowDivider()
        ListRow(title = "确认范围", subtitle = "启用后应先展示实例、容量和迁移内容，只对真实覆盖风险、无法识别的资料或不确定冲突请求确认。以上类别为流程说明，当前不会提交任务。")
    }
    GlassPrimaryButton(text = "完整初始化暂不可用", enabled = false, onClick = {}, modifier = Modifier.fillMaxWidth())
    SectionHeader("已有作业")
    GlassSecondaryButton(text = if (showJobs) "收起作业核对" else "查看已有作业与恢复状态",
        onClick = { showJobs = !showJobs }, modifier = Modifier.fillMaxWidth())
    if (showJobs) BootstrapJobsSection(node)
}
