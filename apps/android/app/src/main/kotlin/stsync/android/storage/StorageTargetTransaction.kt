package stsync.android.storage

import java.util.UUID

enum class StoragePhase { PREPARED, COPYING, VERIFYING, READY_FOR_INTEGRATION, BLOCKED }

data class StorageTransaction(
    val id: String,
    val targetIdentity: String,
    val legacyInstanceReference: String,
    val workingIdentity: String,
    val workingGeneration: Long,
    val baseline: StorageSnapshot,
    val workingBefore: StorageSnapshot,
    val targetBefore: StorageSnapshot,
    val expected: StorageSnapshot,
    val phase: StoragePhase,
    val failure: StorageFailure? = null,
)

/** Production implementations must atomically persist before returning, and fail closed on corruption. */
interface StorageTransactionJournal {
    fun load(id: String): StorageTransaction?
    fun save(transaction: StorageTransaction)
}

/**
 * Implementation contract, not a Node filesystem shim. All methods run under a runtime/deployment
 * lease. The provider must use exclusively created generation directories named by transaction ID,
 * retain old generations, reject unexpected documents and duplicate names, and never replace a file.
 * copyCandidate is idempotent only when both existing candidates match the expected content exactly.
 * Readback enumerates and hashes actual bytes, including detecting unexpected extra files.
 * Provider operations must use URI identities, not derived POSIX paths.
 */
interface StorageTransactionIo {
    fun <T> exclusive(action: () -> T): T
    fun runtimeQuiescent(): Boolean
    fun workingIdentity(): String
    fun workingGeneration(): Long
    fun access(): TargetAccess
    fun privateFreeBytes(): Long?
    fun workingSnapshot(): StorageSnapshot
    fun targetSnapshot(): StorageSnapshot
    fun createCandidates(transaction: StorageTransaction)
    fun copyCandidate(transaction: StorageTransaction, file: PlannedFile)
    fun workingCandidateSnapshot(transaction: StorageTransaction): StorageSnapshot
    fun targetCandidateSnapshot(transaction: StorageTransaction): StorageSnapshot
}

/**
 * Small, in-memory correctness prototype; not suitable for large-instance integration.
 * Safe preparatory transaction only. Neither preparing nor recovering activates a new runtime,
 * updates a sync baseline, writes into the old instance, or reports a completed migration.
 * READY_FOR_INTEGRATION means both immutable candidates were verified, not that storage is active.
 */
