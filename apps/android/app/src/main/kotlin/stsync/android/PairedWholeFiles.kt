package stsync.android

import android.content.Context
import android.util.AtomicFile
import android.util.Base64
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.nio.file.Files
import java.security.MessageDigest
import java.util.function.BooleanSupplier
import java.util.function.Consumer
import java.util.function.Predicate
import stsync.bridge.StsyncBridge

internal class PairedWholeFiles(private val context: Context) {
    // Android can expose its trusted app files root through /data/user/0.
    // Pin its canonical spelling before appending any operation-relative names:
    // native code must still reject links underneath that trusted root.
    private val area = File(context.filesDir.canonicalFile, "paired-whole-files-v1")
    private val hex = Regex("^sha256:[0-9a-f]{64}$")
    private class Refused(val reason: String) : IllegalStateException(reason)

    data class Authorization(
        val scope: PairedWholeEndpoint.Scope,
        val job: PairedWholeEndpoint.Job,
        val snapshot: PairedWholeEndpoint.Snapshot?,
        val current: () -> Boolean,
        val stopped: () -> Boolean,
        val closed: Boolean,
    ) {
        fun safe() = current() && stopped()
    }

    private data class Binding(val incoming: Boolean, val wire: JSONObject, val canonical: String, val snapshot: String) {
        val id get() = wire.getString("operation_id")
        val path get() = wire.getString("path")
        val digest get() = wire.getString("digest")
        val length get() = wire.getString("size").toLong()
        val beforeSize get() = if (wire.has("expected_size")) wire.getString("expected_size").toLong() else -1L
        val beforeDigest get() = wire.optString("expected_digest")
    }

    fun operate(request: JSONObject, a: Authorization,
                persistAuthorized: ((() -> Unit) -> Unit)): JSONObject {
        val op = request.getString("op")
        val answerType = when (op) {
            "pull" -> "status"
            "push" -> "ack"
            else -> "status"
        }
        fun response(s: String, reason: String? = null) = base(request, answerType)
            .put("status", s).apply {
                if (op == "push") put("offset", request.getString("offset"))
                if (reason != null) put("reason", reason)
            }
        return try {
            RuntimeLease.exclusive(context) {
                if (!a.safe()) throw Refused("runtime_active")
                if(a.closed && op!="query")throw Refused("scope_changed")
                val b = admit(request, a)
                val folder = operationFolder(a, b)
                when (op) {
                    "pull" -> pull(request, a, b, folder, persistAuthorized)
                    "push" -> push(request, a, b, folder, persistAuthorized)
                    "skip" -> response(skip(b, folder, persistAuthorized))
                    "group" -> response(prepareGroup(request, a, b, folder, persistAuthorized))
                    "apply" -> response(apply(a, b, folder, persistAuthorized))
                    "query" -> response(query(a, b, folder, persistAuthorized))
                    else -> response("held", "path_rejected")
                }
            }
        } catch (e: Refused) { response("held", e.reason) }
          catch (_: Exception) { response("interrupted", "storage_unavailable") }
    }

    fun permitsSeal(scope: PairedWholeEndpoint.Scope, job: PairedWholeEndpoint.Job, partial: Boolean): Boolean {
        val folder = jobFolder(scope, job)
        val rows = folder.listFiles() ?: return !folder.exists()
        return rows.filter { it.isDirectory }.all { operation ->
            val row = readRecord(operation) ?: return@all false
            row.getString("phase") == "applied" || row.getString("phase") == "pulled" ||
                (partial && row.getString("phase") == "held")
        }
    }

