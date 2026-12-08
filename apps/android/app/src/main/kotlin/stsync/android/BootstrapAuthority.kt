package stsync.android

// In-process ordering only. This does not order a remote revocation against a
// receipt already in flight, or revoke an import permit that was committed.
internal class BootstrapAuthority {
    class Connection internal constructor(val peerId: String, val generation: Long) {
        internal var open = true
        internal var capable = false
        internal var used = false
        internal var revision = 0L
    }
    class Request internal constructor(internal val connection: Connection, internal val revision: Long)
    class Attempt internal constructor(internal val request: Request) {
        val connection: Connection get() = request.connection
        @Volatile var reason: String? = null
            internal set
    }
    private val monitor = Any()
    private var generation = 0L
    private var current: Connection? = null
    private var attempt: Attempt? = null

    // Keep invalidation and its nonblocking lifecycle notification ordered.
    // Callers must not perform I/O or wait for the worker in this callback.
    fun <T> change(action: () -> T): T = synchronized(monitor) { action() }

    fun attach(peerId: String, capable: Boolean): Connection = synchronized(monitor) {
        current?.open = false
        attempt?.reason = "interrupted"
        generation = Math.addExact(generation, 1L)
        Connection(peerId, generation).also { it.capable = capable; current = it; attempt = null }
    }
    fun request(): Request? = synchronized(monitor) { current?.let { Request(it, it.revision) } }
    fun begin(request: Request?): Attempt = synchronized(monitor) {
        requireNotNull(request) { "请先连接电脑" }
        val connection = request.connection
        check(valid(request)) { "连接或授权已变更，请重新连接电脑" }
        // v1 has a session-wide request_id, not an attempt nonce. Do not let a
        // late same-session frame be interpreted as part of a restarted job.
        check(!connection.used) { "本次连接已执行过初始化，请重新连接电脑后继续" }
        connection.used = true
        Attempt(request).also { attempt = it }
    }
    private fun valid(request: Request) = current === request.connection && request.connection.open &&
        request.connection.capable && request.revision == request.connection.revision
    fun selected(connection: Connection): Boolean = synchronized(monitor) { current === connection }
    fun current(connection: Connection?): Boolean = synchronized(monitor) {
        connection != null && current === connection && connection.open
    }
    fun available(connection: Connection?): Boolean = synchronized(monitor) {
        connection != null && current === connection && connection.open && connection.capable
    }
    fun isUsed(connection: Connection?): Boolean = synchronized(monitor) {
        connection != null && current === connection && connection.used
    }
    fun check(attempt: Attempt?) = synchronized(monitor) {
        check(attempt != null && attempt.reason == null && valid(attempt.request)) { "初始化已取消或连接授权失效" }
    }
    fun cancel(reason: String): Attempt? = synchronized(monitor) {
        current?.let { it.revision = Math.addExact(it.revision, 1L) }
        attempt?.also { it.reason = reason }
    }
    fun detach(connection: Connection): Boolean = synchronized(monitor) {
        if (current !== connection || !connection.open) return@synchronized false
        connection.open = false
        attempt?.reason = "interrupted"
        true
    }
    fun updateCapabilities(connection: Connection, capable: Boolean): Boolean = synchronized(monitor) {
        if (current !== connection || !connection.open) return@synchronized false
        connection.capable = capable
        if (!capable) {
            connection.revision = Math.addExact(connection.revision, 1L)
            attempt?.reason = "interrupted"
        }
        true
    }
    // No network calls or queue waits are allowed under this monitor. NativeNode
    // invalidation and local cancellation use this same monitor synchronously.
    fun publish(attempt: Attempt, action: () -> Unit): Boolean = synchronized(monitor) {
        if (attempt.reason != null || !valid(attempt.request)) return@synchronized false
        action()
        true
    }
}
