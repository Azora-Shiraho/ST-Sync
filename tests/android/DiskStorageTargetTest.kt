package stsync.android.storage

import java.io.File
import java.nio.file.Files
import java.util.UUID

private var checks = 0
private fun verify(ok: Boolean) { check(ok); checks++ }
private fun rejects(reason: StorageFailure, action: () -> Unit) {
    try { action(); error("Expected $reason") }
    catch (error: StorageTargetException) { verify(error.failure == reason) }
}
private val one = StoredFile(1, "1".repeat(64))
private val two = StoredFile(2, "2".repeat(64))
private class Crash : Error()
private class Io(private val root: File, var local: DiskManifestIndex, var remote: DiskManifestIndex) : DiskStorageIo {
    var identity = "legacy"
    var generation = 1L
    var access = TargetAccess("tree", true, true, true, true, true, true, Long.MAX_VALUE)
    var privateFree: Long? = Long.MAX_VALUE
    var onBudget: () -> Unit = {}
    var quiescent = true
    var calls = 0
    var crashAt = Int.MAX_VALUE
    var rename = false
    var revokeOnCopy = false
    val workingCandidates = mutableMapOf<String, StoredFile>()
    val targetCandidates = mutableMapOf<String, StoredFile>()
    override fun <T> exclusive(action: () -> T) = action()
    override fun runtimeQuiescent() = quiescent
    override fun workingIdentity() = identity
    override fun workingGeneration() = generation
    override fun access() = access
    override fun privateFreeBytes(): Long? { onBudget(); return privateFree }
    override fun currentWorkingIndex() = local
    override fun currentTargetIndex() = remote
    override fun createCandidates(transaction: DiskStorageTransaction) { }
    override fun copyAndReadBack(transaction: DiskStorageTransaction, selected: SelectedIndexedFile): CandidatePairReceipt {
        if (++calls == crashAt) throw Crash()
        val row = selected.file
        for (map in listOf(workingCandidates, targetCandidates)) {
            if (map[row.path]?.let { it != row.content } == true) reject(StorageFailure.CONFLICT, "Existing unequal candidate")
            map[row.path] = row.content
        }
        if (revokeOnCopy) access = access.copy(persistentWrite = false)
        return CandidatePairReceipt(CandidateReceipt(row.path, row.content), CandidateReceipt(if (rename) row.path + "(1)" else row.path, row.content))
    }
    private fun index(map: Map<String, StoredFile>) = DiskManifestIndex.build(root, map.entries.map { IndexedFile(it.key, it.value) }.iterator())
    override fun workingCandidateIndex(transaction: DiskStorageTransaction) = index(workingCandidates)
    override fun targetCandidateIndex(transaction: DiskStorageTransaction) = index(targetCandidates)
}

private class FailingPrepareJournal(
    private val delegate: DiskStorageJournal,
    private val persistBeforeFailure: Boolean,
    private val readFails: Boolean,
) : DiskStorageJournal {
    val failure = java.io.IOException("Injected checkpoint failure")
    var attempted: DiskStorageTransaction? = null
    override fun save(transaction: DiskStorageTransaction) {
        attempted = transaction
        if (persistBeforeFailure) delegate.save(transaction)
        throw failure
    }
    override fun load(id: String): DiskStorageTransaction? {
        if (readFails) throw java.io.IOException("Cannot establish checkpoint outcome")
        return delegate.load(id)
    }
}