    private fun admit(request: JSONObject, a: Authorization): Binding {
        val operation = request.getString("op")
        val wire = request.getJSONObject("binding")
        val path = wire.getString("path")
        val handle = path.removePrefix("data/").substringBefore('/')
        val route = StsyncBridge.nativePairedRoute(path)
        if (route !in 0..3 || handle !in a.job.matched) throw Refused("path_rejected")
        val snapshot = request.getString("source_snapshot")
        val j = a.job
        val incoming = operation != "pull"
        val matches = if (incoming)
            wire.getString("mapping_id") == j.pcMapping && wire.getString("source_root_id") == j.pcRoot &&
            wire.getString("target_mapping_id") == j.phoneMapping && wire.getString("target_root_id") == j.phoneRoot
        else
            wire.getString("mapping_id") == j.phoneMapping && wire.getString("source_root_id") == j.phoneRoot &&
            wire.getString("target_mapping_id") == j.pcMapping && wire.getString("target_root_id") == j.pcRoot
        if (!matches || wire.getString("job_id") != j.id ||
            wire.getString("generation") != j.generation.toString()) throw Refused("scope_changed")
        val normalized = StsyncBridge.canonicalizeJson(wire.toString().toByteArray(Charsets.UTF_8))
            ?: throw Refused("path_rejected")
        return Binding(incoming, wire, normalized, snapshot)
    }

    private fun pull(request: JSONObject, a: Authorization, b: Binding, folder: File,
                     persistAuthorized: ((() -> Unit) -> Unit)): JSONObject {
        val scan = a.snapshot ?: throw Refused("scope_changed")
        if (scan.identity != b.snapshot) throw Refused("scope_changed")
        val expected = (0 until scan.rows.length()).any { n ->
            val row = scan.rows.getJSONArray(n)
            row.getString(0) == b.path && row.getString(1) == b.digest && row.getString(2) == b.length.toString()
        }
        if (!expected) throw Refused("content_mismatch")
        val staged = File(folder, "source.bin")
        val known = boundRecord(folder, b)
        if (known == null) {
            limit(a, b.length)
            val partial = File.createTempFile("snapshot-", ".tmp", folder)
            try {
                FileOutputStream(partial).use { stream ->
                    check(StsyncBridge.nativePairedStream(a.scope.grant.scope.data.absolutePath, b.path, b.length, b.digest,
                        BooleanSupplier(a::safe), Consumer { stream.write(it) }))
                    stream.fd.sync()
                }
                check(a.safe() && !Files.isSymbolicLink(staged.toPath()))
                Files.move(partial.toPath(), staged.toPath(), java.nio.file.StandardCopyOption.ATOMIC_MOVE,
                    java.nio.file.StandardCopyOption.REPLACE_EXISTING)
                persistAuthorized { save(folder, newRecord(b).put("phase", "pulled")) }
            } finally { partial.delete() }
        } else if (known.getString("phase") != "pulled") throw Refused("scope_changed")
        val offset = request.getString("offset").toLong()
        if (offset !in 0..b.length || !staged.isFile || Files.isSymbolicLink(staged.toPath()) ||
            staged.length() != b.length) throw Refused("content_mismatch")
        val bytes = ByteArray(minOf(CHUNK.toLong(), b.length - offset).toInt())
        RandomAccessFile(staged, "r").use { file -> file.seek(offset); file.readFully(bytes) }
        if (!a.safe()) throw Refused("scope_changed")
        return base(request, "chunk").put("offset", offset.toString())
            .put("data", Base64.encodeToString(bytes, Base64.NO_WRAP))
    }

