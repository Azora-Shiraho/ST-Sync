package stsync.android

import android.content.Context
import org.json.JSONObject
import stsync.bridge.StsyncBridge
import java.io.File
import java.io.FileOutputStream
import java.security.MessageDigest
import java.security.SecureRandom
import java.time.Instant
import java.time.format.DateTimeFormatter
import java.util.Locale

// Isolated staging area for content received from a computer.
//
// Every received file lives in the application private directory, keyed by a
// digest of the bound identity tuple, so a remote relative path can never pick a
// local destination. Records are written atomically and content is never
// deployed: verification only marks the staged copy as received.
class NativeInbox(private val context: Context) {
    data class Entry(val path: String, val sizeBytes: Long, val digest: String, val mtimeNs: Long)

    data class Record(
        val taskId: String,
        val peerId: String,
        val mappingId: String,
        val rootId: String,
        val path: String,
        val sizeBytes: Long,
        val digest: String,
        val transferredBytes: Long,
        val received: Boolean,
        val state: String,
        val updatedUtc: String,
    )

    // A single in-progress receive. Chunks are appended and hashed; finish()
    // verifies the whole content before the completed record is stored.
    inner class Writer internal constructor(
        private val directory: File,
        internal var record: Record,
    ) {
        private val content = File(directory, "content.bin")
        private val output = FileOutputStream(content, false)
        private val digest = MessageDigest.getInstance("SHA-256")
        private var finished = false
        var written: Long = 0L
            private set

        fun append(bytes: ByteArray, offset: Int = 0, length: Int = bytes.size) {
            check(!finished) { "the staging writer is closed" }
            output.write(bytes, offset, length)
            digest.update(bytes, offset, length)
            written += length
        }

        fun finish(expectedDigest: String): Record {
            check(!finished) { "the staging writer is closed" }
            finished = true
            output.flush()
            output.fd.sync()
            output.close()
            val computed = "sha256:" + digest.digest().joinToString("") { "%02x".format(it) }
            val verified = written == record.sizeBytes && expectedDigest == computed
            val updated = record.copy(
                transferredBytes = written,
                received = verified,
                state = if (verified) "verified" else "failed",
                updatedUtc = nowUtc(),
            )
            writeRecord(directory, updated)
            record = updated
            return updated
        }

        // Stops the transfer without claiming the content is complete. The
        // partial bytes stay for diagnostics; a retry restarts from zero.
        fun abort(state: String): Record {
            if (finished) return record
            finished = true
            runCatching { output.flush(); output.fd.sync(); output.close() }
            val updated = record.copy(
                transferredBytes = written,
                received = false,
                state = state,
                updatedUtc = nowUtc(),
            )
            writeRecord(directory, updated)
            record = updated
            return updated
        }
    }

    private val root = File(context.filesDir, "receive")
    private val random = SecureRandom()

    fun inboxRoot(): String = root.absolutePath

    @Synchronized
    fun records(): List<Record> {
        val result = mutableListOf<Record>()
        val directories = root.listFiles() ?: return result
        for (directory in directories) {
            if (!directory.isDirectory) continue
            val record = readRecord(directory) ?: continue
            result += record
        }
        return result.sortedByDescending { it.updatedUtc }
    }

    @Synchronized
    fun summary(): Pair<Int, Long> {
        var count = 0
        var bytes = 0L
        for (record in records()) {
            if (record.received) { count += 1; bytes += record.sizeBytes }
        }
        return count to bytes
    }

    @Synchronized
    fun record(taskId: String): Record? = records().firstOrNull { it.taskId == taskId }

    @Synchronized
    fun verifiedContent(taskId: String): Pair<Record, File> {
        val record = requireNotNull(record(taskId)) { "receive task unavailable" }
        require(record.received)
        val content = File(directoryFor(record.peerId, record.mappingId, record.rootId, record.path), "content.bin")
        require(content.isFile && content.length() == record.sizeBytes && sha256File(content) == record.digest)
        return record to content
    }

