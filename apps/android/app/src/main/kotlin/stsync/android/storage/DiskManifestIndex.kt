package stsync.android.storage

import java.io.*
import java.nio.file.Files
import java.nio.channels.FileChannel
import java.nio.file.StandardOpenOption
import java.nio.file.StandardCopyOption
import java.security.MessageDigest
import java.text.Normalizer
import java.util.PriorityQueue
import java.util.UUID

/** Constant-space manifest entry. No list of entries is persisted in transaction state. */
data class IndexedFile(val path: String, val content: StoredFile)
data class ManifestIndexRef(val id: String, val digest: String, val count: Long, val contentBytes: Long, val indexBytes: Long)

internal data class DiskRow(val key: String, val value: String)

/** Framing distinguishes a clean EOF from truncated length/body; every allocation is bounded. */
internal class RowReader(file: File) : Closeable {
    private val input = DataInputStream(BufferedInputStream(file.inputStream()))
    fun next(): DiskRow? {
        val first = input.read()
        if (first < 0) return null
        val length = (first shl 24) or (input.readUnsignedByte() shl 16) or (input.readUnsignedByte() shl 8) or input.readUnsignedByte()
        return DiskRow(readText(length), readText(input.readInt()))
    }
    private fun readText(size: Int): String {
        require(size in 0..MAX_FIELD_BYTES) { "Invalid index record size" }
        val bytes = ByteArray(size)
        input.readFully(bytes)
        val decoder = Charsets.UTF_8.newDecoder()
        return decoder.decode(java.nio.ByteBuffer.wrap(bytes)).toString()
    }
    override fun close() = input.close()
    companion object { const val MAX_FIELD_BYTES = 32 * 1024 }
}

internal class RowWriter(file: File) : Closeable {
    private val stream = FileOutputStream(file)
    private val output = DataOutputStream(BufferedOutputStream(stream))
    fun write(row: DiskRow) {
        for (value in listOf(row.key, row.value)) {
            val bytes = value.toByteArray(Charsets.UTF_8)
            require(bytes.size <= RowReader.MAX_FIELD_BYTES)
            output.writeInt(bytes.size); output.write(bytes)
        }
    }
    override fun close() { output.flush(); stream.fd.sync(); output.close() }
}

/** External merge sort with bounded buffered bytes, bounded record count, and fixed merge fan-in. */
internal class DiskSorter(
    private val directory: File,
    private val prefix: String,
    private val bufferBytes: Int,
    private val fanIn: Int,
    private val reserveBytes: Long,
    private val checkCancelled: () -> Unit,
) {
    private val rows = ArrayList<DiskRow>()
    private var bytes = 0L
    private var runs = 0L
    init { require(bufferBytes >= 1024 && fanIn in 2..64 && reserveBytes >= 0) }
    fun append(row: DiskRow) {
        checkCancelled()
        val estimate = 64L + 2L * (row.key.length + row.value.length)
        if (rows.isNotEmpty() && (bytes + estimate > bufferBytes || rows.size >= 4096)) flush()
        rows += row; bytes += estimate
    }
    private fun run(pass: Int, index: Long) = File(directory, "$prefix-$pass-$index.run")
    private fun budget(required: Long) {
        if (directory.usableSpace < Math.addExact(required, reserveBytes)) reject(StorageFailure.INSUFFICIENT_SPACE, "Insufficient space for disk manifest sorting")
    }
    private fun flush() {
        if (rows.isEmpty()) return
        budget(Math.multiplyExact(bytes, 2L))
        rows.sortWith(compareBy<DiskRow> { it.key }.thenBy { it.value })
        RowWriter(run(0, runs++)).use { writer -> rows.forEach(writer::write) }
        rows.clear(); bytes = 0
    }
    fun finish(): File {
        flush()
        if (runs == 0L) { RowWriter(run(0, 0)).close(); runs = 1 }
        var count = runs
        var pass = 0
        while (count > 1) {
            var start = 0L; var outputCount = 0L
            while (start < count) {
                checkCancelled()
                val end = minOf(count, start + fanIn)
                val inputs = (start until end).map { run(pass, it) }
                budget(inputs.fold(0L) { total, file -> Math.addExact(total, file.length()) })
                merge(inputs, run(pass + 1, outputCount++))
                // Only sorter-created scratch runs are removed after the replacement is synced.
                inputs.forEach { check(it.delete()) }
                start = end
            }
            count = outputCount; pass++
        }
        return run(pass, 0)
    }
    private fun merge(inputs: List<File>, output: File) {
        data class Head(val reader: Int, val row: DiskRow)
        val readers = ArrayList<RowReader>()
        try {
            inputs.forEach { readers += RowReader(it) }
            val queue = PriorityQueue(compareBy<Head> { it.row.key }.thenBy { it.row.value }.thenBy { it.reader })
            readers.forEachIndexed { index, reader -> reader.next()?.let { queue += Head(index, it) } }
            RowWriter(output).use { writer ->
                while (queue.isNotEmpty()) {
                    checkCancelled()
                    val head = queue.remove(); writer.write(head.row)
                    readers[head.reader].next()?.let { queue += Head(head.reader, it) }
                }
            }
        } finally { readers.forEach { it.close() } }
    }
}

/**
 * Immutable disk index. External sources are iterated once. Peak manifest heap is independent of
 * total file count: bounded sort buffers and merge fan-in, followed by one current row per input.
 * Building never truncates at a fixed file count. Duplicates, aliases and corrupt input fail closed.
 */