fun main() {
    val root = Files.createTempDirectory("stsync-disk-index-check-").toFile()
    try {
        fun build(vararg entries: Pair<String, StoredFile>) = DiskManifestIndex.build(root, entries.map { IndexedFile(it.first, it.second) }.iterator(), bufferBytes = 1024, fanIn = 2)
        val empty = build()
        val before = build("a" to one)
        val changed = build("a" to two)
        verify(empty.ref.count == 0L && empty.ref.contentBytes == 0L)
        before.cursor().use { verify(it.next() == IndexedFile("a", one)); verify(it.next() == null) }
        for (items in listOf(
            arrayOf("same" to one, "same" to one), arrayOf("a" to one, "a/b" to one),
            arrayOf("A/x" to one, "a/y" to one), arrayOf("é" to one, "e\u0301" to two),
        )) rejects(StorageFailure.CONFLICT) { build(*items) }
        for (path in listOf("../x", "a//b", "/x", "a\\b", "bad\uD800")) rejects(StorageFailure.INVALID_PATH) { build(path to one) }
        val merge = ThreeWayManifestMerge(before, changed, before)
        merge.use { verify(it.next() == SelectedIndexedFile(IndexedFile("a", two), CopySource.WORKING)); verify(!it.hasNext()) }
        ThreeWayManifestMerge(before, before, changed).use { verify(it.next().source == CopySource.TARGET); verify(!it.hasNext()) }
        ThreeWayManifestMerge(before, empty, before).use { verify(!it.hasNext()) }
        rejects(StorageFailure.CONFLICT) { ThreeWayManifestMerge(before, empty, changed).use { it.hasNext() } }
        val truncated = File(root, "truncated.bin").apply { writeBytes(byteArrayOf(0, 0, 0)) }
        try { RowReader(truncated).use { it.next() }; error("Truncated framing accepted") } catch (_: java.io.EOFException) { checks++ }
        val damaged = build("damage" to one)
        File(root, "${damaged.ref.id}/entries.bin").appendBytes(byteArrayOf(0))
        rejects(StorageFailure.INTEGRITY_FAILURE) { damaged.cursor() }

        // Exceeds the prototype's 100000-item ceiling, with reverse input and tiny sort pages.
        // Executed with a fixed 64 MiB JVM heap by the runner script.
        val size = 125_123
        val large = DiskManifestIndex.build(root, object : Iterator<IndexedFile> {
            var remaining = size
            override fun hasNext() = remaining > 0
            override fun next() = IndexedFile("chats/${(--remaining).toString().padStart(8, '0')}.jsonl", one)
        }, bufferBytes = 64 * 1024, fanIn = 8)
        verify(large.ref.count == size.toLong() && large.ref.contentBytes == size.toLong())
        var seen = 0L
        large.cursor().use { while (it.next() != null) seen++ }
        verify(seen == size.toLong())
        ThreeWayManifestMerge(empty, large, empty).use { var merged = 0L; while (it.hasNext()) { it.next(); merged++ }; verify(merged == seen) }

        fun journal() = FileDiskStorageJournal(File(root, "journal-${UUID.randomUUID()}"))
        fun indexIds() = root.listFiles()!!.filter { File(it, "entries.bin").isFile }.map { it.name }.toSet()
        run {
            val io = Io(root, before, empty); val journal = journal()
            val runner = DiskStorageTransactionRunner(root, journal, io)
            val tx = runner.prepare(empty, initialMigration = true)
            verify(journal.load(tx.id) == tx)
            verify(runner.stageOrRecover(tx.id).phase == StoragePhase.READY_FOR_INTEGRATION)
            verify(io.local.ref == before.ref && io.remote.ref == empty.ref && !StorageTargetFeature.enabled)
            verify(runner.stageOrRecover(tx.id).phase == StoragePhase.READY_FOR_INTEGRATION)
        }
        run {
            val io = Io(root, before, empty); val journal = journal(); val runner = DiskStorageTransactionRunner(root, journal, io)
            val tx = runner.prepare(empty); io.rename = true
            rejects(StorageFailure.CONFLICT) { runner.stageOrRecover(tx.id) }
            verify(journal.load(tx.id)?.phase == StoragePhase.BLOCKED)
        }
        run {
            val many = DiskManifestIndex.build(root, (0..259).asSequence().map { IndexedFile("a${it.toString().padStart(4, '0')}", one) }.iterator())
            val io = Io(root, many, empty); val journal = journal(); val runner = DiskStorageTransactionRunner(root, journal, io)
            val tx = runner.prepare(empty); io.crashAt = 131
            try { runner.stageOrRecover(tx.id); error("Expected crash") } catch (_: Crash) { checks++ }
            verify(journal.load(tx.id)?.lastCopiedPath == "a0127")
            verify(io.targetCandidates.size == 130)
            io.crashAt = Int.MAX_VALUE
            verify(DiskStorageTransactionRunner(root, journal, io).stageOrRecover(tx.id).phase == StoragePhase.READY_FOR_INTEGRATION)
            verify(io.targetCandidates.size == 260)
        }
        // Provider loss may invalidate files before the durable cursor on either candidate side.
        run {
            val many = DiskManifestIndex.build(root, (0..259).asSequence().map { IndexedFile("lost${it.toString().padStart(4, '0')}", one) }.iterator())
            val io = Io(root, many, empty); val journal = journal(); val runner = DiskStorageTransactionRunner(root, journal, io)
            val tx = runner.prepare(empty); io.crashAt = 131
            try { runner.stageOrRecover(tx.id); error("Expected crash") } catch (_: Crash) { checks++ }
            verify(journal.load(tx.id)?.lastCopiedPath == "lost0127")
            io.workingCandidates.remove("lost0000"); io.targetCandidates.remove("lost0001")
            io.crashAt = Int.MAX_VALUE
            verify(runner.stageOrRecover(tx.id).phase == StoragePhase.READY_FOR_INTEGRATION)
            verify(io.workingCandidates.size == 260 && io.targetCandidates.size == 260)
            verify(io.workingCandidates["lost0000"] == one && io.targetCandidates["lost0001"] == one)
            // Even a READY checkpoint must not make a subsequently missing candidate unrecoverable.
            io.workingCandidates.remove("lost0002"); io.targetCandidates.remove("lost0259")
            verify(runner.stageOrRecover(tx.id).phase == StoragePhase.READY_FOR_INTEGRATION)
            verify(io.workingCandidates.size == 260 && io.targetCandidates.size == 260)
            // Rechecking acknowledged candidates must never overwrite conflicting content.
            io.targetCandidates["lost0000"] = two
            rejects(StorageFailure.CONFLICT) { runner.stageOrRecover(tx.id) }
            verify(io.targetCandidates["lost0000"] == two)
            verify(journal.load(tx.id)?.phase == StoragePhase.BLOCKED)
            verify(io.local.ref == many.ref && io.remote.ref == empty.ref)
        }
        for (change in listOf<(Io) -> Unit>(
            { it.identity = "other" }, { it.generation++ }, { it.local = changed }, { it.remote = changed }, { it.access = it.access.copy(identity = "other-tree") },
        )) {
            val io = Io(root, before, empty); val journal = journal(); val runner = DiskStorageTransactionRunner(root, journal, io)
            val tx = runner.prepare(empty); change(io)
            rejects(StorageFailure.SOURCE_CHANGED) { runner.stageOrRecover(tx.id) }
            verify(io.calls == 0)
        }
        run {
            val io = Io(root, before, empty); val journal = journal(); val runner = DiskStorageTransactionRunner(root, journal, io)
            val tx = runner.prepare(empty); io.revokeOnCopy = true
            rejects(StorageFailure.READ_ONLY) { runner.stageOrRecover(tx.id) }
            verify(journal.load(tx.id)?.phase == StoragePhase.BLOCKED)
        }
        for ((reason, mutate) in listOf<Pair<StorageFailure, (Io) -> Unit>>(
            StorageFailure.UNKNOWN_CAPACITY to { it.access = it.access.copy(freeBytes = null) },
            StorageFailure.INSUFFICIENT_SPACE to { it.privateFree = 0 },
            StorageFailure.PERMISSION_LOST to { it.access = it.access.copy(persistentRead = false) },
            StorageFailure.RESTRICTED_DIRECTORY to { it.access = it.access.copy(directoryAllowed = false) },
        )) {
            val io = Io(root, before, empty); mutate(io)
            val indexesBefore = indexIds()
            rejects(reason) { DiskStorageTransactionRunner(root, journal(), io).prepare(empty) }
            verify(indexIds() == indexesBefore)
        }
        run {
            val io = Io(root, before, empty); io.privateFree = 0
            val runner = DiskStorageTransactionRunner(root, journal(), io)
            val indexesBefore = indexIds()
            repeat(3) { rejects(StorageFailure.INSUFFICIENT_SPACE) { runner.prepare(empty) } }
            verify(indexIds() == indexesBefore)
            DiskManifestIndex.open(root, before.ref); DiskManifestIndex.open(root, empty.ref)
            checks++
        }
        run {
            val io = Io(root, before, empty); io.onBudget = { io.generation++ }
            val indexesBefore = indexIds()
            rejects(StorageFailure.SOURCE_CHANGED) { DiskStorageTransactionRunner(root, journal(), io).prepare(empty) }
            verify(indexIds() == indexesBefore)
        }
        run {
            val io = Io(root, before, empty)
            val cancelled = java.util.concurrent.CancellationException("Cancelled after expected index build")
            io.onBudget = { throw cancelled }
            val indexesBefore = indexIds()
            try { DiskStorageTransactionRunner(root, journal(), io).prepare(empty); error("Expected cancellation") }
            catch (error: java.util.concurrent.CancellationException) { verify(error === cancelled) }
            verify(indexIds() == indexesBefore)
        }
        for (persist in listOf(false, true)) for (readFails in listOf(false, true)) {
            val io = Io(root, before, empty); val durable = journal()
            val failing = FailingPrepareJournal(durable, persist, readFails)
            val indexesBefore = indexIds()
            try { DiskStorageTransactionRunner(root, failing, io).prepare(empty); error("Expected checkpoint failure") }
            catch (error: java.io.IOException) {
                verify(error === failing.failure)
                verify(error.suppressed.size == if (readFails) 1 else 0)
            }
            val attempted = requireNotNull(failing.attempted)
            val retained = persist || readFails
            verify(indexIds() == if (retained) indexesBefore + attempted.expected.id else indexesBefore)
            verify((durable.load(attempted.id) != null) == persist)
            if (retained) { DiskManifestIndex.open(root, attempted.expected); checks++ }
            if (persist) verify(DiskStorageTransactionRunner(root, durable, io).stageOrRecover(attempted.id).phase == StoragePhase.READY_FOR_INTEGRATION)
        }
        run {
            val dir = File(root, "dangling-journal").apply { mkdir() }
            val id = UUID.randomUUID().toString()
            Files.createSymbolicLink(File(dir, "$id.txn").toPath(), File(dir, "missing-record").toPath())
            // A broken or inaccessible record must not be reported as authoritative absence.
            rejects(StorageFailure.JOURNAL_MISMATCH) { FileDiskStorageJournal(dir).load(id) }
        }
        run {
            val io = Io(root, before, empty)
            val indexesBefore = indexIds()
            val original = java.io.IOException("Injected prepare failure")
            var extra: File? = null
            io.onBudget = {
                val created = (indexIds() - indexesBefore).single()
                extra = File(root, "$created/foreign-content").apply { writeText("retain") }
                throw original
            }
            try { DiskStorageTransactionRunner(root, journal(), io).prepare(empty); error("Expected prepare failure") }
            catch (error: java.io.IOException) {
                verify(error === original)
                verify(error.suppressed.single() is java.nio.file.DirectoryNotEmptyException)
            }
            verify(extra?.readText() == "retain")
            verify(indexIds() == indexesBefore)
            DiskManifestIndex.open(root, before.ref); DiskManifestIndex.open(root, empty.ref)
            checks++
        }
        run {
            val io = Io(root, before, empty); val journal = journal(); val runner = DiskStorageTransactionRunner(root, journal, io)
            val tx = runner.prepare(empty); io.targetCandidates["unexpected"] = one
            rejects(StorageFailure.INTEGRITY_FAILURE) { runner.stageOrRecover(tx.id) }
        }
        run {
            val io = Io(root, before, empty); val journal = journal(); val runner = DiskStorageTransactionRunner(root, journal, io)
            val tx = runner.prepare(empty); journal.save(tx.copy(lastCopiedPath = "not-present"))
            rejects(StorageFailure.JOURNAL_MISMATCH) { runner.stageOrRecover(tx.id) }
            verify(io.calls == 0)
        }
        run {
            val io = Io(root, before, empty); val journal = journal(); val runner = DiskStorageTransactionRunner(root, journal, io)
            val tx = runner.prepare(empty); journal.save(tx.copy(expected = changed.ref))
            rejects(StorageFailure.JOURNAL_MISMATCH) { runner.stageOrRecover(tx.id) }
        }
        run {
            val io = Io(root, before, empty); val dir = File(root, "corrupt-journal"); val journal = FileDiskStorageJournal(dir)
            val tx = DiskStorageTransactionRunner(root, journal, io).prepare(empty)
            val file = File(dir, "${tx.id}.txn")
            verify(file.length() < 4096)
            file.appendBytes(byteArrayOf(0))
            rejects(StorageFailure.JOURNAL_MISMATCH) { journal.load(tx.id) }
        }
        println("Disk storage target: $checks checks passed; $size entries indexed and merged with -Xmx64m; SAF/runtime activation unimplemented and disabled")
    } finally { root.deleteRecursively() }
}
