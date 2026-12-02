package stsync.android

import java.io.File

internal enum class BootstrapCompletionState { READY, NOT_READY, UNKNOWN }

// The receiver owns sequencing; this boundary preserves the durable store's semantics.
// Host tests can inject failures without substituting the actual receiver or file I/O.
internal interface BootstrapReceiveStore : AutoCloseable {
    fun create(scope: BootstrapProtocol.Scope)
    fun job(id: String): InstanceBootstrapStore.Job?
    fun state(id: String, state: String)
    fun ready(id: String, snapshot: String, files: Long, bytes: Long, index: String)
    fun readyV2State(id: String, snapshot: String, files: Long, bytes: Long, index: String, entries: Long, directories: Long, state: BootstrapProtocol.BrowserState?) {
        require(state == null) { "Browser state persistence is not supported" }
        readyV2(id, snapshot, files, bytes, index, entries, directories)
    }
    fun readyV2(id: String, snapshot: String, files: Long, bytes: Long, index: String, entries: Long, directories: Long) {
        error("完整树接收存储不支持 v2")
    }
    fun page(id: String, sequence: Long, entries: List<BootstrapProtocol.Entry>, more: Boolean)
    fun entry(id: String, ordinal: Long): BootstrapProtocol.Entry?
    fun verified(id: String, ordinal: Long): Boolean
    fun markVerified(id: String, ordinal: Long)
    fun markVerifiedBatch(id: String, ordinals: List<Long>) {
        ordinals.forEach { markVerified(id, it) }
    }
    fun content(id: String, ordinal: Long, partial: Boolean = false): File
    // Cancellation checked by the store before its atomic completion commit.
    fun finish(id: String, attempt: String, checkCancelled: () -> Unit = {})
    fun completion(id: String, expected: InstanceBootstrapStore.Job, attempt: String): BootstrapCompletionState
    fun authorize(id: String, expected: InstanceBootstrapStore.Job, attempt: String)
    fun authorized(id: String, attempt: String): Boolean
}

internal class BootstrapReceiveDatabase(private val store: InstanceBootstrapStore) : BootstrapReceiveStore {
    override fun create(scope: BootstrapProtocol.Scope) = store.create(scope)
    override fun job(id: String) = store.job(id)
    override fun state(id: String, state: String) = store.state(id, state)
    override fun ready(id: String, snapshot: String, files: Long, bytes: Long, index: String) =
        store.ready(id, snapshot, files, bytes, index)
    override fun readyV2State(id: String, snapshot: String, files: Long, bytes: Long, index: String, entries: Long, directories: Long, state: BootstrapProtocol.BrowserState?) =
        store.ready(id, snapshot, files, bytes, index, entries, directories, state)
    override fun readyV2(id: String, snapshot: String, files: Long, bytes: Long, index: String, entries: Long, directories: Long) =
        store.ready(id, snapshot, files, bytes, index, entries, directories)
    override fun page(id: String, sequence: Long, entries: List<BootstrapProtocol.Entry>, more: Boolean) =
        store.page(id, sequence, entries, more)
    override fun entry(id: String, ordinal: Long) = store.entry(id, ordinal)
    override fun verified(id: String, ordinal: Long) = store.verified(id, ordinal)
    override fun markVerified(id: String, ordinal: Long) = store.markVerified(id, ordinal)
    override fun markVerifiedBatch(id: String, ordinals: List<Long>) = store.markVerifiedBatch(id, ordinals)
    override fun content(id: String, ordinal: Long, partial: Boolean) = store.content(id, ordinal, partial)
    override fun finish(id: String, attempt: String, checkCancelled: () -> Unit) = store.finish(id, attempt, checkCancelled)
    override fun completion(id: String, expected: InstanceBootstrapStore.Job, attempt: String) = store.completion(id, expected, attempt)
    override fun authorize(id: String, expected: InstanceBootstrapStore.Job, attempt: String) = store.authorize(id, expected, attempt)
    override fun authorized(id: String, attempt: String) = store.authorized(id, attempt)
    override fun close() = store.close()
}
