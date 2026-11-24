package stsync.android

import android.content.Context
import android.system.Os
import android.system.OsConstants
import java.io.File
import java.io.FileOutputStream
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.OpenOption
import java.nio.file.Path
import java.nio.file.StandardCopyOption
import java.nio.file.StandardOpenOption
import java.nio.file.attribute.BasicFileAttributes
import java.nio.file.NoSuchFileException
import java.security.MessageDigest
import org.json.JSONObject
import stsync.bridge.StsyncBridge

/** Embedded host, exact bytes, no delete. A staged file is not an apply receipt. */
internal class PairedSyncDestination(private val context: Context) {
    data class Content(val size: Long, val digest: String) {
        init {
            require(size in 0..NativeInbox.MAX_FILE_BYTES && DIGEST.matches(digest))
        }
    }
    data class Binding(
        val operationId: String, val jobId: String, val generation: Long,
        val mappingId: String, val sourceRootId: String,
        val targetMappingId: String, val targetRootId: String,
        val path: String, val expected: Content?, val desired: Content,
    ) {
        init {
            require(validUuid(operationId) && validUuid(jobId) && generation > 0)
            require(listOf(mappingId, sourceRootId, targetMappingId, targetRootId).all(::validId))
            require(allows(path))
        }
    }
    data class Result(val status: String, val reason: String? = null)
    private class Blocked(val code: String) : IllegalStateException(code)

    fun status(peer: String, binding: Binding, target: NativeShares.DailyRoot,
               authorized: () -> Boolean): Result = guarded {
        RuntimeLease.exclusive(context) {
            checkBinding(binding, target, authorized)
            val recorded = load(journal(peer, binding), peer, binding, target)
            val file = destination(target, binding.path)
            when {
                recorded == "verified" && content(file) == binding.desired -> Result("applied")
                recorded == "verified" -> Result("blocked", "target_changed")
                recorded == "writing" -> Result("interrupted")
                stage(peer, binding) != null -> Result("staged")
                else -> Result("missing", "stage_missing")
            }
        }
    }

    fun authorizeGeneration(peer: String, job: String, generation: Long, source: NativePush.PairedSource,
                            target: NativeShares.DailyRoot, adopt: Boolean,
                            authorized: () -> Boolean): Result = guarded {
        RuntimeLease.exclusive(context) {
            if (!authorized()) throw Blocked("scope_changed")
            val fence = fence(peer, source, target)
            val old = readObject(fence)
            if (old != null) {
                val last = old.getString("generation").toLong()
                val owner = old.getString("job_id")
                if (generation < last || (generation == last && job != owner))
                    throw Blocked("scope_changed")
                if (generation == last) return@exclusive Result("ready")
            }
            if (!adopt) throw Blocked("scope_changed")
            if (!authorized()) throw Blocked("scope_changed")
            saveObject(fence, JSONObject().put("job_id", job).put("generation", generation.toString()))
            Result("ready")
        }
    }

