package stsync.android

import org.json.JSONObject
import java.util.UUID
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

/** Protocol owner for a single isolated runtime. No HTTP command initiation. */
internal class PrivateDiagnosticSession(
    private val runtime: Runtime = NativeRuntime,
    private val onTerminated: () -> Unit = {},
    private val deliver: (JSONObject) -> Unit,
) {
    internal interface Runtime {
        fun state(): Int
        fun read(): JSONObject?
        fun send(value: JSONObject): Boolean
        fun close()
    }
    private object NativeRuntime : Runtime {
        override fun state() = EmbeddedNode.privateChannelState()
        override fun read() = EmbeddedNode.readPrivateMessage(250)
        override fun send(value: JSONObject) = EmbeddedNode.sendPrivateMessage(value, 1000)
        override fun close() = EmbeddedNode.closePrivate()
    }
    private val cancelled = AtomicBoolean(false)
    private val phase = AtomicReference("preparing")
    private val pages = HashSet<String>()
    private var loginSent = false
    private var job: String? = null
    private var claimedDeadline = 0L
    private fun exact(value: JSONObject, fields: Set<String>) {
        require(value.keys().asSequence().toSet() == fields) { "Unexpected diagnostic message fields" }
    }
    private fun text(value: JSONObject, key: String, maximum: Int): String {
        val item = value.get(key); require(item is String && item.length in 1..maximum && item.none { it.code < 32 })
        return item
    }
    private fun falseGate(value: JSONObject, key: String) { require(value.get(key) == false) }
    fun checkActive() { check(!cancelled.get()) { "Diagnostic session cancelled" } }
    fun state() = phase.get()
    fun cancel(reason: String = "cancelled") {
        if (!cancelled.compareAndSet(false, true)) return
        phase.set("failed")
        runCatching { runtime.close() }
        // Every failure route owns the same bounded runtime shutdown.
        runCatching { onTerminated() }
        // Never forward exception messages, raw IPC or credentials to diagnostics.
        runCatching { deliver(JSONObject().put("kind", "diagnostic-failed").put("reason", reason)
            .put("productionEligible", false).put("fullStateComplete", false).put("exportReady", false)) }
    }
    fun runtimeExited(code: Int) { cancel(if (code == 0) "runtime-exited" else "runtime-failed") }
    fun readLoop(timeoutMs: Long = 30000) {
        try {
            val end = System.nanoTime() + timeoutMs * 1_000_000L
            checkActive(); check(phase.compareAndSet("preparing", "starting"))
            while (runtime.state() != EmbeddedNode.PRIVATE_READY) {
                checkActive()
                check(runtime.state() != EmbeddedNode.PRIVATE_CLOSED && System.nanoTime() < end) { "Runtime channel did not become ready" }
                Thread.sleep(25)
            }
            checkActive(); check(phase.compareAndSet("starting", "listening"))
            while (!cancelled.get()) {
                check(runtime.state() != EmbeddedNode.PRIVATE_CLOSED)
                runtime.read()?.let { receive(it) }
                synchronized(this) {
                    if (claimedDeadline > 0 && System.currentTimeMillis() >= claimedDeadline) cancel("deadline")
                }
            }
        } catch (_: Exception) { cancel("channel-failed") }
    }
    @Synchronized fun begin(page: String, timeoutMs: Int) {
        checkActive()
        require(runtime.state() == EmbeddedNode.PRIVATE_READY && loginSent && job == null && page in pages && timeoutMs in 1..30000)
        val id = UUID.randomUUID().toString(); job = id; phase.set("command-starting")
        if (!runtime.send(JSONObject().put("kind", "begin-scoped").put("page", page).put("job", id).put("timeoutMs", timeoutMs))) cancel("send-failed")
    }
    @Synchronized fun recheck() {
        checkActive(); val id = requireNotNull(job)
        require(phase.get() == "claimed" && System.currentTimeMillis() < claimedDeadline)
        if (!runtime.send(JSONObject().put("kind", "recheck-scoped").put("job", id))) cancel("send-failed")
    }
    @Synchronized internal fun receive(value: JSONObject) {
        checkActive()
        val kind = text(value, "kind", 64)
        falseGate(value, "productionEligible")
        when (kind) {
            "diagnostic-failed" -> {
                exact(value, setOf("kind", "reason", "productionEligible"))
                require(value.get("reason") == "isolated-startup-failed")
                cancel("isolated-startup-failed"); return
            }
            "diagnostic-login" -> {
                exact(value, setOf("kind", "user", "password", "url", "productionEligible"))
                require(!loginSent)
                require(text(value, "user", 64) == "runtime-fixture")
                val password = text(value, "password", 128); require(password.length >= 32)
                val url = java.net.URI(text(value, "url", 128))
                require(url.scheme == "http" && url.host == "127.0.0.1" && url.port in 1..65535 &&
                    url.rawUserInfo == null && url.rawQuery == null && url.rawFragment == null && url.path in listOf("", "/"))
                loginSent = true; phase.set("browser-ready")
            }
            "private-page-ready" -> {
                exact(value, setOf("kind", "page", "user", "productionEligible"))
                require(loginSent && job == null && pages.size < 64 && text(value, "user", 64) == "runtime-fixture")
                val page = text(value, "page", 43); require(page.matches(Regex("[A-Za-z0-9_-]{43}")) && pages.add(page))
            }
            "private-command-started", "private-command-failed" -> {
                exact(value, setOf("kind", "job", "productionEligible")); require(text(value, "job", 96) == job)
                if (kind.endsWith("failed")) { cancel("command-failed"); return }
                require(phase.get() == "command-starting"); phase.set("draining")
            }
            "private-command-rejected" -> {
                exact(value, setOf("kind", "productionEligible")); cancel("command-rejected"); return
            }
            "private-command-invalidated" -> {
                exact(value, setOf("kind", "job", "reason", "productionEligible")); require(text(value, "job", 96) == job && value.get("reason") == "deadline")
                cancel("deadline"); return
            }
            "private-command-claimed" -> {
                exact(value, setOf("kind", "job", "observation", "deadline", "productionEligible", "fullStateComplete", "exportReady"))
                require(text(value, "job", 96) == job && value.get("observation") == "at-send-only" && phase.get() == "draining")
                falseGate(value, "fullStateComplete"); falseGate(value, "exportReady")
                val deadline = value.get("deadline"); require(deadline is Long || deadline is Int)
                claimedDeadline = (deadline as Number).toLong()
                require(claimedDeadline > System.currentTimeMillis() && claimedDeadline <= System.currentTimeMillis() + 30000)
                phase.set("claimed")
            }
            "private-command-observation" -> {
                exact(value, setOf("kind", "job", "current", "observation", "productionEligible", "fullStateComplete", "exportReady"))
                require(text(value, "job", 96) == job && value.get("observation") == "at-send-only" && phase.get() == "claimed")
                falseGate(value, "fullStateComplete"); falseGate(value, "exportReady"); require(value.get("current") is Boolean)
                if (!value.getBoolean("current")) { cancel("claim-invalidated"); return }
            }
            else -> error("Unsupported diagnostic message kind")
        }
        deliver(JSONObject(value.toString()))
    }
}
