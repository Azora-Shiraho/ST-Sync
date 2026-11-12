package stsync.android

import android.content.Context
import android.os.Handler
import android.os.Looper
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import org.json.JSONObject

/** One application-process owner. No Activity reference, disk persistence, or owner rebinding. */
internal class PrivateDiagnosticOwner(
    private val factory: ((JSONObject) -> Unit) -> Transport,
    private val handler: Handler = Handler(Looper.getMainLooper()),
    private val stopTimeoutMs: Long = 5000,
) {
    internal interface Transport {
        fun start()
        fun begin(page: String, timeoutMs: Int)
        fun recheck()
        fun requestStop()
        fun release()
    }
    data class State(
        val active: Boolean = false, val stopping: Boolean = false,
        val attempted: Boolean = false, val claimed: Boolean = false,
        val page: String = "", val user: String = "", val password: String = "", val url: String = "",
        val status: String = "未启动。生产、完整状态和导出资格均关闭。",
    )
    var state by mutableStateOf(State())
        private set
    private var transport: Transport? = null
    private var epoch = 0L
    private var timeout: Runnable? = null
    fun start() {
        check(!state.active && transport == null)
        val current = ++epoch
        state = State(active = true, status = "正在严格验证并复制固定源码；不读取真实账户或聊天。")
        try {
            val next = factory { event -> if (epoch == current) receive(event) }
            transport = next
            next.start()
        } catch (_: Exception) { stop("启动未完成；正在确认隔离服务停止。") }
    }
    fun begin() {
        check(state.active && !state.stopping && !state.attempted && state.page.isNotEmpty())
        state = state.copy(attempted = true)
        try { requireNotNull(transport).begin(state.page, 30000) }
        catch (_: Exception) { stop("无法发起验证；正在确认停止，不能视为保存成功。") }
    }
    fun recheck() {
        check(state.active && !state.stopping && state.claimed)
        try { requireNotNull(transport).recheck() }
        catch (_: Exception) { stop("观察已不可用；正在确认停止。") }
    }
    fun browserUnavailable() { state = state.copy(status = "无法打开浏览器；诊断仍在运行，可请求停止。") }
    fun stop(message: String = "已请求停止；等待隔离服务退出确认。") {
        if (!state.active) return
        state = state.copy(stopping = true, claimed = false, password = "", user = "", url = "", page = "", status = message)
        runCatching { transport?.requestStop() }
        timeout?.let(handler::removeCallbacks)
        val current = epoch
        timeout = Runnable {
            if (current == epoch && state.active) state = state.copy(status = "尚未确认隔离服务停止。请勿启动另一实例；可再次请求停止。")
        }.also { handler.postDelayed(it, stopTimeoutMs) }
    }
    private fun receive(event: JSONObject) {
        if (!state.active || event.optBoolean("productionEligible", true)) return
        when (event.optString("kind")) {
            // Emitted only after the linked service Binder dies. A runtime-return
            // notification or request acceptance alone cannot prove service exit.
            "diagnostic-service-ended" -> {
                timeout?.let(handler::removeCallbacks); timeout = null
                transport?.release(); transport = null
                state = State(status = "隔离服务已退出；未删除现有资料，未授予保存或同步资格。")
            }
            "diagnostic-runtime-ended" -> {
                if (state.stopping) state = state.copy(status = "运行线程已退出；等待隔离服务退出确认。")
                else stop("运行线程已退出；等待隔离服务退出确认。")
            }
            "diagnostic-failed" -> {
                val message = "诊断失败：${event.optString("reason")}；等待停止确认。"
                if (state.stopping) state = state.copy(status = message) else stop(message)
            }
            else -> {
                if (state.stopping) return
                when (event.optString("kind")) {
                    "diagnostic-login" -> state = state.copy(user = event.getString("user"), password = event.getString("password"), url = event.getString("url"), status = "隔离实例已启动。用下方一次性测试账户登录。")
                    "private-page-ready" -> state = state.copy(page = event.getString("page"), status = "已登记认证页面；先完成受支持生成并打开消息编辑器。")
                    "private-command-started" -> state = state.copy(status = "轮次已发起，请在30秒内返回浏览器点击验证。")
                    "private-command-claimed" -> state = state.copy(claimed = true, status = "收到瞬时诊断声明，不代表生产或完整同步资格。")
                    "private-command-observation" -> state = state.copy(status = "当前诊断观察仍有效；不是持久授权或正式同步结果。")
                }
            }
        }
    }
    companion object {
        @Volatile private var applicationOwner: PrivateDiagnosticOwner? = null
        fun forApplication(context: Context): PrivateDiagnosticOwner = applicationOwner ?: synchronized(this) {
            val application = context.applicationContext
            applicationOwner ?: PrivateDiagnosticOwner({ event -> PrivateDiagnosticClient(application, event) })
                .also { applicationOwner = it }
        }
    }
}
