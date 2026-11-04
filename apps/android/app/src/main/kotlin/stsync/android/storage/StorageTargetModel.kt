package stsync.android.storage

/** Both storage backends stay disconnected until real SAF and runtime lifecycle acceptance. */
object StorageTargetFeature {
    const val enabled: Boolean = false
}

enum class StorageFailure {
    PERMISSION_LOST, READ_ONLY, RESTRICTED_DIRECTORY, TARGET_UNAVAILABLE,
    UNSUPPORTED_PROVIDER, UNKNOWN_CAPACITY, INSUFFICIENT_SPACE, INVALID_PATH,
    CONFLICT, RUNTIME_NOT_QUIESCENT, SOURCE_CHANGED, INTEGRITY_FAILURE,
    JOURNAL_MISMATCH, ACTIVATION_DISABLED, CANCELLED, IO_FAILURE,
}

class StorageTargetException(val failure: StorageFailure, message: String) : IllegalStateException(message)

internal fun reject(failure: StorageFailure, message: String): Nothing = throw StorageTargetException(failure, message)

data class StoredFile(val size: Long, val sha256: String) {
    init {
        require(size >= 0)
        require(sha256.matches(Regex("[0-9a-f]{64}")))
    }
}

internal fun validateStorageRelativePath(path: String) {
    if (!Charsets.UTF_8.newEncoder().canEncode(path)) reject(StorageFailure.INVALID_PATH, "Malformed Unicode path")
    val parts = path.split('/')
    if (path.length > 4096 || parts.size > 64 || parts.any { part ->
            part.isEmpty() || part == "." || part == ".." || part.length > 255 ||
                part.any { it == '\\' || it == ':' || it.code < 32 || it.code == 127 }
        }) reject(StorageFailure.INVALID_PATH, "Unsafe relative storage path")
}

/** Small-map regression oracle; disk backends use validateStorageRelativePath directly. */
class StorageSnapshot(files: Map<String, StoredFile>) {
    val files: Map<String, StoredFile> = java.util.Collections.unmodifiableMap(LinkedHashMap(files))
    override fun equals(other: Any?): Boolean = other is StorageSnapshot && files == other.files
    override fun hashCode(): Int = files.hashCode()
    init {
        require(files.size <= 100_000)
        files.keys.forEach { path ->
            validateStorageRelativePath(path)
            var parent = path.substringBeforeLast('/', "")
            while (parent.isNotEmpty()) {
                if (parent in files) reject(StorageFailure.INVALID_PATH, "A file is also a parent directory")
                parent = parent.substringBeforeLast('/', "")
            }
        }
    }

    fun totalBytes(): Long = files.values.fold(0L) { total, file -> Math.addExact(total, file.size) }
}

data class TargetAccess(
    val identity: String,
    val persistentRead: Boolean,
    val persistentWrite: Boolean,
    val available: Boolean,
    val directoryAllowed: Boolean,
    val canCreate: Boolean,
    val canReadBack: Boolean,
    val freeBytes: Long?,
) {
    fun validate() {
        require(identity.isNotBlank())
        if (!directoryAllowed) reject(StorageFailure.RESTRICTED_DIRECTORY, "The selected directory cannot be managed")
        if (!available) reject(StorageFailure.TARGET_UNAVAILABLE, "The selected directory is unavailable")
        if (!persistentRead) reject(StorageFailure.PERMISSION_LOST, "Persistent read permission is missing")
        if (!persistentWrite) reject(StorageFailure.READ_ONLY, "Persistent write permission is missing")
        if (!canCreate || !canReadBack) reject(StorageFailure.UNSUPPORTED_PROVIDER, "Verified generation writes are unsupported")
    }
}

enum class CopySource { WORKING, TARGET }
data class PlannedFile(val path: String, val content: StoredFile, val source: CopySource)
data class StoragePlan(val files: List<PlannedFile>, val conflicts: List<String>) {
    fun snapshot() = StorageSnapshot(files.associate { it.path to it.content })
}

object StorageTargetPlanner {
    /** Deletions remove entries only from the new generation; old generations remain intact. */
    fun reconcile(baseline: StorageSnapshot, working: StorageSnapshot, target: StorageSnapshot): StoragePlan {
        val files = mutableListOf<PlannedFile>()
        val conflicts = mutableListOf<String>()
        for (path in (baseline.files.keys + working.files.keys + target.files.keys).sorted()) {
            val old = baseline.files[path]
            val local = working.files[path]
            val remote = target.files[path]
            when {
                local == remote -> local?.let { files += PlannedFile(path, it, CopySource.WORKING) }
                local == old -> remote?.let { files += PlannedFile(path, it, CopySource.TARGET) }
                remote == old -> local?.let { files += PlannedFile(path, it, CopySource.WORKING) }
                else -> conflicts += path
            }
        }
        if (conflicts.isEmpty()) {
            // Individually valid inputs may merge into a file/directory collision.
            try {
                StorageSnapshot(files.associate { it.path to it.content })
                // Provider name comparison is not universally POSIX; fail conservatively on aliases.
                val names = hashMapOf<String, String>()
                files.forEach { file ->
                    var path = file.path
                    while (path.isNotEmpty()) {
                        val key = java.text.Normalizer.normalize(path, java.text.Normalizer.Form.NFC).lowercase(java.util.Locale.ROOT)
                        val previous = names.putIfAbsent(key, path)
                        if (previous != null && previous != path) reject(StorageFailure.INVALID_PATH, "Provider name aliases need explicit resolution")
                        path = path.substringBeforeLast('/', "")
                    }
                }
            }
            catch (error: StorageTargetException) {
                if (error.failure != StorageFailure.INVALID_PATH) throw error
                conflicts += files.map { it.path }
            }
        }
        return StoragePlan(files, conflicts.distinct().sorted())
    }

    /** Full candidate copies are required on both sides; existing data is never a space credit. */
    fun checkSpace(plan: StoragePlan, targetFree: Long?, privateFree: Long?, reserve: Long = 32L * 1024 * 1024) {
        require(reserve >= 0)
        if (targetFree == null || privateFree == null) reject(StorageFailure.UNKNOWN_CAPACITY, "Available space must be established before migration")
        val required = try { Math.addExact(plan.snapshot().totalBytes(), reserve) }
        catch (_: ArithmeticException) { reject(StorageFailure.INSUFFICIENT_SPACE, "Storage budget exceeds supported size") }
        if (targetFree < required || privateFree < required) reject(StorageFailure.INSUFFICIENT_SPACE, "Not enough space to retain old data and verify both candidates")
    }
}