    @Synchronized
    fun begin(peerId: String, mappingId: String, rootId: String, entry: Entry, streamId: Int): Writer {
        require(entry.path.isNotEmpty() && entry.path.length <= 4096 && StsyncBridge.nativePathAllowed(entry.path)) {
            "remote path rejected"
        }
        require(isSha256Digest(entry.digest)) { "remote digest rejected" }
        require(entry.sizeBytes in 0..MAX_FILE_BYTES) { "remote file size rejected" }
        val directory = directoryFor(peerId, mappingId, rootId, entry.path)
        require(directory.isDirectory || directory.mkdirs()) { "staging directory unavailable" }
        val existing = readRecord(directory)?.takeIf {
            it.peerId == peerId && it.mappingId == mappingId && it.rootId == rootId && it.path == entry.path
        }
        val taskId = existing?.taskId?.takeIf { it.isNotEmpty() && it.length <= 128 } ?: newTaskId()
        val pending = Record(
            taskId = taskId,
            peerId = peerId,
            mappingId = mappingId,
            rootId = rootId,
            path = entry.path,
            sizeBytes = entry.sizeBytes,
            digest = entry.digest,
            transferredBytes = 0L,
            received = false,
            state = "pending",
            updatedUtc = nowUtc(),
        )
        writeRecord(directory, pending)
        return Writer(directory, pending)
    }

    // Reconciles the current remote manifest with the local staging area.
    //
    // A completed record is only reused after its content hash is recomputed.
    // A missing record is repaired from content that already hashes correctly.
    // Content that no longer matches the manifest is reset for a fresh receive.
    @Synchronized
    fun reconcile(peerId: String, mappingId: String, rootId: String, entries: List<Entry>): Map<String, Record> {
        val result = mutableMapOf<String, Record>()
        for (entry in entries) {
            val directory = directoryFor(peerId, mappingId, rootId, entry.path)
            var record = readRecord(directory)?.takeIf {
                it.peerId == peerId && it.mappingId == mappingId && it.rootId == rootId && it.path == entry.path
            }
            val content = File(directory, "content.bin")
            if (record != null && record.received) {
                val matches = content.isFile && content.length() == entry.sizeBytes &&
                    sha256File(content) == entry.digest
                if (!matches) {
                    runCatching { content.delete() }
                    record = record.copy(transferredBytes = 0L, received = false, state = "pending", updatedUtc = nowUtc())
                    writeRecord(directory, record)
                }
            } else if (record == null && content.isFile && content.length() == entry.sizeBytes &&
                sha256File(content) == entry.digest) {
                record = Record(
                    taskId = newTaskId(),
                    peerId = peerId,
                    mappingId = mappingId,
                    rootId = rootId,
                    path = entry.path,
                    sizeBytes = content.length(),
                    digest = entry.digest,
                    transferredBytes = content.length(),
                    received = true,
                    state = "verified",
                    updatedUtc = nowUtc(),
                )
                writeRecord(directory, record)
            }
            if (record != null) result[entry.path] = record
        }
        return result
    }

    @Synchronized
    fun discardTask(taskId: String) {
        val directory = records().firstOrNull { it.taskId == taskId }?.let { record ->
            directoryFor(record.peerId, record.mappingId, record.rootId, record.path)
        } ?: return
        runCatching { directory.deleteRecursively() }
    }

    private fun directoryFor(peerId: String, mappingId: String, rootId: String, path: String): File {
        val key = sha256Hex("$peerId\u0000$mappingId\u0000$rootId\u0000$path".toByteArray(Charsets.UTF_8)).take(40)
        return File(root, key)
    }