    private fun push(request: JSONObject, a: Authorization, b: Binding, folder: File,
                    persistAuthorized: ((() -> Unit) -> Unit)): JSONObject {
        val supplied = request.getString("offset").toLong()
        val data = Base64.decode(request.getString("data"), Base64.NO_WRAP)
        val stage = File(folder, "incoming.bin")
        val previous = boundRecord(folder, b)
        if (previous?.getString("phase") == "pulled") throw Refused("scope_changed")
        if (Files.isSymbolicLink(stage.toPath())) throw Refused("path_rejected")
        if (previous == null) {
            if (supplied != 0L || stage.exists()) throw Refused("scope_changed")
            limit(a, b.length)
            persistAuthorized { save(folder, newRecord(b).put("phase", "staging")) }
        }
        val row = boundRecord(folder, b) ?: throw Refused("scope_changed")
        var existing = if (stage.exists()) stage.length() else 0L
        if (existing > b.length || supplied > existing || data.size.toLong() > b.length - supplied)
            throw Refused("content_mismatch")
        if (row.getString("phase") != "staging" && existing != b.length) throw Refused("content_mismatch")
        if (!a.safe()) throw Refused("scope_changed")
        RandomAccessFile(stage, "rw").use { file ->
            if (!a.safe()) throw Refused("scope_changed")
            file.seek(supplied)
            if (supplied < existing) {
                if (supplied + data.size > existing) throw Refused("content_mismatch")
                val same = ByteArray(data.size); file.readFully(same)
                if (!same.contentEquals(data)) throw Refused("content_mismatch")
            } else {
                file.write(data)
                file.fd.sync()
                existing += data.size
            }
        }
        if (existing == b.length && row.getString("phase") == "staging") {
            if (!verify(stage, b) { a.safe() }) throw Refused("content_mismatch")
            persistAuthorized { save(folder, row.put("phase", "staged")) }
        }
        return base(request, "ack").put("offset", existing.toString())
            .put("status", if (existing == b.length) "staged" else "staging")
    }

    private fun skip(b: Binding, folder: File, persistAuthorized: ((() -> Unit) -> Unit)): String {
        val row = boundRecord(folder,b) ?: return "missing"
        if (row.getString("phase")=="held") return "held"
        if (row.getString("phase")!="staged") throw Refused("result_pending")
        persistAuthorized { save(folder,row.put("phase","held")) }
        return "held"
    }

    private fun prepareGroup(request: JSONObject, a: Authorization, b: Binding, folder: File,
                             persistAuthorized: ((() -> Unit) -> Unit)): String {
        if (!b.path.substringAfter("data/").substringAfter('/').startsWith("groups/") ||
            StsyncBridge.nativePairedRoute(b.path) != 3) throw Refused("path_rejected")
        val row = boundRecord(folder, b) ?: return "missing"
        if (row.getString("phase") != "staged") throw Refused("result_pending")
        val stage = File(folder, "incoming.bin")
        if (b.length > 16 * 1024 * 1024 || !verify(stage, b) { a.safe() }) throw Refused("content_mismatch")
        val deps = request.getJSONArray("dependencies")
        val expected = JSONArray()
        for (i in 0 until deps.length()) expected.put(deps.getJSONArray(i))
        expected.put(JSONArray(listOf(b.path,b.digest,b.length.toString())))
        val staged = JSONArray()
        val ops = jobFolder(a.scope, a.job).listFiles() ?: throw Refused("storage_unavailable")
        for (entry in ops) {
            val item = readRecord(entry) ?: continue
            if (!item.getBoolean("incoming") || item.getString("phase") !in setOf("staged", "writing", "applied"))
                continue
            val wire = item.getJSONObject("wire")
            staged.put(JSONArray(listOf(wire.getString("path"),wire.getString("digest"),wire.getString("size"))))
        }
        val initial = a.snapshot ?: throw Refused("scope_changed")
        val checked = StsyncBridge.nativePairedGroupProof(b.path, stage.readText(Charsets.UTF_8),
            expected.toString(),initial.rows.toString(),staged.toString())
            ?.let { JSONArray(it) } ?: throw Refused("content_mismatch")
        fun sorted(list: JSONArray) = (0 until list.length()).map { list.getJSONArray(it).toString() }.sorted()
        if (sorted(checked) != sorted(deps)) throw Refused("content_mismatch")
        persistAuthorized {
            if (row.has("group")) check(sorted(row.getJSONArray("group")) == sorted(checked))
            else save(folder,row.put("group",checked))
        }
        return "staged"
    }