class DiskManifestIndex private constructor(private val directory: File, val ref: ManifestIndexRef) {
    private val data get() = File(directory, "entries.bin")
    /** Caller must prove this newly built generation was never published or is not journaled. */
    internal fun discardUnreferenced() {
        val parent = requireNotNull(directory.parentFile) { "Manifest index generation has no parent" }
        require(!Files.isSymbolicLink(directory.toPath()) && !Files.isSymbolicLink(data.toPath()))
        // A completed generation contains exactly this file. Never recursively remove other content.
        Files.delete(data.toPath())
        Files.delete(directory.toPath())
        FileChannel.open(parent.toPath(), StandardOpenOption.READ).use { it.force(true) }
    }
    fun verify() {
        require(!Files.isSymbolicLink(directory.toPath()) && !Files.isSymbolicLink(data.toPath()))
        if (data.length() != ref.indexBytes || digest(data) != ref.digest) {
            reject(StorageFailure.INTEGRITY_FAILURE, "Manifest index bytes changed")
        }
    }
    fun cursor(): Cursor { verify(); return Cursor(RowReader(data), ref) }
    class Cursor internal constructor(private val reader: RowReader, private val ref: ManifestIndexRef) : Closeable {
        private var count = 0L
        private var bytes = 0L
        private var previous: String? = null
        fun next(): IndexedFile? {
            val row = reader.next()
            if (row == null) {
                if (count != ref.count || bytes != ref.contentBytes) reject(StorageFailure.INTEGRITY_FAILURE, "Manifest index totals do not match")
                return null
            }
            if (previous?.let { it >= row.key } == true) reject(StorageFailure.INTEGRITY_FAILURE, "Manifest order or uniqueness changed")
            val entry = decode(row)
            previous = row.key; count = Math.addExact(count, 1); bytes = Math.addExact(bytes, entry.content.size)
            return entry
        }
        override fun close() = reader.close()
    }
    companion object {
        private fun decode(row: DiskRow): IndexedFile {
            val fields = row.value.split(':')
            require(fields.size == 2)
            val content = StoredFile(fields[0].toLong(), fields[1])
            validateStorageRelativePath(row.key)
            return IndexedFile(row.key, content)
        }
        internal fun digest(file: File): String {
            val hash = MessageDigest.getInstance("SHA-256")
            file.inputStream().buffered().use { input ->
                val bytes = ByteArray(64 * 1024)
                while (true) { val size = input.read(bytes); if (size < 0) break; hash.update(bytes, 0, size) }
            }
            return hash.digest().joinToString("") { "%02x".format(it) }
        }
        fun open(root: File, ref: ManifestIndexRef): DiskManifestIndex {
            require(ref.id.matches(Regex("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}")))
            require(ref.count >= 0 && ref.contentBytes >= 0 && ref.indexBytes >= 0)
            val directory = File(root, ref.id)
            require(directory.canonicalFile.parentFile == root.canonicalFile)
            return DiskManifestIndex(directory, ref).also { it.verify() }
        }
        fun build(
            root: File, entries: Iterator<IndexedFile>, bufferBytes: Int = 1024 * 1024,
            fanIn: Int = 16, reserveBytes: Long = 32L * 1024 * 1024,
            checkCancelled: () -> Unit = {},
        ): DiskManifestIndex {
            require(root.isDirectory || root.mkdirs())
            require(!Files.isSymbolicLink(root.toPath()))
            val id = UUID.randomUUID().toString()
            val directory = File(root, id)
            check(directory.mkdir())
            var completed = false
            try {
            val primary = DiskSorter(directory, "files", bufferBytes, fanIn, reserveBytes, checkCancelled)
            val aliases = DiskSorter(directory, "aliases", bufferBytes, fanIn, reserveBytes, checkCancelled)
            while (entries.hasNext()) {
                checkCancelled()
                val entry = entries.next()
                validateStorageRelativePath(entry.path)
                primary.append(DiskRow(entry.path, "${entry.content.size}:${entry.content.sha256}"))
                var path = entry.path; var kind = "F"
                while (path.isNotEmpty()) {
                    val key = Normalizer.normalize(path, Normalizer.Form.NFC).lowercase(java.util.Locale.ROOT)
                    aliases.append(DiskRow(key, "$kind:$path"))
                    kind = "D"; path = path.substringBeforeLast('/', "")
                }
            }
            val sorted = primary.finish()
            val names = aliases.finish()
            RowReader(names).use { reader ->
                var previous: DiskRow? = null
                while (true) {
                    checkCancelled()
                    val row = reader.next() ?: break
                    if (previous?.key == row.key && previous != row) {
                        reject(StorageFailure.CONFLICT, "Target provider name or file/directory collision")
                    }
                    previous = row
                }
            }
            var count = 0L; var total = 0L
            RowReader(sorted).use { reader ->
                var previous: String? = null
                while (true) {
                    checkCancelled()
                    val row = reader.next() ?: break
                    if (row.key == previous) reject(StorageFailure.CONFLICT, "Duplicate manifest path")
                    val entry = decode(row)
                    count = Math.addExact(count, 1); total = Math.addExact(total, entry.content.size); previous = row.key
                }
            }
            val data = File(directory, "entries.bin")
            Files.move(sorted.toPath(), data.toPath(), StandardCopyOption.ATOMIC_MOVE)
            val ref = ManifestIndexRef(id, digest(data), count, total, data.length())
            // A failed build has no returned reference and is never eligible for activation.
            check(names.delete())
            FileChannel.open(directory.toPath(), StandardOpenOption.READ).use { it.force(true) }
            FileChannel.open(root.toPath(), StandardOpenOption.READ).use { it.force(true) }
            completed = true
            return DiskManifestIndex(directory, ref)
            } finally {
                // Only this uncommitted, exclusively-created index generation is eligible for cleanup.
                if (!completed) directory.deleteRecursively()
            }
        }
    }
}
