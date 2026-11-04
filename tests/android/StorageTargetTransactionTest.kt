package stsync.android.storage

import java.security.MessageDigest

private var checks = 0
private fun verify(value: Boolean) { check(value); checks++ }
private fun blocked(failure: StorageFailure, action: () -> Unit) {
    try { action(); error("Expected $failure") }
    catch (error: StorageTargetException) { verify(error.failure == failure) }
}
private fun fingerprint(value: String) = StoredFile(value.toByteArray().size.toLong(),
    MessageDigest.getInstance("SHA-256").digest(value.toByteArray()).joinToString("") { "%02x".format(it) })
private fun snapshot(vararg pairs: Pair<String, String>) = StorageSnapshot(pairs.associate { it.first to fingerprint(it.second) })
private val empty = snapshot()
private val old = snapshot("chats/a.jsonl" to "old")
private val local = snapshot("chats/a.jsonl" to "local")
private val remote = snapshot("chats/a.jsonl" to "remote")

private class Journal : StorageTransactionJournal {
    val rows = mutableMapOf<String, StorageTransaction>()
    var fail = false
    override fun load(id: String) = rows[id]
    override fun save(transaction: StorageTransaction) { if (fail) error("disk full"); rows[transaction.id] = transaction }
}

private class MemoryIo : StorageTransactionIo {
    var quiescent = true
    var instanceIdentity = "legacy"
    var instanceGeneration = 1L
    var grant = TargetAccess("target-1", true, true, true, true, true, true, Long.MAX_VALUE)
    var privateFree: Long? = Long.MAX_VALUE
    var working = old
    var target = empty
    val localCandidates = mutableMapOf<String, MutableMap<String, StoredFile>>()
    val targetCandidates = mutableMapOf<String, MutableMap<String, StoredFile>>()
    var copies = 0
    var failAt = Int.MAX_VALUE
    var mutateOnCopy = false
    var createCalls = 0
    override fun <T> exclusive(action: () -> T): T = action()
    override fun runtimeQuiescent() = quiescent
    override fun workingIdentity() = instanceIdentity
    override fun workingGeneration() = instanceGeneration
    override fun access() = grant
    override fun privateFreeBytes() = privateFree
    override fun workingSnapshot() = working
    override fun targetSnapshot() = target
    override fun createCandidates(transaction: StorageTransaction) {
        createCalls++
        localCandidates.getOrPut(transaction.id) { mutableMapOf() }
        targetCandidates.getOrPut(transaction.id) { mutableMapOf() }
    }
    override fun copyCandidate(transaction: StorageTransaction, file: PlannedFile) {
        if (++copies == failAt) error("provider disappeared")
        val source = if (file.source == CopySource.WORKING) working else target
        if (source.files[file.path] != file.content) reject(StorageFailure.SOURCE_CHANGED, "source changed")
        for (candidate in listOf(localCandidates.getValue(transaction.id), targetCandidates.getValue(transaction.id))) {
            if (candidate[file.path] != null && candidate[file.path] != file.content) reject(StorageFailure.INTEGRITY_FAILURE, "never overwrite")
            candidate[file.path] = file.content
        }
        if (mutateOnCopy) working = remote
    }
    override fun workingCandidateSnapshot(transaction: StorageTransaction) = StorageSnapshot(localCandidates.getValue(transaction.id))
    override fun targetCandidateSnapshot(transaction: StorageTransaction) = StorageSnapshot(targetCandidates.getValue(transaction.id))
}