    private fun groupApproved(a: Authorization,b: Binding,record: JSONObject): Boolean {
        val relative=b.path.substringAfter("data/").substringAfter('/')
        if (relative.startsWith("groups/")) {
            val deps = record.optJSONArray("group") ?: return false
            val current = BooleanSupplier(a::safe)
            for (i in 0 until deps.length()) {
                val ref = deps.getJSONArray(i)
                val live = StsyncBridge.nativePairedRawId(a.scope.grant.scope.data.absolutePath, ref.getString(0), current)
                    ?: return false
                if(!sameArray(JSONArray(live), JSONArray(listOf(ref.getString(1),ref.getString(2))))) return false
            }
            return true
        }
        if(!relative.startsWith("group chats/"))return false
        val all = jobFolder(a.scope,a.job).listFiles() ?: return false
        return all.any { folder ->
            val refs=readRecord(folder)?.optJSONArray("group") ?: return@any false
            (0 until refs.length()).any { i ->
                val ref=refs.getJSONArray(i)
                ref.getString(0)==b.path && ref.getString(1)==b.digest && ref.getString(2)==b.length.toString()
            }
        }
    }

    private fun apply(a: Authorization, b: Binding, folder: File,
                      persistAuthorized: ((() -> Unit) -> Unit)): String {
        val record = boundRecord(folder, b) ?: return "missing"
        val recordPhase = resolveApplied(a, b, folder, record, persistAuthorized)
        if (recordPhase == "applied" || recordPhase == "held") return recordPhase
        if (recordPhase !in setOf("staged", "interrupted")) return "interrupted"
        val mode = StsyncBridge.nativePairedRoute(b.path)
        // A group must arrive with a separate immutable bundle plan; never let
        // a standalone file operation stand in for that group transaction.
        if (mode == 3 && !groupApproved(a,b,record)) throw Refused("result_pending")
        val stage = File(folder, "incoming.bin")
        val vault = File(folder, "backup").also(::privateDirectory)
        if (!verify(stage, b) { a.safe() }) throw Refused("content_mismatch")
        val status = StsyncBridge.nativePairedCommit(a.scope.grant.scope.data.absolutePath, b.path,
            b.beforeSize, b.beforeDigest, b.length, b.digest, stage.absolutePath, vault.absolutePath, b.id, mode == 3,
            BooleanSupplier(a::safe), Predicate { json ->
                val intended = JSONObject(json)
                if (mode == 3 && !groupApproved(a,b,record)) return@Predicate false
                persistAuthorized {
                    if (record.has("intent")) check(same(record.getJSONObject("intent"), intended))
                    else save(folder, record.put("intent", intended).put("phase", "writing"))
                }
                true
            })
        if (status == 0) {
            persistAuthorized {
                check(record.has("intent"))
                save(folder, record.put("phase", "applied"))
            }
            return "applied"
        }
        return if (status == 2) "interrupted" else "held"
    }

    private fun query(a: Authorization, b: Binding, folder: File,
                      persistAuthorized: ((() -> Unit) -> Unit)): String {
        val row = boundRecord(folder, b) ?: return "missing"
        return resolveApplied(a, b, folder, row, persistAuthorized)
    }

    private fun resolveApplied(a: Authorization, b: Binding, folder: File, row: JSONObject,
                               persistAuthorized: ((() -> Unit) -> Unit)): String {
        val state = row.getString("phase")
        if (state !in setOf("writing", "applied")) return state
        val live = StsyncBridge.nativePairedRawId(a.scope.grant.scope.data.absolutePath, b.path, BooleanSupplier(a::safe))
        val wanted = row.getJSONObject("intent").getJSONArray("after")
        if (live != null && sameArray(JSONArray(live), wanted)) {
            if (state != "applied") persistAuthorized { save(folder, row.put("phase", "applied")) }
            return "applied"
        }
        return if (state == "applied") "held" else "interrupted"
    }

    private fun limit(a: Authorization, adding: Long) {
        val folder = jobFolder(a.scope, a.job)
        val rows = folder.listFiles() ?: throw Refused("storage_unavailable")
        if (rows.size > 4096) throw Refused("quota_exceeded")
        var total = 0L
        for (entry in rows) {
            val bytes = readRecord(entry)?.getJSONObject("wire")?.getString("size")?.toLong() ?: continue
            if (bytes < 0 || bytes > MAX_BYTES - total) throw Refused("quota_exceeded")
            total += bytes
        }
        if (adding > MAX_BYTES - total) throw Refused("quota_exceeded")
        if (folder.usableSpace < adding) throw Refused("storage_unavailable")
    }

