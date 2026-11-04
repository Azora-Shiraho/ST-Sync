package stsync.android

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import androidx.core.content.ContextCompat
import android.os.Bundle
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withTimeout
import java.util.UUID
import kotlin.coroutines.resume

data class TermuxCommandResult(
    val requestId: String,
    val exitCode: Int?,
    val stdout: String,
    val stderr: String,
    val errorCode: Int?,
    val errorMessage: String,
)

object TermuxCommandClient {
    const val RESULT_ACTION = "stsync.android.TERMUX_COMMAND_RESULT"
    private const val RESULT_ID = "stsync.request_id"

    suspend fun runProbe(
        context: Context,
        probe: TermuxHost.Probe,
        timeoutMillis: Long = 15_000,
        onSubmitted: () -> Unit,
    ): TermuxCommandResult = runIntent(context, TermuxHost.commandIntent("fixed-probe", probe), timeoutMillis, onSubmitted)

    suspend fun runProxyBootstrap(
        context: Context,
        source: String,
        port: Int,
        tokenReceiverPort: Int,
        onSubmitted: () -> Unit = {},
    ): TermuxCommandResult = runIntent(
        context,
        TermuxHost.proxyBootstrapIntent(source, port, tokenReceiverPort),
        15_000,
        onSubmitted,
    )

    private suspend fun runIntent(
        context: Context,
        command: Intent,
        timeoutMillis: Long,
        onSubmitted: () -> Unit,
    ): TermuxCommandResult {
        val app = context.applicationContext
        val requestId = UUID.randomUUID().toString()
        return withTimeout(timeoutMillis) {
            suspendCancellableCoroutine { continuation ->
                val receiver = object : BroadcastReceiver() {
                    override fun onReceive(context: Context, intent: Intent) {
                        if (intent.getStringExtra(RESULT_ID) != requestId || !continuation.isActive) return
                        runCatching { app.unregisterReceiver(this) }
                        continuation.resume(readResult(requestId, intent))
                    }
                }
                val filter = IntentFilter(RESULT_ACTION)
                // Termux invokes our explicit one-shot PendingIntent; the manifest
                // receiver then publishes this result inside our own application.
                ContextCompat.registerReceiver(app, receiver, filter, ContextCompat.RECEIVER_NOT_EXPORTED)
                continuation.invokeOnCancellation { runCatching { app.unregisterReceiver(receiver) } }
                try {
                    val callbackIntent = Intent(app, TermuxCommandResultReceiver::class.java)
                        .setAction(TermuxCommandResultReceiver.ACTION_CAPTURE)
                        .putExtra(RESULT_ID, requestId)
                    val pending = PendingIntent.getBroadcast(
                        app,
                        requestId.hashCode(),
                        callbackIntent,
                        PendingIntent.FLAG_ONE_SHOT or PendingIntent.FLAG_MUTABLE,
                    )
                    app.startService(command.putExtra("com.termux.RUN_COMMAND_PENDING_INTENT", pending))
                    onSubmitted()
                } catch (error: Exception) {
                    runCatching { app.unregisterReceiver(receiver) }
                    if (continuation.isActive) continuation.resume(
                        TermuxCommandResult(requestId, null, "", "", null, error.javaClass.simpleName),
                    )
                }
            }
        }
    }

    internal fun publish(context: Context, requestId: String, resultBundle: Bundle?) {
        val values = resultBundle ?: Bundle()
        context.sendBroadcast(
            Intent(RESULT_ACTION).setPackage(context.packageName)
                .putExtra(RESULT_ID, requestId)
                .putExtra("exit_code", values.getInt("exitCode", Int.MIN_VALUE))
                .putExtra("stdout", values.getString("stdout").orEmpty().take(4096))
                .putExtra("stderr", values.getString("stderr").orEmpty().take(4096))
                .putExtra("error_code", values.getInt("err", Int.MIN_VALUE))
                .putExtra("error_message", values.getString("errmsg").orEmpty().take(1024)),
        )
    }

    private fun readResult(requestId: String, intent: Intent): TermuxCommandResult {
        val exit = intent.getIntExtra("exit_code", Int.MIN_VALUE)
        val error = intent.getIntExtra("error_code", Int.MIN_VALUE)
        return TermuxCommandResult(
            requestId,
            exit.takeUnless { it == Int.MIN_VALUE },
            intent.getStringExtra("stdout").orEmpty(),
            intent.getStringExtra("stderr").orEmpty(),
            error.takeUnless { it == Int.MIN_VALUE },
            intent.getStringExtra("error_message").orEmpty(),
        )
    }
}

class TermuxCommandResultReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val requestId = intent.getStringExtra("stsync.request_id") ?: return
        TermuxCommandClient.publish(context, requestId, intent.getBundleExtra("result"))
    }

    companion object {
        const val ACTION_CAPTURE = "stsync.android.TERMUX_COMMAND_CAPTURE"
    }
}
