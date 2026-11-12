package stsync.android

import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.*
import org.json.JSONObject

/** Explicit in-app diagnostic entry. Events (including synthetic login) stay in memory. */
internal class PrivateDiagnosticClient(private val context: Context, private val event: (JSONObject) -> Unit) : PrivateDiagnosticOwner.Transport {
    private var remote: Messenger? = null
    private var bound = false
    private var closed = false
    private var stopRequested = false
    private var prepared = false
    private var serviceBinder: IBinder? = null
    private val main = Handler(Looper.getMainLooper())
    private val death = IBinder.DeathRecipient {
        main.post {
            if (!closed) event(JSONObject().put("kind", "diagnostic-service-ended").put("productionEligible", false))
        }
    }
    private val receiver = Messenger(Handler(Looper.getMainLooper()) { message ->
        if (!closed && PrivateDiagnosticController.trustedUid(message.sendingUid) && message.what == PrivateDiagnosticController.EVENT) {
            runCatching {
                val value = JSONObject(requireNotNull(message.data.getString("event")))
                // This confirmation is local Binder death evidence, never a peer message.
                if (value.optString("kind") != "diagnostic-service-ended") event(value)
            }
        }
        true
    })
    private val connection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName, service: IBinder) {
            if (closed) return
            // A reconnect is not permission to PREPARE a second runtime.
            if (prepared) {
                event(JSONObject().put("kind", "diagnostic-failed").put("reason", "service-rebound-unconfirmed").put("productionEligible", false))
                return
            }
            serviceBinder = service
            try { service.linkToDeath(death, 0) } catch (_: Exception) {
                event(JSONObject().put("kind", "diagnostic-failed").put("reason", "service-binding-unavailable").put("productionEligible", false)); return
            }
            remote = Messenger(service); prepared = true
            try {
                send(PrivateDiagnosticController.PREPARE)
                if (stopRequested) send(PrivateDiagnosticController.CANCEL)
            } catch (_: Exception) {
                // Linking succeeded, but the process may die before either send.
                // Only its death callback may confirm termination.
                event(JSONObject().put("kind", "diagnostic-failed").put("reason", "service-command-unconfirmed").put("productionEligible", false))
            }
        }
        override fun onServiceDisconnected(name: ComponentName) {
            remote = null
            if (!closed) event(JSONObject().put("kind", "diagnostic-failed").put("reason", "service-disconnected")
                .put("productionEligible", false).put("fullStateComplete", false).put("exportReady", false))
        }
    }
    override fun start() {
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
    override fun begin(advertisedPage: String, timeoutMs: Int) = send(PrivateDiagnosticController.BEGIN, Bundle().apply {
        putString("page", advertisedPage); putInt("timeoutMs", timeoutMs)
    })
    override fun recheck() = send(PrivateDiagnosticController.RECHECK)
    override fun requestStop() {
        if (closed) return
        stopRequested = true
        if (remote != null) send(PrivateDiagnosticController.CANCEL)
    }
    override fun release() {
        if (closed) return
        closed = true; remote = null
        serviceBinder?.let { runCatching { it.unlinkToDeath(death, 0) } }; serviceBinder = null
        if (bound) { context.unbindService(connection); bound = false }
    }
}
