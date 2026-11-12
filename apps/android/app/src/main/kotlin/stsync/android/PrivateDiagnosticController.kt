package stsync.android

import android.content.Context
import android.os.*
import org.json.JSONObject
import java.io.File
import java.net.InetAddress
import java.net.ServerSocket
import java.nio.file.Files
import java.nio.file.StandardOpenOption
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/** Application-UID-only, one-use diagnostic Binder controller. No HTTP begin API. */
internal class PrivateDiagnosticController(private val context: Context, private val finished: () -> Unit) {
    private val used = AtomicBoolean(false)
    private val commands = Executors.newSingleThreadExecutor()
    private val lifetime = PrivateDiagnosticLifetime(signal = { force -> EmbeddedNode.terminatePrivate(force) })
    @Volatile private var session: PrivateDiagnosticSession? = null
    @Volatile private var owner: IBinder? = null
    private val death = IBinder.DeathRecipient { cancel() }
    fun handle(message: Message): Boolean {
        if (message.what !in PREPARE..CANCEL) return false
        if (!trustedUid(message.sendingUid)) return true
        val reply = message.replyTo ?: return true
        if (message.what == PREPARE) {
            if (!message.data.isEmpty || !used.compareAndSet(false, true)) return true
            owner = reply.binder
            val current = PrivateDiagnosticSession(onTerminated = lifetime::cancel) { value ->
                reply.send(Message.obtain().apply { what = EVENT; data = Bundle().apply { putString("event", value.toString()) } })
            }
            session = current
            try { reply.binder.linkToDeath(death, 0) } catch (_: Exception) { current.cancel("caller-disconnected"); finished(); return true }
            Thread({
                try {
                    val directory = PrivateDiagnosticSource(context).prepare(current::checkActive)
                    val port = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1")).use { it.localPort }
                    require(port >= 1024)
                    Files.newOutputStream(File(directory.root, "launch.json").toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE).use {
                        it.write(JSONObject().put("schema", 1).put("port", port).toString().toByteArray(Charsets.UTF_8))
                    }
                    current.checkActive()
                    Thread({ current.readLoop() }, "diagnostic-private-reader").start()
                    val exit = lifetime.run { EmbeddedNode.runPrivate(directory.root.absolutePath, File(directory.root, "host.cjs").absolutePath) }
                    current.runtimeExited(exit)
                } catch (_: Exception) { current.cancel("isolated-startup-failed") }
                finally {
                    // Actual run returned (or preparation failed before entry).
                    // UI still waits for linked service process death before allowing restart.
                    runCatching { reply.send(Message.obtain().apply {
                        what = EVENT
                        data = Bundle().apply { putString("event", JSONObject().put("kind", "diagnostic-runtime-ended")
                            .put("productionEligible", false).put("fullStateComplete", false).put("exportReady", false).toString()) }
                    }) }
                    finished()
                }
            }, "diagnostic-private-node").start()
        } else if (reply.binder == owner) {
            val current = session ?: return true
            val values = Bundle(message.data)
            val command = message.what
            if (commands.isShutdown) return true
            commands.execute {
                try {
                    when (command) {
                        BEGIN -> { require(values.keySet() == setOf("page", "timeoutMs")); current.begin(requireNotNull(values.getString("page")), values.getInt("timeoutMs")) }
                        RECHECK -> { require(values.isEmpty); current.recheck() }
                        CANCEL -> { require(values.isEmpty); current.cancel() }
                    }
                } catch (_: Exception) { current.cancel("invalid-command") }
            }
        }
        return true
    }
    fun cancel() { session?.cancel(); lifetime.cancel() }
    fun close() { cancel(); owner?.let { runCatching { it.unlinkToDeath(death, 0) } }; commands.shutdownNow() }
    companion object {
        const val ACTION = "stsync.android.PRIVATE_DIAGNOSTIC"
        const val PREPARE = 100
        const val BEGIN = 101
        const val RECHECK = 102
        const val CANCEL = 103
        const val EVENT = 104
        fun trustedUid(uid: Int) = uid == android.os.Process.myUid()
    }
}
