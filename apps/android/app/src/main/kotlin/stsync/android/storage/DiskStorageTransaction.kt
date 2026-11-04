package stsync.android.storage

import java.io.Closeable
import java.util.UUID

data class SelectedIndexedFile(val file: IndexedFile, val source: CopySource)

/** Sorted three-way merge. Only three heads and one pending result are held in memory. */
class ThreeWayManifestMerge(
    baseline: DiskManifestIndex, working: DiskManifestIndex, target: DiskManifestIndex,
) : Iterator<SelectedIndexedFile>, Closeable {
    private val readers: Array<DiskManifestIndex.Cursor> = run {
        val opened = ArrayList<DiskManifestIndex.Cursor>(3)
        try { for (index in listOf(baseline, working, target)) opened += index.cursor(); opened.toTypedArray() }
        catch (error: Exception) { opened.forEach { it.close() }; throw error }
    }
    private val heads = arrayOfNulls<IndexedFile>(3)
    private var initialized = false
    private var pending: SelectedIndexedFile? = null
    private var finished = false
    private fun advance() {
        if (pending != null || finished) return
        if (!initialized) { readers.indices.forEach { heads[it] = readers[it].next() }; initialized = true }
        while (true) {
            val path = heads.filterNotNull().minOfOrNull { it.path } ?: run { finished = true; return }
            val old = heads[0]?.takeIf { it.path == path }?.content
            val local = heads[1]?.takeIf { it.path == path }?.content
            val remote = heads[2]?.takeIf { it.path == path }?.content
            val content: StoredFile?
            val source: CopySource
            when {
                local == remote -> { content = local; source = CopySource.WORKING }
                local == old -> { content = remote; source = CopySource.TARGET }
                remote == old -> { content = local; source = CopySource.WORKING }
                else -> reject(StorageFailure.CONFLICT, "Both sides changed: $path")
            }
            readers.indices.forEach { if (heads[it]?.path == path) heads[it] = readers[it].next() }
            if (content != null) { pending = SelectedIndexedFile(IndexedFile(path, content), source); return }
        }
    }
    override fun hasNext(): Boolean { advance(); return pending != null }
    override fun next(): SelectedIndexedFile { advance(); return (pending ?: throw NoSuchElementException()).also { pending = null } }
    override fun close() { readers.forEach { it.close() } }
}

data class DiskStorageTransaction(
    val id: String,
    val workingIdentity: String,
    val workingGeneration: Long,
    val targetIdentity: String,
    val baseline: ManifestIndexRef,
    val workingBefore: ManifestIndexRef,
    val targetBefore: ManifestIndexRef,
    val expected: ManifestIndexRef,
    val phase: StoragePhase,
    val lastCopiedPath: String? = null,
    val failure: StorageFailure? = null,
)

interface DiskStorageJournal {
    /** Authoritative read under the storage lease: null means no committed descriptor for this ID. */
    fun load(id: String): DiskStorageTransaction?
    /** Must atomically sync a small descriptor; it must never serialize entries. */
    fun save(transaction: DiskStorageTransaction)
}

data class CandidateReceipt(val actualRelativePath: String, val content: StoredFile)
data class CandidatePairReceipt(val working: CandidateReceipt, val target: CandidateReceipt)

/**
 * Real SAF adapter remains unimplemented. Provider-created names must be checked, not inferred.
 * Each receipt must identify the actual returned document and contain a readback hash/size.
 * Candidate directories are created exclusively by transaction identity; an existing unequal file
 * is a conflict, never an overwrite. Repeated copies must re-read matching candidates and fill
 * absent candidates independently on either side. Old active generations are retained. TargetAccess.freeBytes
 * must describe the target volume, not private storage. Unknown capacity blocks copying.
 */