    private fun readRecord(directory: File): Record? {
        val file = File(directory, "task.json")
        if (!file.isFile) return null
        return runCatching {
            val value = JSONObject(file.readText(Charsets.UTF_8))
            Record(
                taskId = value.getString("task_id"),
                peerId = value.getString("peer_id"),
                mappingId = value.getString("mapping_id"),
                rootId = value.getString("root_id"),
                path = value.getString("path"),
                sizeBytes = longValue(value, "size_bytes"),
                digest = value.getString("digest"),
                transferredBytes = longValue(value, "transferred_bytes"),
                received = value.getBoolean("received"),
                state = value.optString("state", "pending"),
                updatedUtc = value.optString("updated_utc", ""),
            )
        }.getOrNull()
    }

    private fun writeRecord(directory: File, record: Record) {
        if (!directory.isDirectory) require(directory.mkdirs()) { "staging directory unavailable" }
        val target = File(directory, "task.json")
        val temporary = File(directory, "task.json.tmp")
        val bytes = recordJson(record).toByteArray(Charsets.UTF_8)
        FileOutputStream(temporary).use { output ->
            output.write(bytes)
            output.flush()
            output.fd.sync()
        }
        val source = temporary.toPath()
        val destination = target.toPath()
        runCatching {
            java.nio.file.Files.move(source, destination, java.nio.file.StandardCopyOption.REPLACE_EXISTING,
                java.nio.file.StandardCopyOption.ATOMIC_MOVE)
        }.onFailure {
            java.nio.file.Files.move(source, destination, java.nio.file.StandardCopyOption.REPLACE_EXISTING)
        }
    }

    private fun recordJson(record: Record): String = JSONObject()
        .put("task_id", record.taskId)
        .put("peer_id", record.peerId)
        .put("mapping_id", record.mappingId)
        .put("root_id", record.rootId)
        .put("path", record.path)
        .put("size_bytes", record.sizeBytes.toString())
        .put("digest", record.digest)
        .put("transferred_bytes", record.transferredBytes.toString())
        .put("received", record.received)
        .put("state", record.state)
        .put("updated_utc", record.updatedUtc)
        .put("generation", "0")
        .toString()

    private fun newTaskId(): String {
        val bytes = ByteArray(16)
        random.nextBytes(bytes)
        return bytes.joinToString("") { "%02x".format(it) }
    }

    companion object {
        const val MAX_FILE_BYTES = 8L * 1024 * 1024 * 1024
        private val DIGEST = Regex("^sha256:[0-9a-f]{64}$")

        fun isSha256Digest(value: String): Boolean = DIGEST.matches(value)

        fun nowUtc(): String = DateTimeFormatter.ISO_INSTANT.format(Instant.now()).let {
            // Stable second precision keeps the record readable in evidence.
            if (it.length > 19) it.substring(0, 19) + "Z" else it
        }

        internal fun longValue(value: JSONObject, key: String): Long {
            val text = value.optString(key, "")
            return text.toLongOrNull() ?: value.optLong(key, 0L)
        }

        internal fun sha256File(file: File): String {
            val digest = MessageDigest.getInstance("SHA-256")
            file.inputStream().use { input ->
                val buffer = ByteArray(64 * 1024)
                while (true) {
                    val count = input.read(buffer)
                    if (count < 0) break
                    digest.update(buffer, 0, count)
                }
            }
            return "sha256:" + digest.digest().joinToString("") { "%02x".format(it) }
        }

        internal fun sha256Hex(bytes: ByteArray): String =
            MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

        fun formatBytes(bytes: Long): String = when {
            bytes >= 1024L * 1024 * 1024 -> String.format(Locale.ROOT, "%.1f GB", bytes / (1024.0 * 1024 * 1024))
            bytes >= 1024L * 1024 -> String.format(Locale.ROOT, "%.1f MB", bytes / (1024.0 * 1024))
            bytes >= 1024L -> String.format(Locale.ROOT, "%.1f KB", bytes / 1024.0)
            else -> "$bytes B"
        }
    }
}