    private fun verify(file: File, b: Binding, current: () -> Boolean): Boolean {
        if (!file.isFile || file.length() != b.length || Files.isSymbolicLink(file.toPath()) ||
            !hex.matches(b.digest)) return false
        val sha = MessageDigest.getInstance("SHA-256")
        var count = 0L
        Files.newInputStream(file.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS).use { stream ->
            val buffer = ByteArray(65536)
            while (current()) {
                val n = stream.read(buffer)
                if (n < 0) break
                count += n
                if (count > b.length) return false
                sha.update(buffer,0,n)
            }
        }
        return current() && count == b.length && "sha256:" + sha.digest().joinToString("") { "%02x".format(it) } == b.digest
    }

    private fun boundRecord(folder: File, b: Binding): JSONObject? {
        val x = readRecord(folder) ?: return null
        if (x.getString("binding") != b.canonical || x.getString("snapshot") != b.snapshot ||
            x.getBoolean("incoming") != b.incoming) throw Refused("scope_changed")
        return x
    }
    private fun newRecord(b: Binding) = JSONObject().put("binding", b.canonical).put("wire", b.wire)
        .put("snapshot", b.snapshot).put("incoming", b.incoming)
    private fun base(request: JSONObject, op: String) = JSONObject().put("op", op)
        .put("id", request.getString("id")).put("source_snapshot", request.getString("source_snapshot"))
        .put("binding", request.getJSONObject("binding"))
    private fun same(a: JSONObject, b: JSONObject): Boolean =
        StsyncBridge.canonicalizeJson(a.toString().toByteArray(Charsets.UTF_8)) ==
            StsyncBridge.canonicalizeJson(b.toString().toByteArray(Charsets.UTF_8))
    private fun sameArray(a: JSONArray, b: JSONArray): Boolean =
        a.length() == 2 && b.length() == 2 && (0..1).all { a.getString(it) == b.getString(it) }
    private fun readRecord(folder: File): JSONObject? {
        val storage = File(folder, "operation.json")
        if (!storage.exists()) return null
        check(storage.isFile && !Files.isSymbolicLink(storage.toPath()) && storage.length() <= 32768)
        return JSONObject(AtomicFile(storage).readFully().toString(Charsets.UTF_8))
    }
    private fun save(folder: File, row: JSONObject) {
        val data = row.toString().toByteArray(Charsets.UTF_8)
        require(data.size <= 32768)
        val atomic = AtomicFile(File(folder, "operation.json"))
        val file = atomic.startWrite()
        try {
            file.write(data)
            file.fd.sync()
            atomic.finishWrite(file)
        } catch (error: Exception) {
            atomic.failWrite(file)
            throw error
        }
    }
    private fun jobFolder(scope: PairedWholeEndpoint.Scope, job: PairedWholeEndpoint.Job): File {
        val key = NativeInbox.sha256Hex(listOf(scope.peer, scope.pin, scope.epoch, scope.grant.mapping,
            scope.grant.root, job.pcMapping, job.pcRoot, job.id, job.generation.toString())
            .joinToString("\u0000").toByteArray(Charsets.UTF_8))
        return File(area, key)
    }
    private fun operationFolder(a: Authorization,b: Binding): File {
        check(a.safe())
        privateDirectory(area)
        NoMediaGuard.ensureInDirectory(area)
        val job = jobFolder(a.scope, a.job).also(::privateDirectory)
        return File(job, b.id).also(::privateDirectory)
    }
    private fun privateDirectory(file: File) {
        if (!file.exists()) check(file.mkdir())
        check(file.isDirectory && !Files.isSymbolicLink(file.toPath()) &&
            file.canonicalFile.toPath().startsWith(context.filesDir.canonicalFile.toPath()))
    }

    companion object {
        private const val CHUNK = 48 * 1024
        private const val MAX_BYTES = 64L * 1024 * 1024 * 1024
    }
}