    fun apply(peer: String, binding: Binding, target: NativeShares.DailyRoot,
              authorized: () -> Boolean,
              commitAuthorized: ((() -> Unit) -> Unit)): Result = guarded {
        RuntimeLease.exclusive(context) {
            checkBinding(binding, target, authorized)
            checkFence(peer, binding, target)
            checkStopped()
            val journal = journal(peer, binding)
            val previous = load(journal, peer, binding, target)
            val file = destination(target, binding.path)
            val observed = content(file)
            if (previous == "verified") {
                if (observed != binding.desired) throw Blocked("target_changed")
                return@exclusive Result("applied")
            }
            if (previous == "writing" && observed == binding.desired) {
                CharacterDeployment(context).validateContent(binding.path, file.toFile())
                checkBinding(binding, target, authorized)
                checkStopped()
                fsyncDirectory(file.parent)
                save(journal, peer, binding, target, "verified")
                return@exclusive Result("applied")
            }
            if (observed != binding.expected) throw Blocked("target_changed")
            val stage = stage(peer, binding) ?: return@exclusive Result("interrupted", "stage_missing")
            // Bind this operation before writing backup or pending bytes. A
            // crash cannot leave an operation ID open to different content.
            save(journal, peer, binding, target, "prepared")
            val parent = createDestinationParents(target, binding.path)
            val journalDirectory = journal.toPath().parent
            ensureJournalDirectory(journalDirectory)
            val pending = Files.createTempFile(journalDirectory, ".pending-", ".bin")
            try {
                copySync(stage.toPath(), pending)
                if (content(pending) != binding.desired) throw Blocked("stage_missing")
                CharacterDeployment(context).validateContent(binding.path, pending.toFile())
                if (observed != null) {
                    val backup = journal.toPath().resolveSibling("backup.bin")
                    if (!Files.exists(backup, LinkOption.NOFOLLOW_LINKS)) {
                        val pendingBackup = Files.createTempFile(backup.parent, ".backup-", ".pending")
                        try {
                            copySync(file, pendingBackup)
                            if (content(pendingBackup) != observed) throw Blocked("target_changed")
                            Files.move(pendingBackup, backup, StandardCopyOption.ATOMIC_MOVE)
                            fsyncDirectory(backup.parent)
                        } finally { Files.deleteIfExists(pendingBackup) }
                    }
                    if (content(backup) != observed) throw Blocked("storage_error")
                }
                checkBinding(binding, target, authorized)
                checkStopped()
                // Check the exact target and current grant again at the point of commit.
                if (destination(target, binding.path) != file || content(file) != binding.expected)
                    throw Blocked("target_changed")
                commitAuthorized {
                    checkFence(peer, binding, target)
                    save(journal, peer, binding, target, "writing")
                    Files.move(pending, file, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
                    fsyncDirectory(parent)
                }
                if (content(file) != binding.desired) throw Blocked("storage_error")
                CharacterDeployment(context).validateContent(binding.path, file.toFile())
                save(journal, peer, binding, target, "verified")
                Result("applied")
            } finally { Files.deleteIfExists(pending) }
        }
    }

    private fun checkBinding(binding: Binding, target: NativeShares.DailyRoot, authorized: () -> Boolean) {
        if (!authorized() || binding.targetMappingId != target.mapping || binding.targetRootId != target.root ||
            NativeShares.dailyRootIdentity(target.file) != target.identity) throw Blocked("scope_changed")
    }

    private fun checkStopped() {
        val current = EmbeddedHost.snapshot(context)
        if (current.state != "stopped" || current.desiredState != "stopped" || current.processId != null ||
            current.httpReady || EmbeddedHost.ready(current.port)) throw Blocked("runtime_active")
    }

    private fun stage(peer: String, b: Binding): File? {
        val inbox = NativeInbox(context)
        val record = inbox.records().singleOrNull {
            it.peerId == peer && it.mappingId == b.mappingId && it.rootId == b.sourceRootId &&
                it.path == b.path && it.sizeBytes == b.desired.size && it.digest == b.desired.digest && it.received
        } ?: return null
        return runCatching { inbox.verifiedContent(record).second }.getOrNull()
    }

    private fun destination(target: NativeShares.DailyRoot, relative: String): Path {
        val parts = relative.split('/')
        var path = target.file.toPath()
        parts.dropLast(1).forEach { part ->
            path = path.resolve(part)
            val observed = attributes(path)
            if (observed != null && !observed.isDirectory) throw Blocked("path_rejected")
        }
        path = path.resolve(parts.last())
        val observed = attributes(path)
        if (observed != null && !observed.isRegularFile) throw Blocked("path_rejected")
        return path
    }

    private fun createDestinationParents(target: NativeShares.DailyRoot, relative: String): Path {
        var path = target.file.toPath()
        relative.split('/').dropLast(1).forEach { part ->
            val parent = path
            path = path.resolve(part)
            if (attributes(path) == null) {
                Files.createDirectory(path)
                fsyncDirectory(parent)
            }
            if (attributes(path)?.isDirectory != true) throw Blocked("path_rejected")
        }
        return path
    }

    private fun attributes(path: Path): BasicFileAttributes? = try {
        Files.readAttributes(path, BasicFileAttributes::class.java, LinkOption.NOFOLLOW_LINKS)
    } catch (_: NoSuchFileException) { null }

    private fun content(path: Path): Content? {
        val observed = attributes(path) ?: return null
        if (!observed.isRegularFile || observed.size() > NativeInbox.MAX_FILE_BYTES) throw Blocked("path_rejected")
        val hash = MessageDigest.getInstance("SHA-256")
        var size = 0L
        Files.newInputStream(path, LinkOption.NOFOLLOW_LINKS).use { source ->
            val buf = ByteArray(128 * 1024)
            while (true) {
                val count = source.read(buf)
                if (count < 0) break
                size += count
                if (size > NativeInbox.MAX_FILE_BYTES) throw Blocked("path_rejected")
                hash.update(buf, 0, count)
            }
        }
        val after = attributes(path)
        if (after == null || !after.isRegularFile || observed.size() != size || after.size() != size ||
            observed.lastModifiedTime() != after.lastModifiedTime() || observed.fileKey() != after.fileKey())
            throw Blocked("target_changed")
        return Content(size, "sha256:" + hash.digest().joinToString("") { "%02x".format(it) })
    }

    private fun copySync(source: Path, target: Path) {
        val options = arrayOf<OpenOption>(StandardOpenOption.WRITE, LinkOption.NOFOLLOW_LINKS)
        java.nio.channels.FileChannel.open(target, *options).use { out ->
            val output = java.nio.channels.Channels.newOutputStream(out)
            Files.newInputStream(source, LinkOption.NOFOLLOW_LINKS).use { it.copyTo(output) }
            out.force(true)
        }
    }

    private fun journal(peer: String, binding: Binding): File {
        require(validId(peer))
        val key = NativeInbox.sha256Hex((peer + "/" + binding.operationId).toByteArray(Charsets.UTF_8))
        return File(context.filesDir, "paired-sync-journal/$key/receipt.json")
    }

    private fun fence(peer: String, source: NativePush.PairedSource, target: NativeShares.DailyRoot): File {
        val key = NativeInbox.sha256Hex(listOf(peer, source.mapping, source.root, target.mapping, target.root)
            .joinToString("/").toByteArray(Charsets.UTF_8))
        return File(context.filesDir, "paired-sync-journal/fence-$key/generation.json")
    }

    private fun checkFence(peer: String, b: Binding, target: NativeShares.DailyRoot) {
        val value = readObject(fence(peer, NativePush.PairedSource(b.mappingId, b.sourceRootId), target))
            ?: throw Blocked("scope_changed")
        if (value.getString("generation") != b.generation.toString() ||
            value.getString("job_id") != b.jobId) throw Blocked("scope_changed")
    }

    private fun readObject(file: File): JSONObject? {
        val attrs = attributes(file.toPath()) ?: return null
        require(attrs.isRegularFile && attrs.size() <= 16 * 1024)
        return JSONObject(Files.newInputStream(file.toPath(), LinkOption.NOFOLLOW_LINKS)
            .bufferedReader(Charsets.UTF_8).use { it.readText() })
    }

    private fun fields(peer: String, b: Binding, target: NativeShares.DailyRoot) = linkedMapOf(
        "peer" to peer, "operation_id" to b.operationId, "job_id" to b.jobId,
        "generation" to b.generation.toString(), "mapping_id" to b.mappingId,
        "source_root_id" to b.sourceRootId, "target_mapping_id" to b.targetMappingId,
        "target_root_id" to b.targetRootId, "root_identity" to target.identity, "path" to b.path,
        "old_size" to b.expected?.size?.toString().orEmpty(), "old_digest" to b.expected?.digest.orEmpty(),
        "size" to b.desired.size.toString(), "digest" to b.desired.digest,
    )

    private fun load(file: File, peer: String, b: Binding, target: NativeShares.DailyRoot): String? {
        val value = readObject(file) ?: return null
        if (fields(peer, b, target).any { (key, expected) -> value.getString(key) != expected })
            throw Blocked("scope_changed")
        return value.getString("state").also { require(it in setOf("prepared", "writing", "verified")) }
    }

    private fun save(file: File, peer: String, b: Binding, target: NativeShares.DailyRoot, state: String) {
        saveObject(file, JSONObject(fields(peer, b, target)).put("state", state))
    }

    private fun saveObject(file: File, value: JSONObject) {
        val dir = file.parentFile.toPath()
        ensureJournalDirectory(dir)
        val data = value.toString()
        val temporary = Files.createTempFile(dir, ".receipt-", ".tmp")
        try {
            FileOutputStream(temporary.toFile()).use { it.write(data.toByteArray(Charsets.UTF_8)); it.fd.sync() }
            Files.move(temporary, file.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
            fsyncDirectory(dir)
        } finally { Files.deleteIfExists(temporary) }
    }

    private fun ensureJournalDirectory(dir: Path) {
        for (part in listOf(dir.parent, dir)) {
            if (attributes(part) == null) {
                Files.createDirectory(part)
                fsyncDirectory(part.parent)
            }
            if (attributes(part)?.isDirectory != true) throw Blocked("storage_error")
        }
    }

    private fun fsyncDirectory(path: Path) {
        val fd = Os.open(path.toString(), OsConstants.O_RDONLY or OsConstants.O_NOFOLLOW, 0)
        try {
            require(OsConstants.S_ISDIR(Os.fstat(fd).st_mode))
            Os.fsync(fd)
        } finally { Os.close(fd) }
    }

    private fun guarded(action: () -> Result): Result = try { action() }
        catch (error: Blocked) { Result("blocked", error.code) }
        catch (_: Exception) { Result("blocked", "storage_error") }

    companion object {
        private val DIGEST = Regex("^sha256:[0-9a-f]{64}$")
        private val UUID = Regex("^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$")
        private val ID = Regex("^[A-Za-z0-9._-]{1,128}$")
        internal fun validUuid(value: String) =
            UUID.matches(value) && value != "00000000-0000-0000-0000-000000000000"
        internal fun validId(value: String) = ID.matches(value) && value != "." && value != ".."
        // Settings have a separate structured merge contract; raw replacement
        // could overwrite local credentials and session preferences. Group
        // bundles likewise require their own referential consistency contract.
        fun allows(path: String): Boolean =
            TavernMaterial.normalize(path) == path && TavernMaterial.isShareable(path) &&
                StsyncBridge.nativePathAllowed(path) && when (TavernMaterial.kind(path)) {
                    TavernMaterialKind.CHARACTER -> path.startsWith("characters/") &&
                        path.count { it == '/' } == 1 && path.endsWith(".png", true)
                    TavernMaterialKind.CHAT -> path.startsWith("chats/") && path.endsWith(".jsonl", true)
                    TavernMaterialKind.WORLDBOOK -> path.startsWith("worlds/") && path.endsWith(".json", true)
                    TavernMaterialKind.USER_FILE, TavernMaterialKind.MEDIA -> true
                    else -> false
                }
    }
}