fun main() {
    verify(!StorageTargetFeature.enabled)
    for (path in listOf("/root", "../a", "a/../b", "a//b", "a\\b", "C:/a", "a/", "a\u0000b", "./a", "a\u007fb")) {
        blocked(StorageFailure.INVALID_PATH) { snapshot(path to "x") }
    }
    blocked(StorageFailure.INVALID_PATH) { snapshot("a" to "x", "a/b" to "y") }
    val map = mutableMapOf("x" to fingerprint("original"))
    val frozen = StorageSnapshot(map)
    map.clear()
    verify(frozen.files.size == 1)
    verify(StorageTargetPlanner.reconcile(old, local, old).snapshot() == local)
    verify(StorageTargetPlanner.reconcile(old, old, remote).snapshot() == remote)
    verify(StorageTargetPlanner.reconcile(old, remote, remote).snapshot() == remote)
    verify(StorageTargetPlanner.reconcile(old, local, remote).conflicts == listOf("chats/a.jsonl"))
    verify(StorageTargetPlanner.reconcile(old, empty, old).snapshot() == empty)
    verify(StorageTargetPlanner.reconcile(old, old, empty).snapshot() == empty)
    verify(StorageTargetPlanner.reconcile(old, empty, local).conflicts.isNotEmpty())
    verify(StorageTargetPlanner.reconcile(empty, snapshot("a" to "x"), snapshot("a/b" to "y")).conflicts.isNotEmpty())
    verify(StorageTargetPlanner.reconcile(empty, snapshot("A/x" to "x", "a/y" to "y"), empty).conflicts.isNotEmpty())
    verify(StorageTargetPlanner.reconcile(empty, snapshot("é" to "x", "e\u0301" to "y"), empty).conflicts.isNotEmpty())
    val plan = StorageTargetPlanner.reconcile(empty, old, empty)
    blocked(StorageFailure.UNKNOWN_CAPACITY) { StorageTargetPlanner.checkSpace(plan, null, Long.MAX_VALUE) }
    blocked(StorageFailure.INSUFFICIENT_SPACE) { StorageTargetPlanner.checkSpace(plan, 1, Long.MAX_VALUE) }
    blocked(StorageFailure.INSUFFICIENT_SPACE) { StorageTargetPlanner.checkSpace(plan, Long.MAX_VALUE, 1) }
    val huge = StoragePlan(listOf(PlannedFile("huge", StoredFile(Long.MAX_VALUE, "a".repeat(64)), CopySource.WORKING)), emptyList())
    blocked(StorageFailure.INSUFFICIENT_SPACE) { StorageTargetPlanner.checkSpace(huge, Long.MAX_VALUE, Long.MAX_VALUE) }

    fun setup() = Pair(Journal(), MemoryIo())
    run {
        val (journal, io) = setup()
        val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(empty, "legacy", initialMigration = true)
        verify(tx.phase == StoragePhase.PREPARED && io.createCalls == 0)
        verify(runner.stageOrRecover(tx.id).phase == StoragePhase.READY_FOR_INTEGRATION)
        verify(io.working == old && io.target == empty)
        verify(io.workingCandidateSnapshot(tx) == old && io.targetCandidateSnapshot(tx) == old)
        verify(runner.stageOrRecover(tx.id).phase == StoragePhase.READY_FOR_INTEGRATION)
        blocked(StorageFailure.ACTIVATION_DISABLED) { runner.requireActivationAvailable() }
        verify(io.working == old && io.target == empty)
    }
    run {
        val (journal, io) = setup(); io.target = old
        val runner = StorageTargetTransactionRunner(journal, io)
        blocked(StorageFailure.CONFLICT) { runner.prepare(empty, "legacy", initialMigration = true) }
        verify(journal.rows.isEmpty() && io.createCalls == 0)
    }
    run {
        val (journal, io) = setup(); io.working = local; io.target = old
        val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(old, "legacy")
        runner.stageOrRecover(tx.id)
        verify(io.targetCandidateSnapshot(tx) == local && io.target == old)
    }
    run {
        val (journal, io) = setup(); io.working = old; io.target = remote
        val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(old, "legacy")
        runner.stageOrRecover(tx.id)
        verify(io.workingCandidateSnapshot(tx) == remote && io.working == old)
    }
    run {
        val (journal, io) = setup(); io.quiescent = false
        blocked(StorageFailure.RUNTIME_NOT_QUIESCENT) { StorageTargetTransactionRunner(journal, io).prepare(empty, "legacy") }
        verify(journal.rows.isEmpty())
    }
    for ((failure, grant) in listOf(
        StorageFailure.PERMISSION_LOST to MemoryIo().grant.copy(persistentRead = false),
        StorageFailure.READ_ONLY to MemoryIo().grant.copy(persistentWrite = false),
        StorageFailure.RESTRICTED_DIRECTORY to MemoryIo().grant.copy(directoryAllowed = false),
        StorageFailure.TARGET_UNAVAILABLE to MemoryIo().grant.copy(available = false),
        StorageFailure.UNSUPPORTED_PROVIDER to MemoryIo().grant.copy(canReadBack = false),
    )) {
        val (journal, io) = setup(); io.grant = grant
        blocked(failure) { StorageTargetTransactionRunner(journal, io).prepare(empty, "legacy") }
        verify(journal.rows.isEmpty())
    }
    run {
        val (journal, io) = setup(); io.working = snapshot("a" to "1", "b" to "2"); io.failAt = 2
        val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(empty, "legacy")
        try { runner.stageOrRecover(tx.id); error("Expected interruption") } catch (error: IllegalStateException) { verify(error.message == "provider disappeared") }
        verify(journal.load(tx.id)?.phase == StoragePhase.BLOCKED)
        verify(io.target == empty && io.localCandidates[tx.id]?.size == 1)
        io.failAt = Int.MAX_VALUE
        verify(StorageTargetTransactionRunner(journal, io).stageOrRecover(tx.id).phase == StoragePhase.READY_FOR_INTEGRATION)
    }
    for (mutation in listOf<(MemoryIo) -> Unit>(
        { it.working = local }, { it.target = remote }, { it.grant = it.grant.copy(identity = "replacement") },
        { it.instanceIdentity = "same-content-other-instance" }, { it.instanceGeneration++ },
    )) {
        val (journal, io) = setup(); val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(empty, "legacy"); mutation(io)
        blocked(StorageFailure.SOURCE_CHANGED) { runner.stageOrRecover(tx.id) }
        verify(io.createCalls == 0 && journal.load(tx.id)?.phase == StoragePhase.BLOCKED)
    }
    run {
        val (journal, io) = setup(); val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(empty, "legacy"); io.grant = io.grant.copy(persistentRead = false)
        blocked(StorageFailure.PERMISSION_LOST) { runner.stageOrRecover(tx.id) }
        verify(io.createCalls == 0)
    }
    run {
        val (journal, io) = setup(); val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(empty, "legacy"); io.mutateOnCopy = true
        blocked(StorageFailure.SOURCE_CHANGED) { runner.stageOrRecover(tx.id) }
        verify(journal.load(tx.id)?.phase == StoragePhase.BLOCKED)
    }
    run {
        val (journal, io) = setup(); val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(empty, "legacy"); io.createCandidates(tx)
        io.targetCandidates.getValue(tx.id)["unexpected"] = fingerprint("bad")
        blocked(StorageFailure.INTEGRITY_FAILURE) { runner.stageOrRecover(tx.id) }
        verify(io.target == empty)
    }
    run {
        val (journal, io) = setup(); val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(empty, "legacy"); io.createCandidates(tx)
        io.targetCandidates.getValue(tx.id)["chats/a.jsonl"] = fingerprint("different")
        blocked(StorageFailure.INTEGRITY_FAILURE) { runner.stageOrRecover(tx.id) }
        verify(io.targetCandidates.getValue(tx.id)["chats/a.jsonl"] == fingerprint("different"))
    }
    run {
        val (journal, io) = setup(); val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(empty, "legacy")
        try { runner.stageOrRecover(tx.id) { throw java.util.concurrent.CancellationException("cancelled") }; error("Expected cancel") }
        catch (error: IllegalStateException) { verify(error.message == "cancelled") }
        verify(io.createCalls == 0 && journal.load(tx.id)?.phase == StoragePhase.BLOCKED)
        verify(journal.load(tx.id)?.failure == StorageFailure.CANCELLED)
    }
    run {
        val (journal, io) = setup(); val runner = StorageTargetTransactionRunner(journal, io)
        val tx = runner.prepare(empty, "legacy"); journal.rows[tx.id] = tx.copy(expected = remote)
        blocked(StorageFailure.JOURNAL_MISMATCH) { runner.stageOrRecover(tx.id) }
        verify(io.createCalls == 0)
    }
    run {
        val (journal, io) = setup(); journal.fail = true
        try { StorageTargetTransactionRunner(journal, io).prepare(empty, "legacy"); error("Expected disk failure") }
        catch (error: IllegalStateException) { verify(error.message == "disk full") }
        verify(io.createCalls == 0)
    }
    run {
        val (journal, io) = setup()
        blocked(StorageFailure.SOURCE_CHANGED) { StorageTargetTransactionRunner(journal, io).prepare(empty, "not-active-instance") }
        verify(journal.rows.isEmpty())
    }
    println("Storage target foundation: $checks checks passed; runtime activation remains disabled")
}
