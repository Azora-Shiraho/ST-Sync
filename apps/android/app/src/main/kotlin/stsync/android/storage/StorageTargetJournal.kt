package stsync.android.storage

import android.content.Context
import android.util.AtomicFile
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.ByteArrayOutputStream
import java.io.FileOutputStream
import java.io.RandomAccessFile

/** Dedicated versioned state; existing RuntimeStore and setup task schemas are untouched. */
class StorageTargetJournal(context: Context) : StorageTransactionJournal {
    private val root = File(context.filesDir, "storage-target-transactions")

    private fun <T> locked(action: () -> T): T = synchronized(monitor) {
        check(root.isDirectory || root.mkdirs())
        RandomAccessFile(File(root, "journal.lock"), "rw").use { file ->
            file.channel.lock().use { action() }
        }
    }

    private fun file(id: String): AtomicFile {
        require(id.matches(Regex("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}")))
        return AtomicFile(File(root, "$id.json"))
    }

    override fun load(id: String): StorageTransaction? = locked {
        val atomic = file(id)
        if (!atomic.baseFile.exists() && !File(atomic.baseFile.path + ".bak").exists()) return@locked null
        try {
            val json = atomic.openRead().use { input ->
                val buffer = ByteArray(64 * 1024)
                val bytes = ByteArrayOutputStream()
                while (true) {
                    val count = input.read(buffer)
                    if (count < 0) break
                    require(bytes.size().toLong() + count <= MAX_JOURNAL_BYTES)
                    bytes.write(buffer, 0, count)
                }
                JSONObject(bytes.toByteArray().toString(Charsets.UTF_8))
            }
            require(json.getInt("schema") == 2 && json.getString("id") == id)
            StorageTransaction(id, json.getString("targetIdentity"), json.getString("legacyInstanceReference"),
                json.getString("workingIdentity"), json.getLong("workingGeneration"),
                decode(json.getJSONArray("baseline")), decode(json.getJSONArray("workingBefore")),
                decode(json.getJSONArray("targetBefore")), decode(json.getJSONArray("expected")),
                StoragePhase.valueOf(json.getString("phase")),
                json.optString("failure").takeIf { it.isNotBlank() }?.let(StorageFailure::valueOf))
        } catch (error: Exception) {
            throw StorageTargetException(StorageFailure.JOURNAL_MISMATCH, "Migration journal is invalid; original storage is unchanged").also { it.initCause(error) }
        }
    }

    override fun save(transaction: StorageTransaction) = locked {
        val atomic = file(transaction.id)
        val encoded = JSONObject().put("schema", 2).put("id", transaction.id)
            .put("targetIdentity", transaction.targetIdentity).put("legacyInstanceReference", transaction.legacyInstanceReference)
            .put("workingIdentity", transaction.workingIdentity).put("workingGeneration", transaction.workingGeneration)
            .put("baseline", encode(transaction.baseline)).put("workingBefore", encode(transaction.workingBefore))
            .put("targetBefore", encode(transaction.targetBefore)).put("expected", encode(transaction.expected))
            .put("phase", transaction.phase.name).put("failure", transaction.failure?.name.orEmpty())
            .toString().toByteArray(Charsets.UTF_8)
        require(encoded.size <= MAX_JOURNAL_BYTES)
        var output: FileOutputStream? = null
        try {
            output = atomic.startWrite()
            output.write(encoded)
            atomic.finishWrite(output)
        } catch (error: Exception) {
            output?.let(atomic::failWrite)
            throw error
        }
    }

    private fun encode(snapshot: StorageSnapshot): JSONArray = JSONArray().apply {
        snapshot.files.toSortedMap().forEach { (path, content) ->
            put(JSONObject().put("path", path).put("size", content.size).put("sha256", content.sha256))
        }
    }

    private fun decode(rows: JSONArray): StorageSnapshot {
        require(rows.length() <= 100_000)
        val result = linkedMapOf<String, StoredFile>()
        repeat(rows.length()) { index ->
            val row = rows.getJSONObject(index)
            val previous = result.put(row.getString("path"), StoredFile(row.getLong("size"), row.getString("sha256")))
            require(previous == null)
        }
        return StorageSnapshot(result)
    }

    companion object {
        private val monitor = Any()
        private const val MAX_JOURNAL_BYTES = 64 * 1024 * 1024
    }
}
