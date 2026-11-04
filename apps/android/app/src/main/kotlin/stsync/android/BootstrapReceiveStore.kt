package stsync.android

import java.io.File

// The receiver owns sequencing; this boundary preserves the durable store's semantics.
// Host tests can inject failures without substituting the actual receiver or file I/O.
internal interface BootstrapReceiveStore : AutoCloseable {
    fun create(scope: BootstrapProtocol.Scope)
    fun job(id: String): InstanceBootstrapStore.Job?
    fun state(id: String, state: String)
    fun ready(id: String, snapshot: String, files: Long, bytes: Long, index: String)
    fun page(id: String, sequence: Long, entries: List<BootstrapProtocol.Entry>, more: Boolean)
    fun entry(id: String, ordinal: Long): BootstrapProtocol.Entry?
    fun verified(id: String, ordinal: Long): Boolean
    fun markVerified(id: String, ordinal: Long)
    fun content(id: String, ordinal: Long, partial: Boolean = false): File
    fun finish(id: String)
}

internal class BootstrapReceiveDatabase(private val store: InstanceBootstrapStore) : BootstrapReceiveStore {
    override fun create(scope: BootstrapProtocol.Scope) = store.create(scope)
    override fun job(id: String) = store.job(id)
    override fun state(id: String, state: String) = store.state(id, state)
    override fun ready(id: String, snapshot: String, files: Long, bytes: Long, index: String) =
        store.ready(id, snapshot, files, bytes, index)
    override fun page(id: String, sequence: Long, entries: List<BootstrapProtocol.Entry>, more: Boolean) =
        store.page(id, sequence, entries, more)
    override fun entry(id: String, ordinal: Long) = store.entry(id, ordinal)
    override fun verified(id: String, ordinal: Long) = store.verified(id, ordinal)
    override fun markVerified(id: String, ordinal: Long) = store.markVerified(id, ordinal)
    override fun content(id: String, ordinal: Long, partial: Boolean) = store.content(id, ordinal, partial)
    override fun finish(id: String) = store.finish(id)
    override fun close() = store.close()
}
