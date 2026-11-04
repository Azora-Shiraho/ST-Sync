package stsync.android

import android.content.ContentValues
import android.content.Context
import android.database.DatabaseErrorHandler
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteOpenHelper
import java.io.File
import java.security.MessageDigest
import java.nio.file.Files
import org.json.JSONArray
import org.json.JSONObject

// A bounded cursor, one page, and one file buffer are the only in-memory indexes.
class InstanceBootstrapStore(context: Context) : AutoCloseable {
    @Synchronized override fun close() = helper.close()
    private val privateRoot = context.filesDir
    private val root = File(privateRoot, "instance-bootstrap")
    private val databasePath = context.getDatabasePath("instance-bootstrap.db")
    private val helper = object : SQLiteOpenHelper(context, "instance-bootstrap.db", null, 1) {
        override fun onCreate(db: SQLiteDatabase) {
            db.execSQL("CREATE TABLE jobs (id TEXT PRIMARY KEY, scope TEXT NOT NULL, snapshot TEXT NOT NULL DEFAULT '', state TEXT NOT NULL, files INTEGER NOT NULL DEFAULT 0, bytes INTEGER NOT NULL DEFAULT 0, index_digest TEXT NOT NULL DEFAULT '', next_page INTEGER NOT NULL DEFAULT 0, received_files INTEGER NOT NULL DEFAULT 0, received_bytes INTEGER NOT NULL DEFAULT 0, sealed INTEGER NOT NULL DEFAULT 0)")
            db.execSQL("CREATE TABLE entries (job TEXT NOT NULL, ordinal INTEGER NOT NULL, path TEXT NOT NULL, canonical TEXT NOT NULL, verified INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(job,ordinal), UNIQUE(job,path))")
            db.execSQL("CREATE TABLE paths (job TEXT NOT NULL, folded TEXT NOT NULL, original TEXT NOT NULL, file INTEGER NOT NULL, PRIMARY KEY(job,folded))")
            db.execSQL("CREATE TABLE pages (job TEXT NOT NULL, sequence INTEGER NOT NULL, digest TEXT NOT NULL, PRIMARY KEY(job,sequence))")
        }
        override fun onUpgrade(db: SQLiteDatabase, old: Int, new: Int) { error("unsupported bootstrap schema migration") }
    }
    private var openedDatabase: SQLiteDatabase? = null
    private val db get() = helper.writableDatabase.also { openedDatabase = it }
    internal data class Job(val scope: BootstrapProtocol.Scope, val snapshot: String, val state: String,
        val files: Long, val bytes: Long, val indexDigest: String, val nextPage: Long,
        val receivedFiles: Long, val receivedBytes: Long, val sealed: Boolean)

    data class Summary(val jobId: String, val peerId: String, val mappingId: String, val rootId: String,
        val sourceRelative: String, val categories: Set<String>, val state: String, val totalFiles: Long, val totalBytes: Long)

    // Bounded recovery picker; never materialize the file index for UI.
    @Synchronized fun recentJobs(limit: Int = 32): List<Summary> {
        require(limit in 1..64)
        val result = ArrayList<Summary>()
        db.rawQuery("SELECT id FROM jobs ORDER BY rowid DESC LIMIT ?", arrayOf(limit.toString())).use { cursor ->
            while (cursor.moveToNext()) {
                val job = requireNotNull(job(cursor.getString(0)))
                result += Summary(job.scope.job, job.scope.peer, job.scope.mapping, job.scope.root,
                    job.scope.sourceRelative, job.scope.categories, job.state, job.files, job.bytes)
            }
        }
        return result
    }