class StorageTargetTransactionRunner(
    private val journal: StorageTransactionJournal,
    private val io: StorageTransactionIo,
) {
    fun prepare(
        baseline: StorageSnapshot,
        legacyInstanceReference: String,
        initialMigration: Boolean = false,
    ): StorageTransaction = io.exclusive {
        require(legacyInstanceReference.isNotBlank())
        requireQuiescent()
        val access = io.access().also { it.validate() }
        val workingIdentity = io.workingIdentity()
        val workingGeneration = io.workingGeneration()
        require(workingIdentity.isNotBlank() && workingGeneration >= 0)
        if (legacyInstanceReference != workingIdentity) {
            reject(StorageFailure.SOURCE_CHANGED, "Migration source is not the active working instance")
        }
        val working = io.workingSnapshot()
        val target = io.targetSnapshot()
        if (initialMigration && (target.files.isNotEmpty() || baseline.files.isNotEmpty())) {
            reject(StorageFailure.CONFLICT, "Initial migration requires a new empty managed target and no invented baseline")
        }
        val plan = StorageTargetPlanner.reconcile(baseline, working, target)
        if (plan.conflicts.isNotEmpty()) reject(StorageFailure.CONFLICT, "Conflicting files: ${plan.conflicts.size}")
        StorageTargetPlanner.checkSpace(plan, access.freeBytes, io.privateFreeBytes())
        StorageTransaction(
            UUID.randomUUID().toString(), access.identity, legacyInstanceReference, workingIdentity, workingGeneration,
            baseline, working, target, plan.snapshot(), StoragePhase.PREPARED,
        ).also(journal::save)
    }

    /** Restart repeats safe candidate creation/readback; it never replays an activation or deletion. */
    fun stageOrRecover(id: String, checkCancelled: () -> Unit = {}): StorageTransaction = io.exclusive {
        var current = journal.load(id) ?: reject(StorageFailure.JOURNAL_MISMATCH, "Migration journal is missing")
        if (current.id != id) reject(StorageFailure.JOURNAL_MISMATCH, "Migration journal identity differs")
        try {
            checkCancelled()
            validateUnchanged(current)
            val plan = StorageTargetPlanner.reconcile(current.baseline, current.workingBefore, current.targetBefore)
            if (plan.conflicts.isNotEmpty() || plan.snapshot() != current.expected) {
                reject(StorageFailure.JOURNAL_MISMATCH, "Stored migration plan does not match its source snapshots")
            }
            // Conservative on resume: require enough room for a full retry in addition to retained partials.
            StorageTargetPlanner.checkSpace(plan, io.access().freeBytes, io.privateFreeBytes())
            current = current.copy(phase = StoragePhase.COPYING, failure = null).also(journal::save)
            io.createCandidates(current)
            for (file in plan.files) {
                checkCancelled()
                requireQuiescent()
                validateWorkingIdentity(current)
                io.access().also { it.validate() }.let {
                    if (it.identity != current.targetIdentity) reject(StorageFailure.SOURCE_CHANGED, "Target identity changed")
                }
                io.copyCandidate(current, file)
            }
            current = current.copy(phase = StoragePhase.VERIFYING).also(journal::save)
            checkCancelled()
            if (io.workingCandidateSnapshot(current) != current.expected || io.targetCandidateSnapshot(current) != current.expected) {
                reject(StorageFailure.INTEGRITY_FAILURE, "Candidate readback differs from the planned contents")
            }
            validateUnchanged(current)
            checkCancelled()
            current.copy(phase = StoragePhase.READY_FOR_INTEGRATION).also(journal::save)
        } catch (error: Exception) {
            val failure = when (error) {
                is StorageTargetException -> error.failure
                is java.util.concurrent.CancellationException -> StorageFailure.CANCELLED
                else -> StorageFailure.IO_FAILURE
            }
            // Cancellation and unexpected I/O failures retain the candidates and the original source.
            journal.save(current.copy(phase = StoragePhase.BLOCKED, failure = failure))
            throw error
        }
    }

    /** There is deliberately no mutation API for activating a target until all integration gates pass. */
    fun requireActivationAvailable(): Nothing = reject(
        StorageFailure.ACTIVATION_DISABLED,
        "Target activation is disabled until lifecycle, provider and recovery acceptance pass",
    )

    private fun requireQuiescent() {
        if (!io.runtimeQuiescent()) reject(StorageFailure.RUNTIME_NOT_QUIESCENT, "Save and stop the runtime before changing persistent storage")
    }

    private fun validateWorkingIdentity(transaction: StorageTransaction) {
        if (io.workingIdentity() != transaction.workingIdentity || io.workingGeneration() != transaction.workingGeneration ||
            transaction.legacyInstanceReference != transaction.workingIdentity) {
            reject(StorageFailure.SOURCE_CHANGED, "Working instance identity or generation changed")
        }
    }

    private fun validateUnchanged(transaction: StorageTransaction) {
        requireQuiescent()
        validateWorkingIdentity(transaction)
        val access = io.access().also { it.validate() }
        if (access.identity != transaction.targetIdentity || io.workingSnapshot() != transaction.workingBefore ||
            io.targetSnapshot() != transaction.targetBefore) {
            reject(StorageFailure.SOURCE_CHANGED, "Source or target changed; preview a new transaction")
        }
    }
}