interface DiskStorageIo {
    fun <T> exclusive(action: () -> T): T
    fun runtimeQuiescent(): Boolean
    fun workingIdentity(): String
    fun workingGeneration(): Long
    fun access(): TargetAccess
    fun privateFreeBytes(): Long?
    /** Must freshly scan under the lease, not return a stale cached index. */
    fun currentWorkingIndex(): DiskManifestIndex
    fun currentTargetIndex(): DiskManifestIndex
    fun createCandidates(transaction: DiskStorageTransaction)
    fun copyAndReadBack(transaction: DiskStorageTransaction, selected: SelectedIndexedFile): CandidatePairReceipt
    fun workingCandidateIndex(transaction: DiskStorageTransaction): DiskManifestIndex
    fun targetCandidateIndex(transaction: DiskStorageTransaction): DiskManifestIndex
}

/** Disk-backed successor. Activation stays unavailable; READY means verified candidates only. */
class DiskStorageTransactionRunner(
    private val indexRoot: java.io.File,
    private val journal: DiskStorageJournal,
    private val io: DiskStorageIo,
    private val checkCancelled: () -> Unit = {},
) {
    private fun same(left: ManifestIndexRef, right: ManifestIndexRef) =
        left.digest == right.digest && left.count == right.count && left.contentBytes == right.contentBytes && left.indexBytes == right.indexBytes
    private fun open(ref: ManifestIndexRef) = DiskManifestIndex.open(indexRoot, ref)
    private fun budget(expected: ManifestIndexRef) {
        val target = io.access().also { it.validate() }.freeBytes
        val private = io.privateFreeBytes()
        if (target == null || private == null) reject(StorageFailure.UNKNOWN_CAPACITY, "Both storage budgets must be known")
        val required = try { Math.addExact(expected.contentBytes, 32L * 1024 * 1024) }
        catch (_: ArithmeticException) { reject(StorageFailure.INSUFFICIENT_SPACE, "Candidate size exceeds supported accounting") }
        if (target < required || private < required) reject(StorageFailure.INSUFFICIENT_SPACE, "Cannot retain old generations and prepare complete candidates")
    }
    private fun checkIdentity(tx: DiskStorageTransaction) {
        checkCancelled()
        if (!io.runtimeQuiescent()) reject(StorageFailure.RUNTIME_NOT_QUIESCENT, "Runtime must be saved and stopped")
        val access = io.access().also { it.validate() }
        if (access.identity != tx.targetIdentity || io.workingIdentity() != tx.workingIdentity || io.workingGeneration() != tx.workingGeneration) {
            reject(StorageFailure.SOURCE_CHANGED, "Working instance, generation or target changed")
        }
    }
    private fun checkSources(tx: DiskStorageTransaction) {
        checkIdentity(tx)
        if (!same(io.currentWorkingIndex().ref, tx.workingBefore) || !same(io.currentTargetIndex().ref, tx.targetBefore)) {
            reject(StorageFailure.SOURCE_CHANGED, "Working or target contents changed")
        }
    }
    fun prepare(baseline: DiskManifestIndex, initialMigration: Boolean = false): DiskStorageTransaction = io.exclusive {
        checkCancelled()
        if (!io.runtimeQuiescent()) reject(StorageFailure.RUNTIME_NOT_QUIESCENT, "Runtime must be saved and stopped")
        val access = io.access().also { it.validate() }
        val identity = io.workingIdentity(); val generation = io.workingGeneration()
        require(identity.isNotBlank() && generation >= 0)
        val working = io.currentWorkingIndex(); val target = io.currentTargetIndex()
        if (initialMigration && (baseline.ref.count != 0L || target.ref.count != 0L)) reject(StorageFailure.CONFLICT, "Initial migration requires an empty managed target")
        val id = UUID.randomUUID().toString()
        var expected: DiskManifestIndex? = null
        var saveAttempted = false
        try {
            val built = ThreeWayManifestMerge(baseline, working, target).use { merge ->
                DiskManifestIndex.build(indexRoot, object : Iterator<IndexedFile> {
                    override fun hasNext() = merge.hasNext()
                    override fun next() = merge.next().file
                }, checkCancelled = checkCancelled).also { expected = it }
            }
            val tx = DiskStorageTransaction(id, identity, generation, access.identity,
                baseline.ref, working.ref, target.ref, built.ref, StoragePhase.PREPARED)
            budget(built.ref)
            checkSources(tx)
            saveAttempted = true
            journal.save(tx)
            tx
        } catch (error: Exception) {
            // save may throw after its atomic replacement. Never delete a possibly referenced index.
            val unreferenced = if (!saveAttempted) true else try {
                journal.load(id) == null
            } catch (readError: Exception) {
                if (readError !== error) error.addSuppressed(readError)
                false
            }
            if (unreferenced) try {
                expected?.discardUnreferenced()
            } catch (cleanupError: Exception) {
                if (cleanupError !== error) error.addSuppressed(cleanupError)
            }
            throw error
        }
    }
    fun stageOrRecover(id: String): DiskStorageTransaction = io.exclusive {
        var tx = journal.load(id) ?: reject(StorageFailure.JOURNAL_MISMATCH, "Transaction descriptor is missing")
        if (tx.id != id) reject(StorageFailure.JOURNAL_MISMATCH, "Transaction identity differs")
        try {
            checkSources(tx)
            val expected = open(tx.expected)
            budget(expected.ref)
            // Recompute and compare as two streams: no extra full manifest or leaked retry index.
            val baseline = open(tx.baseline); val working = open(tx.workingBefore); val target = open(tx.targetBefore)
            ThreeWayManifestMerge(baseline, working, target).use { merge ->
                expected.cursor().use { cursor ->
                    while (merge.hasNext()) {
                        checkCancelled()
                        if (merge.next().file != cursor.next()) reject(StorageFailure.JOURNAL_MISMATCH, "Expected index does not match source generations")
                    }
                    if (cursor.next() != null) reject(StorageFailure.JOURNAL_MISMATCH, "Expected index contains extra entries")
                }
            }
            if (tx.lastCopiedPath != null) {
                // A cursor is a progress hint, never evidence of copied content. Validate the hint,
                // but recheck every candidate below so lost acknowledged files can be recovered.
                var found = false
                expected.cursor().use { cursor ->
                    while (true) { checkCancelled(); val row = cursor.next() ?: break; if (row.path == tx.lastCopiedPath) found = true }
                }
                if (!found) reject(StorageFailure.JOURNAL_MISMATCH, "Copy cursor is not in the expected index")
            }
            tx = tx.copy(phase = StoragePhase.COPYING, lastCopiedPath = null, failure = null).also(journal::save)
            io.createCandidates(tx)
            ThreeWayManifestMerge(baseline, working, target).use { merge ->
                var sinceCheckpoint = 0
                while (merge.hasNext()) {
                    checkIdentity(tx)
                    val selected = merge.next()
                    val receipt = io.copyAndReadBack(tx, selected)
                    for (actual in listOf(receipt.working, receipt.target)) {
                        if (actual.actualRelativePath != selected.file.path) reject(StorageFailure.CONFLICT, "Provider renamed or redirected a candidate document")
                        if (actual.content != selected.file.content) reject(StorageFailure.INTEGRITY_FAILURE, "Candidate content readback differs")
                    }
                    tx = tx.copy(lastCopiedPath = selected.file.path)
                    if (++sinceCheckpoint >= 128) { journal.save(tx); sinceCheckpoint = 0 }
                }
            }
            tx = tx.copy(phase = StoragePhase.VERIFYING).also(journal::save)
            checkIdentity(tx)
            val localCandidate = io.workingCandidateIndex(tx)
            val targetCandidate = io.targetCandidateIndex(tx)
            localCandidate.verify(); targetCandidate.verify()
            if (!same(localCandidate.ref, expected.ref) || !same(targetCandidate.ref, expected.ref)) {
                reject(StorageFailure.INTEGRITY_FAILURE, "Full candidate manifest differs; no activation performed")
            }
            checkSources(tx)
            tx.copy(phase = StoragePhase.READY_FOR_INTEGRATION).also(journal::save)
        } catch (error: Exception) {
            val reason = when (error) {
                is StorageTargetException -> error.failure
                is java.util.concurrent.CancellationException -> StorageFailure.CANCELLED
                else -> StorageFailure.IO_FAILURE
            }
            journal.save(tx.copy(phase = StoragePhase.BLOCKED, failure = reason))
            throw error
        }
    }
}