    @Synchronized internal fun create(scope: BootstrapProtocol.Scope) {
        require(job(scope.job) == null) { "初始化任务标识已存在" }
        val json = JSONObject().put("peer", scope.peer).put("job", scope.job).put("mapping", scope.mapping)
            .put("root", scope.root).put("source", scope.sourceRelative).put("categories", JSONArray(scope.categories.sorted()))
            .put("reserve_bytes", scope.reserveBytes.toString()).put("max_bytes", scope.maxBytes.toString()).put("max_file_bytes", scope.maxFileBytes.toString())
        db.insertOrThrow("jobs", null, ContentValues().apply {
            put("id", scope.job); put("scope", json.toString()); put("state", "preparing")
        })
    }
    @Synchronized internal fun job(id: String): Job? = readJob(db, id)
    private fun readJob(database: SQLiteDatabase, id: String): Job? = database.rawQuery("SELECT * FROM jobs WHERE id=?", arrayOf(id)).use { c ->
        if (!c.moveToFirst()) return@use null
        fun s(name: String) = c.getString(c.getColumnIndexOrThrow(name))
        fun n(name: String) = c.getLong(c.getColumnIndexOrThrow(name))
        val j = JSONObject(s("scope")); val cats = j.getJSONArray("categories")
        Job(BootstrapProtocol.Scope(j.getString("peer"), j.getString("job"), j.getString("mapping"), j.getString("root"),
            j.getString("source"), (0 until cats.length()).map { cats.getString(it) }.toSet(),
            BootstrapProtocol.decimal(j, "max_bytes"), BootstrapProtocol.decimal(j, "max_file_bytes"), BootstrapProtocol.decimal(j, "reserve_bytes")),
            s("snapshot"), s("state"), n("files"), n("bytes"), s("index_digest"), n("next_page"), n("received_files"), n("received_bytes"), n("sealed") == 1L)
    }
    @Synchronized internal fun state(id: String, state: String) {
        check(db.update("jobs", ContentValues().apply { put("state", state) }, "id=?", arrayOf(id)) == 1)
    }
    @Synchronized internal fun ready(id: String, snapshot: String, files: Long, bytes: Long, index: String) {
        val job = requireNotNull(job(id))
        require(files > 0 && bytes <= job.scope.maxBytes)
        if (job.snapshot.isNotEmpty()) {
            require(job.snapshot == snapshot && job.files == files && job.bytes == bytes && job.indexDigest == index) { "初始化快照发生变化" }
            return
        }
        db.update("jobs", ContentValues().apply {
            put("snapshot", snapshot); put("files", files); put("bytes", bytes); put("index_digest", index); put("state", "indexing")
        }, "id=?", arrayOf(id))
    }
    @Synchronized internal fun page(id: String, sequence: Long, entries: List<BootstrapProtocol.Entry>, more: Boolean) {
        val job = requireNotNull(job(id))
        val pageDigest = BootstrapFiles.digest((entries.joinToString("\n") { it.canonical() } + "\n$more").toByteArray())
        if (sequence < job.nextPage) {
            db.rawQuery("SELECT digest FROM pages WHERE job=? AND sequence=?", arrayOf(id, sequence.toString())).use {
                require(it.moveToFirst() && it.getString(0) == pageDigest) { "初始化页重放不一致" }
            }
            return
        }
        require(!job.sealed && sequence == job.nextPage && entries.size in 1..32)
        val pageStorage = entries.sumOf { it.canonical().toByteArray(Charsets.UTF_8).size.toLong() * 8 + 16384 }
        require(privateRoot.usableSpace - job.scope.reserveBytes - job.bytes * 2 > pageStorage) { "初始化索引与独立导入空间不足" }
        var count = job.receivedFiles; var bytes = job.receivedBytes
        var previous = if (count == 0L) "" else BootstrapProtocol.key(requireNotNull(entry(id, count - 1)).path)
        db.beginTransaction()
        try {
            entries.forEach { e ->
                require(e.id == count && e.category in job.scope.categories && e.size <= job.scope.maxFileBytes)
                val key = BootstrapProtocol.key(e.path)
                require(previous.isEmpty() || BootstrapProtocol.compare(previous, key) < 0) { "初始化条目重复或乱序" }
                require(e.size <= job.bytes - bytes && count < job.files) { "初始化内容超过声明或预算" }
                reservePath(id, e.path)
                db.insertOrThrow("entries", null, ContentValues().apply {
                    put("job", id); put("ordinal", e.id); put("path", e.path); put("canonical", e.canonical())
                })
                bytes += e.size; count++; previous = key
            }
            if (!more) require(count == job.files && bytes == job.bytes) { "初始化清单不完整" }
            else require(count < job.files) { "初始化清单尾页标记无效" }
            db.insertOrThrow("pages", null, ContentValues().apply { put("job", id); put("sequence", sequence); put("digest", pageDigest) })
            db.update("jobs", ContentValues().apply {
                put("next_page", sequence + 1); put("received_files", count); put("received_bytes", bytes); put("sealed", if (more) 0 else 1)
            }, "id=?", arrayOf(id))
            if (!more) require(indexDigest(id) == job.indexDigest) { "初始化索引摘要不匹配" }
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
    }
    private fun reservePath(job: String, path: String) {
        val components = path.split('/')
        for (i in components.indices) {
            val original = components.take(i + 1).joinToString("/")
            val key = BootstrapFiles.collisionKey(original); val isFile = i == components.lastIndex
            val exists = db.rawQuery("SELECT original,file FROM paths WHERE job=? AND folded=?", arrayOf(job, key)).use {
                if (!it.moveToFirst()) false else {
                    require(!isFile && it.getInt(1) == 0 && it.getString(0) == original) { "初始化文件或目录路径冲突" }; true
                }
            }
            if (!exists) db.insertOrThrow("paths", null, ContentValues().apply {
                put("job", job); put("folded", key); put("original", original); put("file", if (isFile) 1 else 0)
            })
        }
    }
    private fun indexDigest(id: String): String {
        val digest = MessageDigest.getInstance("SHA-256")
        db.rawQuery("SELECT canonical FROM entries WHERE job=? ORDER BY ordinal", arrayOf(id)).use {
            while (it.moveToNext()) digest.update((it.getString(0) + "\n").toByteArray(Charsets.UTF_8))
        }
        return BootstrapProtocol.hex(digest)
    }
    @Synchronized internal fun entry(id: String, ordinal: Long): BootstrapProtocol.Entry? =
        db.rawQuery("SELECT canonical FROM entries WHERE job=? AND ordinal=?", arrayOf(id, ordinal.toString())).use {
            if (it.moveToFirst()) BootstrapProtocol.entry(JSONObject(it.getString(0))) else null
        }
    @Synchronized internal fun verified(id: String, ordinal: Long): Boolean =
        db.rawQuery("SELECT verified FROM entries WHERE job=? AND ordinal=?", arrayOf(id, ordinal.toString())).use { it.moveToFirst() && it.getInt(0) == 1 }
    @Synchronized internal fun markVerified(id: String, ordinal: Long) {
        check(db.update("entries", ContentValues().apply { put("verified", 1) }, "job=? AND ordinal=?", arrayOf(id, ordinal.toString())) == 1)
    }
    @Synchronized internal fun content(id: String, ordinal: Long, partial: Boolean = false): File {
        val job = requireNotNull(job(id))
        val directory = File(root, BootstrapFiles.isolatedJobName(job.scope.peer, id))
        require(directory.mkdirs() || directory.isDirectory)
        return BootstrapFiles.child(directory, "$ordinal.${if (partial) "partial" else "blob"}")
    }
    @Synchronized internal fun finish(id: String, checkCancelled: () -> Unit = {}) {
        db.beginTransaction()
        try {
            checkCancelled()
            val job = requireNotNull(job(id)); require(job.sealed && indexDigest(id) == job.indexDigest)
            db.rawQuery("SELECT COUNT(*) FROM entries WHERE job=? AND verified=1", arrayOf(id)).use {
                require(it.moveToFirst() && it.getLong(0) == job.files) { "初始化文件尚未全部校验" }
            }
            state(id, "ready_for_import")
            // An observed cancellation rolls back readiness even if the later
            // attempt to persist a cancelled state also fails. Once this check
            // passes and the transaction commits, completion wins late cancels.
            checkCancelled()
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
    }
    // A thrown commit/return does not prove rollback. Never use the writer's
    // potentially uncommitted view, and never create or repair a database here.
    @Synchronized internal fun completion(id: String, expected: Job): BootstrapCompletionState = try {
        if (openedDatabase?.let { it.isOpen && it.inTransaction() } == true) BootstrapCompletionState.UNKNOWN else
            SQLiteDatabase.openDatabase(databasePath.path, null, SQLiteDatabase.OPEN_READONLY,
                DatabaseErrorHandler { }).use { reader ->
                val observed = readJob(reader, id) ?: return@use BootstrapCompletionState.UNKNOWN
                if (observed.copy(state = expected.state) != expected) return@use BootstrapCompletionState.UNKNOWN
                if (observed.state != "ready_for_import") return@use BootstrapCompletionState.NOT_READY
                val digest = MessageDigest.getInstance("SHA-256")
                var files = 0L; var bytes = 0L
                reader.rawQuery("SELECT canonical,verified FROM entries WHERE job=? ORDER BY ordinal", arrayOf(id)).use { cursor ->
                    while (cursor.moveToNext()) {
                        check(cursor.getInt(1) == 1) { "unverified completion readback" }
                        val canonical = cursor.getString(0)
                        val entry = BootstrapProtocol.entry(JSONObject(canonical))
                        check(entry.id == files && entry.size <= observed.bytes - bytes) { "invalid completion readback totals" }
                        digest.update((canonical + "\n").toByteArray(Charsets.UTF_8))
                        files++; bytes += entry.size
                    }
                }
                if (files != observed.files || bytes != observed.bytes || BootstrapProtocol.hex(digest) != observed.indexDigest ||
                    readJob(reader, id) != observed) BootstrapCompletionState.UNKNOWN else BootstrapCompletionState.READY
            }
    } catch (_: Exception) { BootstrapCompletionState.UNKNOWN }
    // The caller owns a new private directory. Existing destinations are never reused.
    // Rehash on handoff, not merely when the network transfer ends.
    @Synchronized fun materializeVerified(jobId: String, destination: File, checkCancelled: () -> Unit = {}): File {
        val job = requireNotNull(job(jobId))
        require(job.state == "ready_for_import" && job.sealed) { "初始化尚未完整核验" }
        require(destination.canonicalPath.startsWith(privateRoot.canonicalPath + File.separator)) { "导入目标必须在应用私有目录" }
        require(privateRoot.usableSpace - job.scope.reserveBytes >= job.bytes) { "独立导入剩余空间不足" }
        require(!destination.exists() && destination.mkdirs()) { "导入目标必须为全新目录" }
        require(indexDigest(jobId) == job.indexDigest)
        var count = 0L
        db.rawQuery("SELECT canonical,verified FROM entries WHERE job=? ORDER BY ordinal", arrayOf(jobId)).use { c ->
            while (c.moveToNext()) {
                checkCancelled()
                require(c.getInt(1) == 1)
                val e = BootstrapProtocol.entry(JSONObject(c.getString(0)))
                val source = content(jobId, e.id)
                require(source.length() == e.size && BootstrapFiles.hash(source, checkCancelled) == e.digest) { "已收文件发生变化" }
                BootstrapFiles.copyNew(source, destination, e.path, checkCancelled)
                val target = BootstrapFiles.child(destination, e.path)
                require(target.length() == e.size && BootstrapFiles.hash(target, checkCancelled) == e.digest)
                count++
            }
        }
        require(count == job.files)
        return destination
    }
    @Synchronized fun verifiedDescriptor(jobId: String, check: () -> Unit = {}): BootstrapVerifiedJob {
        val job = requireNotNull(job(jobId))
        require(job.state == "ready_for_import" && job.sealed && job.snapshot.isNotEmpty()) { "初始化尚未完整核验" }
        val categories = job.scope.categories.associateWith { longArrayOf(0, 0) }.toMutableMap()
        val digest = MessageDigest.getInstance("SHA-256")
        var count = 0L; var bytes = 0L
        db.rawQuery("SELECT canonical,verified FROM entries WHERE job=? ORDER BY ordinal", arrayOf(jobId)).use { cursor ->
            while (cursor.moveToNext()) {
                check(); require(cursor.getInt(1) == 1)
                val canonical = cursor.getString(0)
                val entry = BootstrapProtocol.entry(JSONObject(canonical))
                require(entry.id == count && entry.size <= job.bytes - bytes)
                val category = requireNotNull(categories[entry.category])
                category[0]++; category[1] += entry.size
                digest.update((canonical + "\n").toByteArray(Charsets.UTF_8)); count++; bytes += entry.size
            }
        }
        require(count == job.files && bytes == job.bytes && BootstrapProtocol.hex(digest) == job.indexDigest)
        return BootstrapVerifiedJob(jobId, job.scope.peer, job.scope.mapping, job.scope.root, job.snapshot,
            job.scope.digest(), job.indexDigest, count, bytes,
            categories.toSortedMap().map { BootstrapCategorySummary(it.key, it.value[0], it.value[1]) })
    }

    @Synchronized fun verifyMaterialized(jobId: String, directory: File, generatedDependencies: Boolean = false, check: () -> Unit = {}) {
        verifiedDescriptor(jobId, check)
        verifyProjection(jobId, directory, "", generatedDependencies, check)
    }

    @Synchronized fun verifyData(jobId: String, directory: File, check: () -> Unit = {}) {
        verifiedDescriptor(jobId, check)
        verifyProjection(jobId, directory, "data/", false, check)
    }

    private fun verifyProjection(jobId: String, directory: File, prefix: String, generatedDependencies: Boolean, check: () -> Unit) {
        require(directory.isDirectory && !Files.isSymbolicLink(directory.toPath()))
        var expectedCount = 0L
        db.rawQuery("SELECT canonical FROM entries WHERE job=? ORDER BY ordinal", arrayOf(jobId)).use { cursor ->
            while (cursor.moveToNext()) {
                check()
                val entry = BootstrapProtocol.entry(JSONObject(cursor.getString(0)))
                val relative = if (prefix.isEmpty()) entry.path else bootstrapDataRelative(entry.path) ?: continue
                val target = BootstrapFiles.child(directory, relative)
                require(target.length() == entry.size && BootstrapFiles.hash(target, check) == entry.digest) { "独立导入副本与已核验快照不符" }
                expectedCount++
            }
        }
        var actualCount = 0L
        Files.walkFileTree(directory.toPath(), object : java.nio.file.SimpleFileVisitor<java.nio.file.Path>() {
            override fun preVisitDirectory(path: java.nio.file.Path, attributes: java.nio.file.attribute.BasicFileAttributes): java.nio.file.FileVisitResult {
                check()
                if (generatedDependencies && path != directory.toPath() && directory.toPath().relativize(path).toString() == "node_modules")
                    return java.nio.file.FileVisitResult.SKIP_SUBTREE
                return java.nio.file.FileVisitResult.CONTINUE
            }
            override fun visitFile(path: java.nio.file.Path, attributes: java.nio.file.attribute.BasicFileAttributes): java.nio.file.FileVisitResult {
                check(); require(attributes.isRegularFile && !attributes.isSymbolicLink) { "独立导入包含非普通文件" }
                val relative = directory.toPath().relativize(path).toString().replace(File.separatorChar, '/')
                if (generatedDependencies && relative == ".stsync-dependencies-ready") return java.nio.file.FileVisitResult.CONTINUE
                actualCount++; require(actualCount <= expectedCount) { "独立导入包含未经核验的附加文件" }
                return java.nio.file.FileVisitResult.CONTINUE
            }
        })
        require(actualCount == expectedCount)
    }

    @Synchronized fun materializeData(jobId: String, destination: File, check: () -> Unit = {}): File {
        verifiedDescriptor(jobId, check)
        val job = requireNotNull(job(jobId))
        require(destination.canonicalPath.startsWith(privateRoot.canonicalPath + File.separator))
        require(!destination.exists() && destination.mkdirs()) { "资料导入目标必须为全新目录" }
        db.rawQuery("SELECT canonical FROM entries WHERE job=? ORDER BY ordinal", arrayOf(jobId)).use { cursor ->
            while (cursor.moveToNext()) {
                check()
                val entry = BootstrapProtocol.entry(JSONObject(cursor.getString(0)))
                val relative = bootstrapDataRelative(entry.path) ?: continue
                require(privateRoot.usableSpace - job.scope.reserveBytes > entry.size) { "独立资料副本空间不足" }
                val blob = content(jobId, entry.id)
                require(blob.length() == entry.size && BootstrapFiles.hash(blob, check) == entry.digest)
                BootstrapFiles.copyNew(blob, destination, relative, check)
            }
        }
        verifyProjection(jobId, destination, "data/", false, check)
        return destination
    }

}
