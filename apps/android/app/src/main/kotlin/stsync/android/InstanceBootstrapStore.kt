package stsync.android

import android.content.ContentValues
import android.content.Context
import android.database.DatabaseErrorHandler
import android.database.Cursor
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteDatabaseCorruptException
import android.database.sqlite.SQLiteOpenHelper
import java.io.File
import java.security.MessageDigest
import java.util.UUID
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.NoSuchFileException
import java.nio.file.StandardOpenOption
import java.util.Collections
import java.nio.file.attribute.BasicFileAttributes
import org.json.JSONArray
import org.json.JSONObject

// A bounded cursor, one page, and one file buffer are the only in-memory indexes.
class InstanceBootstrapStore internal constructor(context: Context,
    private val databaseCloser: (SQLiteDatabase) -> Unit) : AutoCloseable {
    constructor(context: Context) : this(context, { it.close() })
    private companion object {
        // Serialize creation/migration by this process. SQLite still owns the
        // cross-process transaction lock and callbacks recheck its actual version.
        val openLock = Any()
    }
    @Volatile private var handleCloseUncertain = false
    private var writerCloseAttempted = false
    @Synchronized override fun close() {
        // SQLiteOpenHelper returns its own database reference, not an additional
        // Store reference. Close that handle through this single path only.
        // A repeated close must never consume a borrower's retained reference.
        openedDatabase?.let { database ->
            if (!writerCloseAttempted) {
                try { closeDatabase(database) } catch (_: Throwable) { handleCloseUncertain = true }
            }
        }
        check(!handleCloseUncertain) { "初始化数据库句柄关闭结果未知，不能确认关闭完成" }
    }
    private fun closeDatabase(database: SQLiteDatabase) {
        // Only the current writer can be revisited by Store.close. Temporary
        // handles have a single lexical close path and need no retained history.
        if (database === openedDatabase) {
            if (writerCloseAttempted) {
                check(!handleCloseUncertain) { "初始化数据库句柄关闭结果未知，不能确认关闭完成" }
                return
            }
            // A thrown close may already have decremented the reference count.
            writerCloseAttempted = true
        }
        try {
            databaseCloser(database)
            check(!database.isOpen) { "初始化数据库句柄未完全关闭" }
        } catch (error: Throwable) {
            handleCloseUncertain = true
            throw error
        }
    }
    private fun closeDatabaseAfterFailure(database: SQLiteDatabase, failure: Throwable) {
        try { closeDatabase(database) } catch (closeFailure: Throwable) {
            if (closeFailure !== failure) failure.addSuppressed(closeFailure)
        }
    }
    private inline fun <T> SQLiteDatabase.useOwned(action: (SQLiteDatabase) -> T): T {
        var failure: Throwable? = null
        try { return action(this) } catch (error: Throwable) {
            failure = error
            throw error
        } finally {
            val original = failure
            if (original == null) closeDatabase(this) else closeDatabaseAfterFailure(this, original)
        }
    }
    private val privateRoot = context.filesDir
    private val root = File(privateRoot, "instance-bootstrap")
    private val databasePath = context.getDatabasePath("instance-bootstrap.db")
    @Volatile private var rejectedDatabase = false
    private val preservingErrorHandler = DatabaseErrorHandler {
        rejectedDatabase = true
        // Throwing also prevents SQLiteDatabase.open() from retrying after its
        // corruption callback. Never delegate to DefaultDatabaseErrorHandler.
        throw SQLiteDatabaseCorruptException("初始化数据库损坏，已停止操作并禁止自动重建")
    }
    private var newDatabaseExpected = false
    private val helper = object : SQLiteOpenHelper(context, "instance-bootstrap.db", null, 3, preservingErrorHandler) {
        override fun onCreate(db: SQLiteDatabase) {
            if (db.version == 3) { validateSchema(db, 3); return }
            require(newDatabaseExpected && db.version == 0) { "初始化数据库缺失或版本发生变化" }
            db.rawQuery("SELECT COUNT(*) FROM sqlite_master WHERE name NOT LIKE 'sqlite_%' AND name!='android_metadata'", null).use {
                check(it.moveToFirst() && it.getLong(0) == 0L) { "初始化数据库不是空白新库" }
            }
            db.execSQL("CREATE TABLE jobs (id TEXT PRIMARY KEY, scope TEXT NOT NULL, snapshot TEXT NOT NULL DEFAULT '', state TEXT NOT NULL, files INTEGER NOT NULL DEFAULT 0, bytes INTEGER NOT NULL DEFAULT 0, index_digest TEXT NOT NULL DEFAULT '', next_page INTEGER NOT NULL DEFAULT 0, received_files INTEGER NOT NULL DEFAULT 0, received_bytes INTEGER NOT NULL DEFAULT 0, sealed INTEGER NOT NULL DEFAULT 0, completion_attempt TEXT NOT NULL DEFAULT '', total_entries INTEGER NOT NULL DEFAULT 0, total_directories INTEGER NOT NULL DEFAULT 0)")
            db.execSQL("CREATE TABLE entries (job TEXT NOT NULL, ordinal INTEGER NOT NULL, path TEXT NOT NULL, canonical TEXT NOT NULL, verified INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(job,ordinal), UNIQUE(job,path))")
            db.execSQL("CREATE TABLE paths (job TEXT NOT NULL, folded TEXT NOT NULL, original TEXT NOT NULL, file INTEGER NOT NULL, PRIMARY KEY(job,folded))")
            db.execSQL("CREATE TABLE pages (job TEXT NOT NULL, sequence INTEGER NOT NULL, digest TEXT NOT NULL, PRIMARY KEY(job,sequence))")
            createPermits(db)
        }
        override fun onUpgrade(db: SQLiteDatabase, old: Int, new: Int) {
            require(old in 1..2 && new == 3) { "unsupported bootstrap schema migration" }
            if (db.version == 3) { validateSchema(db, 3); return }
            require(db.version == old) { "初始化数据库版本发生变化" }
            validateSchema(db, old)
            if (old == 1) {
                db.execSQL("ALTER TABLE jobs ADD COLUMN completion_attempt TEXT NOT NULL DEFAULT ''")
                createPermits(db)
            }
            db.execSQL("ALTER TABLE jobs ADD COLUMN total_entries INTEGER NOT NULL DEFAULT 0")
            db.execSQL("ALTER TABLE jobs ADD COLUMN total_directories INTEGER NOT NULL DEFAULT 0")
            db.execSQL("UPDATE jobs SET total_entries=files")
        }
    }

    private fun createPermits(database: SQLiteDatabase) {
        database.execSQL("CREATE TABLE completion_permits (job TEXT PRIMARY KEY, attempt TEXT NOT NULL, version INTEGER NOT NULL, binding TEXT NOT NULL)")
    }
    private var openedDatabase: SQLiteDatabase? = null
    private var uncertainWriter = false
    private var writerOpenFailed = false
    private val db get(): SQLiteDatabase {
        check(!handleCloseUncertain) { "初始化数据库句柄关闭结果未知，不能继续操作" }
        check(!uncertainWriter && !writerOpenFailed) { "初始化数据库写入结果未知，请重新打开作业" }
        check(!rejectedDatabase) { "初始化数据库已停止操作，请单独核对原文件" }
        // Never take the process-wide open lock from an existing transaction.
        // Another Store may hold it while waiting to read that transaction.
        openedDatabase?.takeIf { it.isOpen }?.let { return it }
        return synchronized(openLock) {
            var helperOpenInFlight = false
            try {
                newDatabaseExpected = preflightWriter()
                if (newDatabaseExpected) {
                    // The helper may fail after Context opened a handle but
                    // before returning it. No owned handle was registered then,
                    // so this Store cannot confirm that helper cleanup finished.
                    helperOpenInFlight = true
                    val database = helper.writableDatabase
                    openedDatabase = database
                    writerCloseAttempted = false
                    helperOpenInFlight = false
                    database
                } else openExistingWriter().also { openedDatabase = it; writerCloseAttempted = false }
            } catch (error: Throwable) {
                if (helperOpenInFlight) handleCloseUncertain = true
                writerOpenFailed = true
                throw error
            }
        }
    }
    private fun endTransaction(database: SQLiteDatabase) {
        try { database.endTransaction() } catch (error: Exception) {
            uncertainWriter = true
            throw error
        }
    }
    // receivedFiles is the legacy column name; in v2 it counts all indexed entries.
    internal data class Job(val scope: BootstrapProtocol.Scope, val snapshot: String, val state: String,
        val files: Long, val bytes: Long, val indexDigest: String, val nextPage: Long,
        val receivedFiles: Long, val receivedBytes: Long, val sealed: Boolean, val completionAttempt: String = "",
        val entries: Long = files, val directories: Long = 0, val browserState: BootstrapProtocol.BrowserState? = null)

    data class Summary(val jobId: String, val peerId: String, val mappingId: String, val rootId: String,
        val sourceRelative: String, val categories: Set<String>, val state: String, val totalFiles: Long, val totalBytes: Long)

    enum class SummaryReadFailure { MISSING, LEGACY, CORRUPT_OR_UNREADABLE }
    class SummaryReadException(val reason: SummaryReadFailure) : IllegalStateException(when (reason) {
        SummaryReadFailure.MISSING -> "初始化记录不存在，无法核对。"
        SummaryReadFailure.LEGACY -> "初始化记录为旧版本，需要单独处理后再核对。"
        SummaryReadFailure.CORRUPT_OR_UNREADABLE -> "初始化记录损坏、不可读或不一致，无法核对。"
    })

    // Status inspection must not open the writable helper: opening it can
    // create or migrate even though corruption handlers no longer delete files.
    // Errors expose only a controlled reason, never raw database paths or details.
    @Synchronized fun readRecentJobsPreserving(limit: Int = 16): List<Summary> {
        require(limit in 1..64)
        try {
            return reader().useOwned { database ->
                when (database.version) {
                    1 -> throw SummaryReadException(SummaryReadFailure.LEGACY)
                    2, 3 -> Unit
                    else -> throw SummaryReadException(SummaryReadFailure.CORRUPT_OR_UNREADABLE)
                }
                // Validate the expected schema even when there are no jobs. An
                // empty or partially recreated database is not proof of no work.
                validateSchema(database, database.version)
                val result = ArrayList<Summary>()
                database.rawQuery("SELECT id FROM jobs ORDER BY rowid DESC LIMIT ?", arrayOf(limit.toString())).use { cursor ->
                    while (cursor.moveToNext()) {
                        val id = cursor.getString(0)
                        val job = requireNotNull(readJob(database, id))
                        require(job.scope.job == id && job.files >= 0 && job.bytes >= 0)
                        require(job.state in setOf("preparing", "indexing", "interrupted", "cancelled", "failed", "completion_pending", "ready_for_import"))
                        if (job.state == "ready_for_import") {
                            permitted(database, id, job)
                            validateComplete(database, id, job)
                        } else if (job.state == "completion_pending") {
                            attempt(job.completionAttempt)
                            validateComplete(database, id, job)
                        } else require(job.completionAttempt.isEmpty())
                        require(readJob(database, id) == job)
                        result += Summary(id, job.scope.peer, job.scope.mapping, job.scope.root,
                            job.scope.sourceRelative, job.scope.categories, job.state, job.files, job.bytes)
                    }
                }
                result
            }
        } catch (error: SummaryReadException) {
            throw error
        } catch (_: NoSuchFileException) {
            throw SummaryReadException(SummaryReadFailure.MISSING)
        } catch (_: Exception) {
            throw SummaryReadException(SummaryReadFailure.CORRUPT_OR_UNREADABLE)
        }
    }

    // Recovery only observes committed evidence. It never opens the helper,
    // upgrades legacy rows, or manufactures a new completion attempt/permit.
    internal data class RecoveryRecord(val job: Job, val permitted: Boolean)

    @Synchronized internal fun inspectRecovery(id: String): RecoveryRecord = reader().useOwned { database ->
        val record = readRecoveryBinding(database, id)
        validateRecoveryIndex(database, id, record.job)
        require(readRecoveryBinding(database, id) == record) { "初始化恢复绑定发生变化" }
        record
    }

    @Synchronized internal fun verifyRecoveryFiles(expected: RecoveryRecord, check: () -> Unit = {}) {
        check()
        reader().useOwned { database ->
            val id = expected.job.scope.job
            require(readRecoveryBinding(database, id) == expected) { "初始化恢复绑定发生变化" }
            validateRecoveryIndex(database, id, expected.job, check) { entry ->
                val source = File(File(root, BootstrapFiles.isolatedJobName(expected.job.scope.peer, id)), "${entry.id}.blob")
                verifyRecoveryFile(source, entry, check)
            }
            check()
            require(readRecoveryBinding(database, id) == expected) { "初始化恢复绑定发生变化" }
        }
    }

    private fun readRecoveryBinding(database: SQLiteDatabase, id: String): RecoveryRecord {
        require(database.version in 2..3) { "旧版或未知初始化记录不能恢复授权" }
        BootstrapProtocol.id(id)
        val job = database.rawQuery("SELECT * FROM jobs WHERE id=?", arrayOf(id)).use { cursor ->
            require(cursor.moveToFirst()) { "初始化记录不存在" }
            fun text(name: String): String {
                val column = cursor.getColumnIndexOrThrow(name)
                require(cursor.getType(column) == Cursor.FIELD_TYPE_STRING)
                return cursor.getString(column)
            }
            fun number(name: String): Long {
                val column = cursor.getColumnIndexOrThrow(name)
                require(cursor.getType(column) == Cursor.FIELD_TYPE_INTEGER)
                return cursor.getLong(column)
            }
            require(text("id") == id)
            val encoded = JSONObject(text("scope"))
            val protocolVersion = scopeVersion(encoded)
            val treePolicy = encoded.optString("tree_policy", "")
            BootstrapProtocol.validateVersion(protocolVersion, treePolicy)
            require(encoded.length() == (if (protocolVersion == 1) 9 else 11) + (if (encoded.has("browser_state")) 1 else 0))
            val browserState = BootstrapProtocol.browserState(encoded, protocolVersion, id)
            val categories = encoded.getJSONArray("categories")
            require(categories.length() in 1..BootstrapProtocol.categories.size)
            val values = (0 until categories.length()).map { index ->
                (categories.get(index) as? String) ?: error("初始化类别无效")
            }
            require(values.isNotEmpty() && values.size <= BootstrapProtocol.categories.size &&
                values.size == values.toSet().size && "source" in values && values.all { it in BootstrapProtocol.categories })
            val scope = BootstrapProtocol.Scope(
                BootstrapProtocol.id(BootstrapProtocol.string(encoded, "peer")),
                BootstrapProtocol.id(BootstrapProtocol.string(encoded, "job")),
                BootstrapProtocol.id(BootstrapProtocol.string(encoded, "mapping")),
                BootstrapProtocol.id(BootstrapProtocol.string(encoded, "root")),
                BootstrapProtocol.string(encoded, "source").also { if (it.isNotEmpty()) { if (protocolVersion == 2) BootstrapProtocol.pathV2(it) else BootstrapProtocol.path(it) } },
                Collections.unmodifiableSet(values.toSet()), BootstrapProtocol.decimal(encoded, "max_bytes"),
                BootstrapProtocol.decimal(encoded, "max_file_bytes"), BootstrapProtocol.decimal(encoded, "reserve_bytes"), protocolVersion, treePolicy)
            require(scope.job == id && scope.maxBytes > 0 && scope.maxFileBytes in 1..scope.maxBytes && scope.reserveBytes > 0)
            require(number("sealed") == 1L)
            val result = Job(scope, BootstrapProtocol.id(text("snapshot")), text("state"), number("files"), number("bytes"),
                BootstrapProtocol.digest(text("index_digest")), number("next_page"), number("received_files"),
                number("received_bytes"), true, text("completion_attempt"),
                if (database.version >= 3) number("total_entries") else number("files"),
                if (database.version >= 3) number("total_directories") else 0, browserState)
            require(result.entries > 0 && result.files >= 0 && result.bytes in 0..scope.maxBytes && result.nextPage in 1..result.entries &&
                result.receivedFiles == result.entries && result.receivedBytes == result.bytes)
            require(result.entries >= result.files && result.entries - result.files == result.directories &&
                (scope.version == 2 || result.directories == 0L))
            attempt(result.completionAttempt)
            require(!cursor.moveToNext())
            result
        }
        val permitted = when (job.state) {
            "completion_pending" -> false
            "ready_for_import" -> true
            else -> error("初始化记录不是可复核的完成候选")
        }
        database.rawQuery("SELECT attempt,version,binding FROM completion_permits WHERE job=?", arrayOf(id)).use { cursor ->
            if (!permitted) require(!cursor.moveToFirst()) { "初始化完成候选包含不一致的许可" }
            else {
                require(cursor.moveToFirst() && cursor.getType(0) == Cursor.FIELD_TYPE_STRING &&
                    cursor.getString(0) == job.completionAttempt && cursor.getType(1) == Cursor.FIELD_TYPE_INTEGER &&
                    cursor.getLong(1) == 1L && cursor.getType(2) == Cursor.FIELD_TYPE_STRING && cursor.getString(2) == binding(job)) {
                    "初始化尚未取得本次完成的导入许可"
                }
                require(!cursor.moveToNext())
            }
        }
        return RecoveryRecord(job, permitted)
    }

    private fun validateRecoveryIndex(database: SQLiteDatabase, id: String, job: Job,
        check: () -> Unit = {}, audit: (BootstrapProtocol.Entry) -> Unit = {}) {
        val digest = MessageDigest.getInstance("SHA-256")
        var count = 0L; var bytes = 0L; var previous = ""; var directories = 0L
        database.rawQuery("SELECT ordinal,path,canonical,verified FROM entries WHERE job=? ORDER BY ordinal", arrayOf(id)).use { cursor ->
            while (cursor.moveToNext()) {
                check()
                require(count < job.entries && cursor.getType(0) == Cursor.FIELD_TYPE_INTEGER && cursor.getLong(0) == count &&
                    cursor.getType(1) == Cursor.FIELD_TYPE_STRING && cursor.getType(2) == Cursor.FIELD_TYPE_STRING &&
                    cursor.getType(3) == Cursor.FIELD_TYPE_INTEGER && cursor.getLong(3) == 1L)
                val canonical = cursor.getString(2)
                val entry = BootstrapProtocol.entry(JSONObject(canonical), job.scope.version)
                require(entry.id == count && entry.path == cursor.getString(1) && entry.canonical(job.scope.version) == canonical &&
                    entry.category in job.scope.categories && entry.size <= job.scope.maxFileBytes && entry.size <= job.bytes - bytes)
                val key = BootstrapProtocol.key(entry.path)
                require(previous.isEmpty() || BootstrapProtocol.compare(previous, key) < 0)
                // Recheck the collision index without loading all paths in memory.
                val components = entry.path.split('/')
                for (index in components.indices) {
                    val original = components.take(index + 1).joinToString("/")
                    database.rawQuery("SELECT original,file FROM paths WHERE job=? AND folded=?",
                        arrayOf(id, BootstrapFiles.collisionKey(original))).use { path ->
                        require(path.moveToFirst() && path.getType(0) == Cursor.FIELD_TYPE_STRING && path.getString(0) == original &&
                            path.getType(1) == Cursor.FIELD_TYPE_INTEGER && path.getLong(1) == (if (entry.kind == "file" && index == components.lastIndex) 1L else 0L))
                        require(!path.moveToNext())
                    }
                }
                if (entry.kind == "file") audit(entry)
                digest.update((canonical + "\n").toByteArray(Charsets.UTF_8))
                count++; if (entry.kind == "directory") directories++; bytes += entry.size; previous = key
            }
        }
        require(count == job.entries && bytes == job.bytes && BootstrapProtocol.hex(digest) == job.indexDigest)
        require(directories == job.directories && count - directories == job.files)
        var pages = 0L
        database.rawQuery("SELECT sequence,digest FROM pages WHERE job=? ORDER BY sequence", arrayOf(id)).use { cursor ->
            while (cursor.moveToNext()) {
                check()
                require(pages < job.nextPage && cursor.getType(0) == Cursor.FIELD_TYPE_INTEGER && cursor.getLong(0) == pages &&
                    cursor.getType(1) == Cursor.FIELD_TYPE_STRING)
                BootstrapProtocol.digest(cursor.getString(1)); pages++
            }
        }
        require(pages == job.nextPage)
    }

    private fun recoveryFileAttributes(file: File): BasicFileAttributes {
        val path = file.toPath().toAbsolutePath().normalize()
        val boundary = privateRoot.toPath().toAbsolutePath().normalize()
        require(path.startsWith(boundary) && path != boundary)
        // Context owns the root location: platform aliases above filesDir are
        // trusted, while filesDir itself and every descendant must not be links.
        // This is not a same-UID adversary or atomic parent-replacement defense.
        var parent = requireNotNull(path.parent)
        while (true) {
            val attributes = Files.readAttributes(parent, BasicFileAttributes::class.java, LinkOption.NOFOLLOW_LINKS)
            require(attributes.isDirectory && !attributes.isSymbolicLink) { "初始化暂存父路径不是普通目录" }
            if (parent == boundary) break
            parent = requireNotNull(parent.parent)
        }
        return Files.readAttributes(path, BasicFileAttributes::class.java, LinkOption.NOFOLLOW_LINKS).also {
            require(it.isRegularFile && !it.isSymbolicLink) { "初始化暂存内容不是普通文件" }
        }
    }

    private fun verifyRecoveryFile(source: File, entry: BootstrapProtocol.Entry, check: () -> Unit) {
        check()
        val before = recoveryFileAttributes(source)
        require(before.size() == entry.size) { "初始化暂存长度发生变化" }
        val digest = MessageDigest.getInstance("SHA-256")
        var bytes = 0L
        Files.newInputStream(source.toPath(), StandardOpenOption.READ, LinkOption.NOFOLLOW_LINKS).use { input ->
            val buffer = ByteArray(128 * 1024)
            while (true) {
                check()
                val count = input.read(buffer)
                if (count < 0) break
                require(count.toLong() <= entry.size - bytes) { "初始化暂存长度发生变化" }
                digest.update(buffer, 0, count); bytes += count
            }
        }
        check()
        val after = recoveryFileAttributes(source)
        require(bytes == entry.size && after.size() == before.size() && after.fileKey() == before.fileKey() &&
            after.lastModifiedTime() == before.lastModifiedTime() && BootstrapProtocol.hex(digest) == entry.digest) {
            "初始化暂存内容发生变化"
        }
    }

    // Bounded recovery picker; never materialize the file index for UI.
    @Synchronized fun recentJobs(limit: Int = 32): List<Summary> {
        require(limit in 1..64)
        val result = ArrayList<Summary>()
        db.rawQuery("SELECT id FROM jobs ORDER BY rowid DESC LIMIT ?", arrayOf(limit.toString())).use { cursor ->
            while (cursor.moveToNext()) {
                val job = requireNotNull(job(cursor.getString(0)))
                result += Summary(job.scope.job, job.scope.peer, job.scope.mapping, job.scope.root,
                    job.scope.sourceRelative, job.scope.categories,
                    if (job.state == "ready_for_import" && !authorized(job.scope.job, job.completionAttempt)) "completion_pending" else job.state,
                    job.files, job.bytes)
            }
        }
        return result
    }

    private fun scopeVersion(value: JSONObject): Int {
        if (!value.has("version")) { require(!value.has("tree_policy")); return 1 }
        return BootstrapProtocol.wireVersion(value).also { require(it == 2) }
    }
    @Synchronized internal fun create(scope: BootstrapProtocol.Scope) {
        BootstrapProtocol.validateVersion(scope.version, scope.treePolicy)
        require(job(scope.job) == null) { "初始化任务标识已存在" }
        val json = JSONObject().put("peer", scope.peer).put("job", scope.job).put("mapping", scope.mapping)
            .put("root", scope.root).put("source", scope.sourceRelative).put("categories", JSONArray(scope.categories.sorted()))
            .put("reserve_bytes", scope.reserveBytes.toString()).put("max_bytes", scope.maxBytes.toString()).put("max_file_bytes", scope.maxFileBytes.toString())
        if (scope.version == 2) json.put("version", 2).put("tree_policy", scope.treePolicy)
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
            BootstrapProtocol.decimal(j, "max_bytes"), BootstrapProtocol.decimal(j, "max_file_bytes"), BootstrapProtocol.decimal(j, "reserve_bytes"), scopeVersion(j), j.optString("tree_policy", "")),
            s("snapshot"), s("state"), n("files"), n("bytes"), s("index_digest"), n("next_page"), n("received_files"), n("received_bytes"), n("sealed") == 1L, s("completion_attempt"),
            if (database.version >= 3) n("total_entries") else n("files"),
            if (database.version >= 3) n("total_directories") else 0, BootstrapProtocol.browserState(j, scopeVersion(j), id))
    }
    private fun receiving(job: Job) {
        require(job.completionAttempt.isEmpty() && job.state !in setOf("completion_pending", "ready_for_import")) {
            "完成候选或已获许可的作业不可修改，请核对原作业"
        }
    }
    @Synchronized internal fun state(id: String, state: String) {
        require(state in setOf("interrupted", "cancelled", "failed"))
        check(db.update("jobs", ContentValues().apply { put("state", state) },
            "id=? AND completion_attempt='' AND state NOT IN ('completion_pending','ready_for_import')", arrayOf(id)) == 1)
    }
    @Synchronized internal fun ready(id: String, snapshot: String, files: Long, bytes: Long, index: String,
        entries: Long = files, directories: Long = 0, browserState: BootstrapProtocol.BrowserState? = null) {
        val job = requireNotNull(job(id)); receiving(job)
        require(entries > 0 && files >= 0 && directories >= 0 && entries >= files && entries - files == directories &&
            bytes in 0..job.scope.maxBytes && (job.scope.version == 2 || (entries == files && directories == 0L)))
        if (job.snapshot.isNotEmpty()) {
            require(job.snapshot == snapshot && job.files == files && job.bytes == bytes && job.indexDigest == index && job.entries == entries && job.directories == directories && job.browserState == browserState) { "初始化快照发生变化" }
            return
        }
        val scopeJson = db.rawQuery("SELECT scope FROM jobs WHERE id=?", arrayOf(id)).use { c -> require(c.moveToFirst()); JSONObject(c.getString(0)) }
        if (browserState != null) scopeJson.put("browser_state", browserState.json())
        require(BootstrapProtocol.browserState(scopeJson, job.scope.version, id) == browserState)
        check(db.update("jobs", ContentValues().apply {
            put("scope", scopeJson.toString())
            put("snapshot", snapshot); put("files", files); put("total_entries", entries); put("total_directories", directories); put("bytes", bytes); put("index_digest", index); put("state", "indexing")
        }, "id=? AND snapshot='' AND completion_attempt='' AND state NOT IN ('completion_pending','ready_for_import')", arrayOf(id)) == 1)
    }
    @Synchronized internal fun page(id: String, sequence: Long, entries: List<BootstrapProtocol.Entry>, more: Boolean) {
        val job = requireNotNull(job(id)); receiving(job)
        val pageDigest = BootstrapFiles.digest((entries.joinToString("\n") { it.canonical(job.scope.version) } + "\n$more").toByteArray())
        if (sequence < job.nextPage) {
            db.rawQuery("SELECT digest FROM pages WHERE job=? AND sequence=?", arrayOf(id, sequence.toString())).use {
                require(it.moveToFirst() && it.getString(0) == pageDigest) { "初始化页重放不一致" }
            }
            return
        }
        require(!job.sealed && sequence == job.nextPage && entries.size in 1..32)
        val pageStorage = entries.sumOf { it.canonical(job.scope.version).toByteArray(Charsets.UTF_8).size.toLong() * 8 + 16384 }
        require(privateRoot.usableSpace - job.scope.reserveBytes - job.bytes * 2 > pageStorage) { "初始化索引与独立导入空间不足" }
        var count = job.receivedFiles; var bytes = job.receivedBytes
        var previous = if (count == 0L) "" else BootstrapProtocol.key(requireNotNull(entry(id, count - 1)).path)
        val database = db
        database.beginTransaction()
        try {
            // Another Store may have advanced this job before the write lock.
            check(job(id) == job) { "初始化作业已被其他接收操作推进" }
            receiving(requireNotNull(job(id)))
            entries.forEach { e ->
                require(e.id == count && e.category in job.scope.categories && e.size <= job.scope.maxFileBytes)
                val key = BootstrapProtocol.key(e.path)
                require(previous.isEmpty() || BootstrapProtocol.compare(previous, key) < 0) { "初始化条目重复或乱序" }
                require(e.size <= job.bytes - bytes && count < job.entries) { "初始化内容超过声明或预算" }
                require(BootstrapProtocol.entry(e.json(job.scope.version), job.scope.version) == e)
                reservePath(id, e.path, e.kind == "file", job.scope.version)
                db.insertOrThrow("entries", null, ContentValues().apply {
                    put("job", id); put("ordinal", e.id); put("path", e.path); put("canonical", e.canonical(job.scope.version)); put("verified", if (e.kind == "directory") 1 else 0)
                })
                bytes += e.size; count++; previous = key
            }
            if (!more) require(count == job.entries && bytes == job.bytes) { "初始化清单不完整" }
            else require(count < job.entries) { "初始化清单尾页标记无效" }
            db.insertOrThrow("pages", null, ContentValues().apply { put("job", id); put("sequence", sequence); put("digest", pageDigest) })
            db.update("jobs", ContentValues().apply {
                put("next_page", sequence + 1); put("received_files", count); put("received_bytes", bytes); put("sealed", if (more) 0 else 1)
            }, "id=?", arrayOf(id))
            if (!more) require(indexDigest(id) == job.indexDigest) { "初始化索引摘要不匹配" }
            db.setTransactionSuccessful()
        } finally { endTransaction(database) }
    }
    private fun reservePath(job: String, path: String, leafIsFile: Boolean, version: Int) {
        val components = path.split('/')
        for (i in components.indices) {
            val original = components.take(i + 1).joinToString("/")
            val key = BootstrapFiles.collisionKey(original); val isFile = leafIsFile && i == components.lastIndex
            val exists = db.rawQuery("SELECT original,file FROM paths WHERE job=? AND folded=?", arrayOf(job, key)).use {
                if (!it.moveToFirst()) false else {
                    require(!isFile && it.getInt(1) == 0 && it.getString(0) == original) { "初始化文件或目录路径冲突" }; true
                }
            }
            require(version == 1 || i == components.lastIndex || exists) { "完整树缺少显式父目录" }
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
            if (it.moveToFirst()) BootstrapProtocol.entry(JSONObject(it.getString(0)), requireNotNull(job(id)).scope.version) else null
        }
    @Synchronized internal fun verified(id: String, ordinal: Long): Boolean =
        db.rawQuery("SELECT verified FROM entries WHERE job=? AND ordinal=?", arrayOf(id, ordinal.toString())).use { it.moveToFirst() && it.getInt(0) == 1 }
    @Synchronized internal fun markVerified(id: String, ordinal: Long) {
        check(db.update("entries", ContentValues().apply { put("verified", 1) },
            "job=? AND ordinal=? AND EXISTS (SELECT 1 FROM jobs WHERE id=? AND completion_attempt='' AND state NOT IN ('completion_pending','ready_for_import'))",
            arrayOf(id, ordinal.toString(), id)) == 1)
    }
    @Synchronized internal fun markVerifiedBatch(id: String, ordinals: List<Long>) {
        if (ordinals.isEmpty()) return
        val database = db
        database.beginTransaction()
        try {
            val values = ContentValues().apply { put("verified", 1) }
            for (ordinal in ordinals) {
                check(database.update("entries", values,
                    "job=? AND ordinal=? AND EXISTS (SELECT 1 FROM jobs WHERE id=? AND completion_attempt='' AND state NOT IN ('completion_pending','ready_for_import'))",
                    arrayOf(id, ordinal.toString(), id)) == 1)
            }
            database.setTransactionSuccessful()
        } finally {
            endTransaction(database)
        }
    }
    @Synchronized internal fun content(id: String, ordinal: Long, partial: Boolean = false): File {
        val job = requireNotNull(job(id))
        if (partial) receiving(job)
        val directory = File(root, BootstrapFiles.isolatedJobName(job.scope.peer, id))
        require(directory.mkdirs() || directory.isDirectory)
        NoMediaGuard.ensureInDirectory(root)
        return BootstrapFiles.child(directory, "$ordinal.${if (partial) "partial" else "blob"}")
    }
    private fun attempt(value: String) {
        require(UUID.fromString(value).toString() == value) { "初始化完成尝试标识无效" }
    }
    private fun validateComplete(database: SQLiteDatabase, id: String, job: Job) {
        BootstrapProtocol.validateVersion(job.scope.version, job.scope.treePolicy)
        require(job.entries >= job.files && job.entries - job.files == job.directories &&
            (job.scope.version == 2 || job.directories == 0L))
        require(job.scope.job == id && job.sealed && job.snapshot.isNotEmpty() && job.entries > 0 &&
            job.receivedFiles == job.entries && job.receivedBytes == job.bytes)
        val digest = MessageDigest.getInstance("SHA-256")
        var files = 0L; var bytes = 0L; var directories = 0L
        database.rawQuery("SELECT canonical,verified FROM entries WHERE job=? ORDER BY ordinal", arrayOf(id)).use { cursor ->
            while (cursor.moveToNext()) {
                require(cursor.getInt(1) == 1) { "初始化文件尚未全部校验" }
                val canonical = cursor.getString(0)
                val entry = BootstrapProtocol.entry(JSONObject(canonical), job.scope.version)
                require(entry.id == files && entry.category in job.scope.categories && entry.size <= job.bytes - bytes)
                digest.update((canonical + "\n").toByteArray(Charsets.UTF_8)); files++; if (entry.kind == "directory") directories++; bytes += entry.size
            }
        }
        require(files == job.entries && files - directories == job.files && directories == job.directories && bytes == job.bytes && BootstrapProtocol.hex(digest) == job.indexDigest)
    }
    private fun sameContent(observed: Job, expected: Job) =
        observed.copy(state = expected.state, completionAttempt = expected.completionAttempt) == expected
    private fun binding(job: Job): String = BootstrapFiles.digest(BootstrapProtocol.canonical(JSONObject()
        .put("version", 1).put("job", job.scope.job).put("attempt", job.completionAttempt)
        .put("peer", job.scope.peer).put("scope", job.scope.digest()).put("snapshot", job.snapshot)
        .put("index", job.indexDigest).put("files", job.files.toString()).put("bytes", job.bytes.toString())
        .put("max_bytes", job.scope.maxBytes.toString()).put("max_file_bytes", job.scope.maxFileBytes.toString())
        .put("reserve_bytes", job.scope.reserveBytes.toString()).put("next_page", job.nextPage.toString())
        .put("received_files", job.receivedFiles.toString()).put("received_bytes", job.receivedBytes.toString())
        .put("sealed", job.sealed).also { job.browserState?.let { state -> it.put("browser_state", state.json()) } }.also { if (job.scope.version == 2) it.put("entries", job.entries.toString()).put("directories", job.directories.toString()) }).toByteArray(Charsets.UTF_8))
    private fun validateSchema(database: SQLiteDatabase, version: Int) {
        require(version in 1..3) { "不支持的初始化数据库版本" }
        val completionColumn = if (version >= 2) ",completion_attempt" else ""
        listOf(
            "SELECT id,scope,snapshot,state,files,bytes,index_digest,next_page,received_files,received_bytes,sealed$completionColumn FROM jobs LIMIT 0",
            "SELECT job,ordinal,path,canonical,verified FROM entries LIMIT 0",
            "SELECT job,folded,original,file FROM paths LIMIT 0",
            "SELECT job,sequence,digest FROM pages LIMIT 0",
        ).forEach { sql -> database.rawQuery(sql, null).use { it.moveToFirst() } }
        if (version == 3) database.rawQuery("SELECT total_entries,total_directories FROM jobs LIMIT 0", null).use { it.moveToFirst() }
        if (version >= 2) {
            database.rawQuery("SELECT job,attempt,version,binding FROM completion_permits LIMIT 0", null).use { it.moveToFirst() }
        } else {
            database.rawQuery("PRAGMA table_info(jobs)", null).use {
                while (it.moveToNext()) require(it.getString(1) != "completion_attempt") { "旧版初始化数据库结构不一致" }
            }
            database.rawQuery("SELECT COUNT(*) FROM sqlite_master WHERE name='completion_permits'", null).use {
                require(it.moveToFirst() && it.getLong(0) == 0L) { "旧版初始化数据库结构不一致" }
            }
        }
    }
    private fun requireRegularDatabase() {
        val attributes = Files.readAttributes(databasePath.toPath(), BasicFileAttributes::class.java, LinkOption.NOFOLLOW_LINKS)
        require(attributes.isRegularFile && !attributes.isSymbolicLink) { "初始化数据库不是普通文件" }
    }
    private fun openPreserving(flags: Int): SQLiteDatabase = try {
        check(!handleCloseUncertain) { "初始化数据库句柄关闭结果未知，不能继续操作" }
        check(!rejectedDatabase) { "初始化数据库已停止操作，请单独核对原文件" }
        requireRegularDatabase()
        SQLiteDatabase.openDatabase(databasePath.path, null, flags, preservingErrorHandler)
    } catch (error: Exception) {
        // Attribute and native-open failures also invalidate a cached writer:
        // its old inode is no substitute for an independently readable path.
        rejectedDatabase = true
        throw error
    }
    private fun preflightWriter(): Boolean {
        try { requireRegularDatabase() } catch (error: NoSuchFileException) {
            // A missing main file with recovery artifacts is not a new database.
            // Do not erase evidence by opening a fresh database over those files.
            val siblings = databasePath.parentFile?.listFiles()
            require(siblings != null || databasePath.parentFile?.exists() == false)
            require(siblings.orEmpty().none { it.name.startsWith(databasePath.name + "-") || it.name.startsWith(databasePath.name + ".") }) {
                "初始化数据库缺失但恢复文件仍在，请单独核对"
            }
            return true
        }
        closeDatabase(reader())
        return false
    }
    private fun openExistingWriter(): SQLiteDatabase {
        // Existing files are never opened with CREATE_IF_NECESSARY. If the
        // checked file disappears, native open must fail rather than recreate it.
        val database = openPreserving(SQLiteDatabase.OPEN_READWRITE)
        try {
            database.beginTransaction()
            try {
                when (database.version) {
                    1, 2 -> { helper.onUpgrade(database, database.version, 3); database.version = 3 }
                    3 -> validateSchema(database, 3)
                    else -> error("不支持的初始化数据库版本")
                }
                database.setTransactionSuccessful()
            } finally { endTransaction(database) }
            return database
        } catch (error: Throwable) {
            closeDatabaseAfterFailure(database, error)
            throw error
        }
    }
    private fun reader(): SQLiteDatabase {
        var opened: SQLiteDatabase? = null
        try {
            val database = openPreserving(SQLiteDatabase.OPEN_READONLY)
            opened = database
            // quick_check is a structural screen, not a replacement for permit,
            // canonical-index, uniqueness, or per-file content verification.
            database.rawQuery("PRAGMA quick_check(1)", null).use {
                require(it.moveToFirst() && it.getString(0) == "ok" && !it.moveToNext()) { "初始化数据库完整性核对失败" }
            }
            validateSchema(database, database.version)
            return database
        } catch (error: Throwable) {
            // quick_check may report damage as a result row, without invoking
            // Android's corruption callback. A rejected schema/read must not
            // leave this Store's cached writer usable.
            rejectedDatabase = true
            opened?.let { closeDatabaseAfterFailure(it, error) }
            throw error
        }
    }
    private fun permitted(database: SQLiteDatabase, id: String, job: Job) {
        attempt(job.completionAttempt)
        require(job.state == "ready_for_import" && job.scope.job == id && job.sealed && job.snapshot.isNotEmpty())
        database.rawQuery("SELECT attempt,version,binding FROM completion_permits WHERE job=?", arrayOf(id)).use {
            require(it.moveToFirst() && it.getString(0) == job.completionAttempt && it.getInt(1) == 1 && it.getString(2) == binding(job)) {
                "初始化尚未取得本次完成的导入许可"
            }
        }
    }
    // Import authority is always read from a separate committed view, never from
    // a writer whose COMMIT may have failed with a transaction still active.
    private fun authorizedJob(id: String): Job = reader().useOwned { database ->
        require(database.version in 2..3) { "不支持的初始化数据库版本" }
        val job = requireNotNull(readJob(database, id))
        permitted(database, id, job)
        validateComplete(database, id, job)
        require(readJob(database, id) == job)
        job
    }
    @Synchronized internal fun authorized(id: String, attempt: String): Boolean = try {
        authorizedJob(id).completionAttempt == attempt
    } catch (_: Exception) { false }

    // T1 records only a completion candidate. Missing permits deny import even
    // if COMMIT succeeds and its return or subsequent independent read fails.
    @Synchronized internal fun finish(id: String, attempt: String = UUID.randomUUID().toString(), checkCancelled: () -> Unit = {}) {
        attempt(attempt)
        val database = db
        database.beginTransaction()
        try {
            checkCancelled()
            val job = requireNotNull(readJob(database, id)); receiving(job)
            validateComplete(database, id, job)
            check(database.update("jobs", ContentValues().apply {
                put("state", "completion_pending"); put("completion_attempt", attempt)
            }, "id=? AND completion_attempt='' AND state NOT IN ('completion_pending','ready_for_import')", arrayOf(id)) == 1)
            // This preserves the existing cancellation boundary: a cancellation
            // observed here rolls back T1; a later cancellation cannot undo T1.
            checkCancelled()
            database.setTransactionSuccessful()
        } finally { endTransaction(database) }
    }
    @Synchronized internal fun completion(id: String, expected: Job, attempt: String): BootstrapCompletionState = try {
        attempt(attempt)
        reader().useOwned { database ->
            require(database.version in 2..3) { "不支持的初始化数据库版本" }
            val observed = readJob(database, id) ?: return@useOwned BootstrapCompletionState.UNKNOWN
            if (!sameContent(observed, expected)) return@useOwned BootstrapCompletionState.UNKNOWN
            if (observed.completionAttempt.isEmpty() && observed.state !in setOf("ready_for_import", "completion_pending"))
                return@useOwned BootstrapCompletionState.NOT_READY
            if (observed.completionAttempt != attempt || observed.state !in setOf("ready_for_import", "completion_pending"))
                return@useOwned BootstrapCompletionState.UNKNOWN
            validateComplete(database, id, observed)
            if (readJob(database, id) != observed) BootstrapCompletionState.UNKNOWN else BootstrapCompletionState.READY
        }
    } catch (_: Exception) { BootstrapCompletionState.UNKNOWN }

    // T2 is distinct from T1. Frozen candidates cannot be resumed or mutated.
    // Recheck under SQLite's write lock, including the exact completion attempt.
    @Synchronized internal fun authorize(id: String, expected: Job, attempt: String) {
        require(completion(id, expected, attempt) == BootstrapCompletionState.READY) { "初始化完成结果尚未确认" }
        openPreserving(SQLiteDatabase.OPEN_READWRITE).useOwned { database ->
            database.beginTransaction()
            try {
                require(database.version in 2..3) { "不支持的初始化数据库版本" }
                val job = requireNotNull(readJob(database, id))
                require(job.completionAttempt == attempt && sameContent(job, expected))
                validateComplete(database, id, job)
                if (job.state == "ready_for_import") permitted(database, id, job) else {
                    require(job.state == "completion_pending")
                    database.insertOrThrow("completion_permits", null, ContentValues().apply {
                        put("job", id); put("attempt", attempt); put("version", 1); put("binding", binding(job))
                    })
                    check(database.update("jobs", ContentValues().apply { put("state", "ready_for_import") },
                        "id=? AND state='completion_pending' AND completion_attempt=?", arrayOf(id, attempt)) == 1)
                }
                database.setTransactionSuccessful()
            } finally { database.endTransaction() }
        }
    }
    private fun isBundleJob(jobId: String, job: Job): Boolean {
        if (job.entries != 1L || job.files != 1L) return false
        return entry(jobId, 0L)?.path == "__stsync_bundle__.sttar"
    }

    private fun unpackBundle(blob: File, destination: File, prefix: String, checkCancelled: () -> Unit) {
        val header = ByteArray(8)
        val lenBuf = ByteArray(4)
        val sizeBuf = ByteArray(8)
        val copyBuf = ByteArray(256 * 1024)
        java.io.BufferedInputStream(java.io.FileInputStream(blob), 256 * 1024).use { input ->
            fun readExact(buf: ByteArray, len: Int) {
                var off = 0
                while (off < len) {
                    val n = input.read(buf, off, len - off)
                    require(n > 0) { "归档包内容不完整" }
                    off += n
                }
            }
            fun skipExact(count: Long) {
                var left = count
                while (left > 0L) {
                    checkCancelled()
                    val step = minOf(left, copyBuf.size.toLong()).toInt()
                    val n = input.read(copyBuf, 0, step)
                    require(n > 0) { "归档包内容不完整" }
                    left -= n
                }
            }
            readExact(header, 8)
            require(String(header, Charsets.US_ASCII) == "STSYNCB1") { "归档包格式无效" }
            while (true) {
                checkCancelled()
                val kind = input.read()
                require(kind >= 0) { "归档包缺少结束标记" }
                if (kind == 0) break
                require(kind == 1 || kind == 2) { "归档包条目类型无效" }
                readExact(lenBuf, 4)
                val pathLen = ((lenBuf[0].toInt() and 0xFF) shl 24) or
                    ((lenBuf[1].toInt() and 0xFF) shl 16) or
                    ((lenBuf[2].toInt() and 0xFF) shl 8) or
                    (lenBuf[3].toInt() and 0xFF)
                require(pathLen in 1..8192) { "归档包路径长度无效" }
                val pathBytes = ByteArray(pathLen)
                readExact(pathBytes, pathLen)
                val rawPath = String(pathBytes, Charsets.UTF_8)
                val relative = if (prefix.isEmpty()) rawPath else bootstrapDataRelative(rawPath)
                if (kind == 1) {
                    if (relative != null) {
                        val target = BootstrapFiles.child(destination, relative)
                        require(target.mkdirs() || target.isDirectory) { "无法创建目录 $relative" }
                    }
                    continue
                }
                readExact(sizeBuf, 8)
                var fileSize = 0L
                for (i in 0..7) {
                    fileSize = (fileSize shl 8) or (sizeBuf[i].toLong() and 0xFFL)
                }
                require(fileSize >= 0L) { "归档包文件大小无效" }
                if (relative == null) {
                    skipExact(fileSize)
                    continue
                }
                val target = BootstrapFiles.child(destination, relative)
                target.parentFile?.let { require(it.mkdirs() || it.isDirectory) }
                java.io.BufferedOutputStream(java.io.FileOutputStream(target), 256 * 1024).use { out ->
                    var left = fileSize
                    while (left > 0L) {
                        checkCancelled()
                        val step = minOf(left, copyBuf.size.toLong()).toInt()
                        val n = input.read(copyBuf, 0, step)
                        require(n > 0) { "归档包文件数据不完整" }
                        out.write(copyBuf, 0, n)
                        left -= n
                    }
                }
            }
        }
    }

    // The caller owns a new private directory. Existing destinations are never reused.
    // Rehash on handoff, not merely when the network transfer ends.
    @Synchronized fun materializeVerified(jobId: String, destination: File, checkCancelled: () -> Unit = {}): File {
        val job = authorizedJob(jobId)
        require(job(jobId) == job) { "初始化作业读取不一致" }
        require(destination.canonicalPath.startsWith(privateRoot.canonicalPath + File.separator)) { "导入目标必须在应用私有目录" }
        require(privateRoot.usableSpace - job.scope.reserveBytes >= job.bytes) { "独立导入剩余空间不足" }
        require(!destination.exists() && destination.mkdirs()) { "导入目标必须为全新目录" }
        require(indexDigest(jobId) == job.indexDigest)
        if (isBundleJob(jobId, job)) {
            val e = requireNotNull(entry(jobId, 0L))
            val blob = content(jobId, e.id)
            require(blob.length() == e.size && BootstrapFiles.hash(blob, checkCancelled) == e.digest) { "已收归档包发生变化" }
            unpackBundle(blob, destination, "", checkCancelled)
            return destination
        }
        var count = 0L
        db.rawQuery("SELECT canonical,verified FROM entries WHERE job=? ORDER BY ordinal", arrayOf(jobId)).use { c ->
            while (c.moveToNext()) {
                checkCancelled()
                require(c.getInt(1) == 1)
                val e = BootstrapProtocol.entry(JSONObject(c.getString(0)), job.scope.version)
                if (e.kind == "directory") {
                    val target = BootstrapFiles.child(destination, e.path)
                    require(!target.exists() && target.mkdir()) { "完整树目录重复或父目录缺失" }
                    count++; continue
                }
                val source = content(jobId, e.id)
                require(source.length() == e.size && BootstrapFiles.hash(source, checkCancelled) == e.digest) { "已收文件发生变化" }
                BootstrapFiles.copyNew(source, destination, e.path, checkCancelled)
                val target = BootstrapFiles.child(destination, e.path)
                require(target.length() == e.size && BootstrapFiles.hash(target, checkCancelled) == e.digest)
                count++
            }
        }
        require(count == job.entries)
        return destination
    }
    @Synchronized fun verifiedDescriptor(jobId: String, check: () -> Unit = {}): BootstrapVerifiedJob {
        val job = authorizedJob(jobId)
        require(job(jobId) == job) { "初始化作业读取不一致" }
        val categories = job.scope.categories.associateWith { longArrayOf(0, 0) }.toMutableMap()
        val digest = MessageDigest.getInstance("SHA-256")
        var count = 0L; var bytes = 0L
        db.rawQuery("SELECT canonical,verified FROM entries WHERE job=? ORDER BY ordinal", arrayOf(jobId)).use { cursor ->
            while (cursor.moveToNext()) {
                check(); require(cursor.getInt(1) == 1)
                val canonical = cursor.getString(0)
                val entry = BootstrapProtocol.entry(JSONObject(canonical), job.scope.version)
                require(entry.id == count && entry.size <= job.bytes - bytes)
                val category = requireNotNull(categories[entry.category])
                if (entry.kind == "file") category[0]++; category[1] += entry.size
                digest.update((canonical + "\n").toByteArray(Charsets.UTF_8)); count++; bytes += entry.size
            }
        }
        require(count == job.entries && bytes == job.bytes && BootstrapProtocol.hex(digest) == job.indexDigest)
        return BootstrapVerifiedJob(jobId, job.scope.peer, job.scope.mapping, job.scope.root, job.snapshot,
            job.scope.digest(), job.indexDigest, job.files, bytes,
            categories.toSortedMap().map { BootstrapCategorySummary(it.key, it.value[0], it.value[1]) },
            job.scope.version, job.scope.treePolicy, job.entries, job.directories, job.browserState?.json()?.toString().orEmpty(),
            job.scope.reserveBytes)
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
        val job = requireNotNull(job(jobId))
        if (isBundleJob(jobId, job)) {
            require(directory.isDirectory && !Files.isSymbolicLink(directory.toPath()))
            if (prefix.isEmpty()) {
                require(File(directory, "server.js").isFile && File(directory, "package.json").isFile) {
                    "解包后的酒馆目录不完整"
                }
            }
            return
        }
        val v2 = job.scope.version == 2
        require(directory.isDirectory && !Files.isSymbolicLink(directory.toPath()))
        var expectedCount = 0L; var expectedDirectories = 0L
        db.rawQuery("SELECT canonical FROM entries WHERE job=? ORDER BY ordinal", arrayOf(jobId)).use { cursor ->
            while (cursor.moveToNext()) {
                check()
                val entry = BootstrapProtocol.entry(JSONObject(cursor.getString(0)), job.scope.version)
                val relative = if (prefix.isEmpty()) entry.path else bootstrapDataRelative(entry.path) ?: continue
                val target = BootstrapFiles.child(directory, relative)
                if (entry.kind == "directory") {
                    require(target.isDirectory && !Files.isSymbolicLink(target.toPath())) { "完整树目录缺失或已替换" }
                    expectedDirectories++
                } else {
                    require(target.isFile && !Files.isSymbolicLink(target.toPath()) && target.length() == entry.size &&
                        BootstrapFiles.hash(target, check) == entry.digest) { "独立导入副本与已核验快照不符" }
                    expectedCount++
                }
            }
        }
        var actualCount = 0L; var actualDirectories = 0L
        Files.walkFileTree(directory.toPath(), object : java.nio.file.SimpleFileVisitor<java.nio.file.Path>() {
            override fun preVisitDirectory(path: java.nio.file.Path, attributes: java.nio.file.attribute.BasicFileAttributes): java.nio.file.FileVisitResult {
                check(); require(attributes.isDirectory && !attributes.isSymbolicLink)
                if (!v2 && generatedDependencies && path != directory.toPath() && directory.toPath().relativize(path).toString() == "node_modules")
                    return java.nio.file.FileVisitResult.SKIP_SUBTREE
                if (path != directory.toPath()) {
                    actualDirectories++
                    if (v2) require(actualDirectories <= expectedDirectories) { "完整树包含未经核验的附加目录" }
                }
                return java.nio.file.FileVisitResult.CONTINUE
            }
            override fun visitFile(path: java.nio.file.Path, attributes: java.nio.file.attribute.BasicFileAttributes): java.nio.file.FileVisitResult {
                check(); require(attributes.isRegularFile && !attributes.isSymbolicLink) { "独立导入包含非普通文件" }
                val relative = directory.toPath().relativize(path).toString().replace(File.separatorChar, '/')
                if (!v2 && generatedDependencies && relative == ".stsync-dependencies-ready") return java.nio.file.FileVisitResult.CONTINUE
                actualCount++; require(actualCount <= expectedCount) { "独立导入包含未经核验的附加文件" }
                return java.nio.file.FileVisitResult.CONTINUE
            }
        })
        require(actualCount == expectedCount && (!v2 || actualDirectories == expectedDirectories))
    }

    @Synchronized fun materializeData(jobId: String, destination: File, check: () -> Unit = {}): File {
        verifiedDescriptor(jobId, check)
        val job = requireNotNull(job(jobId))
        require(destination.canonicalPath.startsWith(privateRoot.canonicalPath + File.separator))
        require(!destination.exists() && destination.mkdirs()) { "资料导入目标必须为全新目录" }
        if (isBundleJob(jobId, job)) {
            val e = requireNotNull(entry(jobId, 0L))
            val blob = content(jobId, e.id)
            unpackBundle(blob, destination, "data/", check)
            return destination
        }
        db.rawQuery("SELECT canonical FROM entries WHERE job=? ORDER BY ordinal", arrayOf(jobId)).use { cursor ->
            while (cursor.moveToNext()) {
                check()
                val entry = BootstrapProtocol.entry(JSONObject(cursor.getString(0)), requireNotNull(job(jobId)).scope.version)
                val relative = bootstrapDataRelative(entry.path) ?: continue
                if (entry.kind == "directory") {
                    val target = BootstrapFiles.child(destination, relative)
                    require(!target.exists() && target.mkdir()) { "完整资料树目录重复或父目录缺失" }
                    continue
                }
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
