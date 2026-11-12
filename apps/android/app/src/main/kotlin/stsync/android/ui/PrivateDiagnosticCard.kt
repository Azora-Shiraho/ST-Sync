package stsync.android.ui

import android.content.Intent
import android.net.Uri
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import stsync.android.PrivateDiagnosticClient

/** Explicit developer action only; never starts with composition or restores credentials. */
@Composable
internal fun PrivateDiagnosticCard() {
    val context = LocalContext.current
    var client by remember { mutableStateOf<PrivateDiagnosticClient?>(null) }
    var active by remember { mutableStateOf(false) }
    var attempted by remember { mutableStateOf(false) }
    var claimed by remember { mutableStateOf(false) }
    var page by remember { mutableStateOf("") }
    var user by remember { mutableStateOf("") }
    var password by remember { mutableStateOf("") }
    var url by remember { mutableStateOf("") }
    var status by remember { mutableStateOf("未启动。生产、完整状态和导出资格均关闭。") }
    fun stop() {
        client?.close(); client = null; active = false; password = ""; user = ""; url = ""; page = ""; claimed = false
    }
    DisposableEffect(Unit) { onDispose { client?.close() } }
    GlassSurface(tier = GlassTier.Content, modifier = Modifier.fillMaxWidth()) {
        SectionTitle(text = "隔离保存诊断", subtitle = "仅创建新的测试副本，不修改现有游戏/酒馆资料。额外需要约430MB可用空间。")
        Text("请先正常停止酒馆。只接受匹配固定版本的源码和依赖；不匹配会拒绝，不会自动更新。取消后隔离副本暂保留，不能当作同步结果。")
        Spacer(Modifier.height(8.dp))
        Text(status)
        GlassSecondaryButton(text = "创建并启动隔离诊断", enabled = !active, onClick = {
            stop(); attempted = false; active = true; status = "正在严格验证并复制固定源码；不读取真实账户或聊天。"
            val next = PrivateDiagnosticClient(context) { message ->
                when (message.optString("kind")) {
                    "diagnostic-login" -> {
                        user = message.getString("user"); password = message.getString("password"); url = message.getString("url")
                        status = "隔离实例已启动。打开浏览器，用下方一次性测试账户登录。"
                    }
                    "private-page-ready" -> { page = message.getString("page"); status = "已登记认证页面，不代表浏览器保存就绪。先完成受支持生成并打开消息编辑器。" }
                    "private-command-started" -> status = "轮次已发起，请在30秒内返回浏览器点击“验证当前编辑保存”。"
                    "private-command-claimed" -> { claimed = true; status = "收到诊断完成声明，仅为瞬时观察；不代表生产或完整同步资格。" }
                    "private-command-observation" -> status = "当前诊断观察仍有效；不是持久授权，也不是正式同步结果。"
                    "diagnostic-failed" -> { val reason = message.optString("reason"); stop(); status = "诊断已停止或失败：$reason。不能视为保存成功。" }
                }
            }
            client = next
            try { next.start() } catch (_: Exception) { stop(); status = "无法启动隔离服务，未修改现有实例。" }
        })
        if (url.isNotEmpty()) {
            SelectionContainer { Text("一次性测试用户名：$user\n一次性测试密码：$password") }
            GlassSecondaryButton(text = "打开隔离浏览器页面", onClick = {
                try { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url))) }
                catch (_: Exception) { status = "无法打开浏览器；可停止诊断后重试。" }
            })
        }
        GlassSecondaryButton(text = "发起一次保存验证（30秒）", enabled = active && page.isNotEmpty() && !attempted, onClick = {
            attempted = true
            try { requireNotNull(client).begin(page, 30000) }
            catch (_: Exception) { stop(); status = "无法发起验证，未获得保存成功结果。" }
        })
        GlassSecondaryButton(text = "复核当前观察", enabled = active && claimed, onClick = {
            try { requireNotNull(client).recheck() } catch (_: Exception) { stop(); status = "观察已不可用；不能据此同步。" }
        })
        GlassSecondaryButton(text = "停止隔离诊断", enabled = active, onClick = { stop(); status = "已请求停止隔离诊断；未删除任何现有资料。" })
    }
}
