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
import stsync.android.PrivateDiagnosticOwner

/** Explicit developer action only; never starts with composition or restores credentials. */
@Composable
internal fun PrivateDiagnosticCard() {
    val context = LocalContext.current
    val owner = remember(context.applicationContext) { PrivateDiagnosticOwner.forApplication(context) }
    val state = owner.state
    // Activity/navigation disposal only detaches this view. The application's
    // existing Binder owner and in-memory credentials survive recreation.
    GlassSurface(tier = GlassTier.Content, modifier = Modifier.fillMaxWidth()) {
        SectionTitle(text = "隔离保存诊断", subtitle = "仅创建新的测试副本，不修改现有游戏/酒馆资料。额外需要约430MB可用空间。")
        Text("请先正常停止酒馆。只接受匹配固定版本的源码和依赖；不匹配会拒绝，不会自动更新。取消后隔离副本暂保留，不能当作同步结果。")
        Spacer(Modifier.height(8.dp))
        Text(state.status)
        GlassSecondaryButton(text = "创建并启动隔离诊断", enabled = !state.active, onClick = { owner.start() })
        if (state.url.isNotEmpty() && !state.stopping) {
            SelectionContainer { Text("一次性测试用户名：${state.user}\n一次性测试密码：${state.password}") }
            GlassSecondaryButton(text = "打开隔离浏览器页面", onClick = {
                try { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(state.url))) }
                catch (_: Exception) { owner.browserUnavailable() }
            })
        }
        GlassSecondaryButton(text = "发起一次保存验证（30秒）", enabled = state.active && !state.stopping && state.page.isNotEmpty() && !state.attempted,
            onClick = { owner.begin() })
        GlassSecondaryButton(text = "复核当前观察", enabled = state.active && !state.stopping && state.claimed,
            onClick = { owner.recheck() })
        GlassSecondaryButton(text = "停止隔离诊断", enabled = state.active, onClick = { owner.stop() })
    }
}
