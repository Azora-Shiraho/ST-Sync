package stsync.android

import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.*
import org.json.JSONObject

/** Explicit in-app diagnostic entry. Events (including synthetic login) stay in memory. */
internal class PrivateDiagnosticClient(private val context: Context, private val event: (JSONObject) -> Unit) : AutoCloseable {
    private var remote: Messenger? = null
    private var bound = false
    private var closed = false
    private val receiver = Messenger(Handler(Looper.getMainLooper()) { message ->
        if (!closed && PrivateDiagnosticController.trustedUid(message.sendingUid) && message.what == PrivateDiagnosticController.EVENT) {
            runCatching { event(JSONObject(requireNotNull(message.data.getString("event")))) }
        }
        true
    })
    private val connection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName, service: IBinder) {
            if (closed) return
            remote = Messenger(service); send(PrivateDiagnosticController.PREPARE)
        }
        override fun onServiceDisconnected(name: ComponentName) {
            remote = null
            if (!closed) event(JSONObject().put("kind", "diagnostic-failed").put("reason", "service-disconnected")
                .put("productionEligible", false).put("fullStateComplete", false).put("exportReady", false))
        }
    }
    fun start() {
        check(!bound && !closed)
        val intent = Intent(context, EmbeddedHostService::class.java).setAction(PrivateDiagnosticController.ACTION)
        context.startForegroundService(intent)
        bound = context.bindService(intent, connection, Context.BIND_AUTO_CREATE)
        check(bound) { "Diagnostic service unavailable" }
    }
    private fun send(command: Int, values: Bundle = Bundle()) {
        check(!closed)
        requireNotNull(remote).send(Message.obtain().apply { what = command; replyTo = receiver; data = values })
    }
    fun begin(advertisedPage: String, timeoutMs: Int = 10000) = send(PrivateDiagnosticController.BEGIN, Bundle().apply {
        putString("page", advertisedPage); putInt("timeoutMs", timeoutMs)
    })
    fun recheck() = send(PrivateDiagnosticController.RECHECK)
    override fun close() {
        if (closed) return
        runCatching { if (remote != null) send(PrivateDiagnosticController.CANCEL) }
        closed = true; remote = null
        if (bound) { context.unbindService(connection); bound = false }
    }
}
