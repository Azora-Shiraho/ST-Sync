package stsync.android

import org.json.JSONArray
import org.json.JSONObject

// All calls run on the owning Receiver worker. No UI entry point and no T1 retry.
internal interface BootstrapRecoveryStore : AutoCloseable {
    fun inspect(id: String): InstanceBootstrapStore.RecoveryRecord
    fun verify(expected: InstanceBootstrapStore.RecoveryRecord, check: () -> Unit)
    fun authorize(expected: InstanceBootstrapStore.RecoveryRecord)
}
internal class BootstrapRecoveryDatabase(private val store: InstanceBootstrapStore) : BootstrapRecoveryStore {
    override fun inspect(id: String) = store.inspectRecovery(id)
    override fun verify(expected: InstanceBootstrapStore.RecoveryRecord, check: () -> Unit) = store.verifyRecoveryFiles(expected, check)
    override fun authorize(expected: InstanceBootstrapStore.RecoveryRecord) =
        store.authorize(expected.job.scope.job, expected.job, expected.job.completionAttempt)
    override fun close() = store.close()
}

internal class BootstrapRecoveryCoordinator(
    private val store: BootstrapRecoveryStore,
    private val expected: InstanceBootstrapStore.RecoveryRecord,
    private val authority: BootstrapAuthority,
    private val attempt: BootstrapAuthority.Attempt,
    private val transport: InstanceBootstrapReceiver.Transport,
) : AutoCloseable {
    data class Outcome(val phase: String, val detail: String)
    private enum class Stage { NEW, READY, COMPLETE, DONE }
    private var stage = Stage.NEW
    private var candidate: InstanceBootstrapStore.RecoveryRecord? = null
    private var publicationStarted = false
    val job get() = expected.job

    private fun sameOriginal(observed: InstanceBootstrapStore.RecoveryRecord): Boolean =
        observed.job.copy(state = expected.job.state) == expected.job &&
            (!expected.permitted || observed.permitted)
    private fun check() = authority.check(attempt)
    fun start(): Outcome? {
        check()
        require(job.state == if (expected.permitted) "ready_for_import" else "completion_pending")
        require(attempt.connection.peerId == job.scope.peer && transport.peerId == job.scope.peer)
        val observed = store.inspect(job.scope.job)
        require(sameOriginal(observed)) { "恢复记录发生变化" }
        if (observed.permitted) {
            store.verify(observed, ::check)
            check()
            stage = Stage.DONE
            return Outcome("ready_for_import", "已核对原有许可与文件，未重新发布许可。")
        }
        candidate = observed
        stage = Stage.READY
        send(11, "resume", JSONObject().put("source_relative", job.scope.sourceRelative)
            .put("categories", JSONArray(job.scope.categories.sorted()))
            .put("max_bytes", job.scope.maxBytes.toString()).put("max_file_bytes", job.scope.maxFileBytes.toString()))
        return null
    }
    fun onControl(type: Int, body: JSONObject): Outcome? {
        check()
        require(stage == Stage.READY || stage == Stage.COMPLETE)
        val b = body.getJSONObject("bootstrap")
        require(BootstrapProtocol.string(body, "task_id") == job.scope.job && BootstrapProtocol.wireVersion(b) == job.scope.version &&
            BootstrapProtocol.string(b, "job_id") == job.scope.job && BootstrapProtocol.string(b, "mapping_id") == job.scope.mapping &&
            BootstrapProtocol.string(b, "root_id") == job.scope.root && BootstrapProtocol.string(b, "snapshot_id") == job.snapshot)
        require(type != 15) { "对端拒绝原快照恢复" }
        require(type == 13 && BootstrapProtocol.string(b, "op") == if (stage == Stage.READY) "ready" else "complete")
        require(BootstrapProtocol.string(b, "scope_digest") == job.scope.digest() && BootstrapProtocol.string(b, "index_digest") == job.indexDigest &&
            BootstrapProtocol.totals(b, job.scope.version) == BootstrapProtocol.Totals(job.entries, job.files, job.directories, job.bytes))
        require(BootstrapProtocol.browserState(b, job.scope.version, job.scope.job) == job.browserState) { "恢复浏览器来源绑定发生变化" }
        val record = requireNotNull(candidate)
        // Rehash both before finish and after its receipt. This is observation-
        // time integrity, not filesystem immutability; import must still rehash.
        store.verify(record, ::check)
        check()
        if (stage == Stage.READY) {
            stage = Stage.COMPLETE
            send(12, "finish", summary())
            return null
        }
        var observed: InstanceBootstrapStore.RecoveryRecord? = null
        val entered = authority.publish(attempt) {
            publicationStarted = true
            runCatching { store.authorize(record) }
            // Do not retry T2 after a lost return. Only an independent committed
            // permit with the original binding can establish the result.
            observed = runCatching { store.inspect(job.scope.job) }.getOrNull()
        }
        stage = Stage.DONE
        return when {
            !entered -> refused()
            observed?.let { it.permitted && sameOriginal(it) } == true ->
                Outcome("ready_for_import", "原快照和文件已重新核验，原完成尝试已取得导入许可。")
            else -> unknown()
        }
    }
    private fun summary() = JSONObject().put("scope_digest", job.scope.digest()).put("index_digest", job.indexDigest)
        .put("total_files", job.files.toString()).put("total_bytes", job.bytes.toString())
        .also { if (job.scope.version == 2) it.put("total_entries", job.entries.toString()).put("total_directories", job.directories.toString()) }
        .also { summary -> job.browserState?.let { summary.put("browser_state", it.json()) } }
    private fun send(type: Int, op: String, extra: JSONObject) {
        check()
        val binding = JSONObject().put("version", job.scope.version).put("op", op).put("job_id", job.scope.job)
            .put("mapping_id", job.scope.mapping).put("root_id", job.scope.root).put("snapshot_id", job.snapshot)
        if (job.scope.version == 2) binding.put("tree_policy", job.scope.treePolicy)
        extra.keys().forEach { binding.put(it, extra.get(it)) }
        transport.sendControl(type, job.scope.job, JSONObject().put("bootstrap", binding))
    }
    fun failed(): Outcome { stage = Stage.DONE; return if (publicationStarted) unknown() else refused() }
    private fun refused() = Outcome("recovery_refused", "恢复核对未通过，未确认导入资格；原记录和文件已保留。")
    private fun unknown() = Outcome("permission_unknown", "导入许可结果无法确认；不能宣称取消或回滚，请用新连接和新Store重新核对。")
    override fun close() = store.close()
}
