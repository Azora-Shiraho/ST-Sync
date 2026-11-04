package stsync.android.storage

import java.io.File
import java.io.RandomAccessFile
import java.nio.channels.FileChannel
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.nio.file.StandardOpenOption

/** Small durable checkpoint records; index contents are never embedded in the journal. */
class FileDiskStorageJournal(private val directory: File) : DiskStorageJournal {
    private fun path(id: String): File {
        require(id.matches(Regex("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}")))
        return File(directory, "$id.txn")
    }
    private fun <T> locked(block: () -> T): T = synchronized(monitor) {
        require(directory.isDirectory || directory.mkdirs())
        require(!Files.isSymbolicLink(directory.toPath()))
        val lock = File(directory, "journal.lock")
        require(!Files.isSymbolicLink(lock.toPath()))
        RandomAccessFile(lock, "rw").use { file -> file.channel.lock().use { block() } }
    }
    override fun save(transaction: DiskStorageTransaction) = locked {
        val file = path(transaction.id)
        require(!Files.isSymbolicLink(file.toPath()))
        val rows = linkedMapOf("schema" to "1", "id" to transaction.id,
            "workingIdentity" to transaction.workingIdentity, "workingGeneration" to transaction.workingGeneration.toString(),
            "targetIdentity" to transaction.targetIdentity, "phase" to transaction.phase.name,
            "cursor" to transaction.lastCopiedPath.orEmpty(), "failure" to transaction.failure?.name.orEmpty())
        fun add(prefix: String, ref: ManifestIndexRef) {
            rows["$prefix.id"] = ref.id; rows["$prefix.digest"] = ref.digest; rows["$prefix.count"] = ref.count.toString()
            rows["$prefix.contentBytes"] = ref.contentBytes.toString(); rows["$prefix.indexBytes"] = ref.indexBytes.toString()
        }
        add("baseline", transaction.baseline); add("working", transaction.workingBefore)
        add("target", transaction.targetBefore); add("expected", transaction.expected)
        require(rows.values.all { it.length <= 4096 })
        val temporary = File(directory, "${transaction.id}.tmp")
        require(!Files.isSymbolicLink(temporary.toPath()))
        RowWriter(temporary).use { writer -> rows.forEach { (key, value) -> writer.write(DiskRow(key, value)) } }
        check(temporary.length() <= MAX_BYTES)
        Files.move(temporary.toPath(), file.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
        // A failure here is an uncertain durable checkpoint, never a completed migration.
        FileChannel.open(directory.toPath(), StandardOpenOption.READ).use { it.force(true) }
    }
    override fun load(id: String): DiskStorageTransaction? = locked {
        val file = path(id)
        // File.exists() also returns false when existence cannot be established. Only a confirmed
        // absence may authorize cleanup after a failed save; inaccessible or broken records must fail.
        if (Files.notExists(file.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS)) return@locked null
        try {
            require(!Files.isSymbolicLink(file.toPath()) && file.length() <= MAX_BYTES)
            val fields = mutableMapOf<String, String>()
            RowReader(file).use { reader ->
                while (true) {
                    val row = reader.next() ?: break
                    require(fields.size < 28 && fields.put(row.key, row.value) == null)
                }
            }
            require(fields.size == 28 && fields["schema"] == "1" && fields["id"] == id)
            fun field(name: String) = requireNotNull(fields[name])
            fun ref(prefix: String): ManifestIndexRef {
                val result = ManifestIndexRef(field("$prefix.id"), field("$prefix.digest"), field("$prefix.count").toLong(),
                    field("$prefix.contentBytes").toLong(), field("$prefix.indexBytes").toLong())
                require(result.id.matches(Regex("[0-9a-f-]{36}")) && result.digest.matches(Regex("[0-9a-f]{64}")))
                require(result.count >= 0 && result.contentBytes >= 0 && result.indexBytes >= 0)
                return result
            }
            val identity = field("workingIdentity"); val target = field("targetIdentity"); val generation = field("workingGeneration").toLong()
            require(identity.isNotBlank() && target.isNotBlank() && generation >= 0)
            DiskStorageTransaction(id, identity, generation, target, ref("baseline"), ref("working"), ref("target"), ref("expected"),
                StoragePhase.valueOf(field("phase")), field("cursor").takeIf { it.isNotEmpty() },
                field("failure").takeIf { it.isNotEmpty() }?.let(StorageFailure::valueOf))
        } catch (error: Exception) {
            throw StorageTargetException(StorageFailure.JOURNAL_MISMATCH, "Disk transaction checkpoint is invalid").also { it.initCause(error) }
        }
    }
    companion object { private val monitor = Any(); private const val MAX_BYTES = 32 * 1024 }
}
