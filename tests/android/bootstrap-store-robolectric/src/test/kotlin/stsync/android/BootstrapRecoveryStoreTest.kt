package stsync.android

import android.content.ContextWrapper
import android.database.DatabaseErrorHandler
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteDatabaseCorruptException
import org.json.JSONArray
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.*
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.annotation.SQLiteMode
import java.io.File
import java.nio.file.Files
import java.nio.file.LinkOption
import java.security.MessageDigest
import java.util.concurrent.CancellationException

/** Real host native SQLite and files; not device or process-death evidence. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
@SQLiteMode(SQLiteMode.Mode.NATIVE)
class BootstrapRecoveryStoreTest {
    private lateinit var root: File
    private lateinit var context: DatabaseContext
    private lateinit var store: InstanceBootstrapStore
    private val id = "recovery-job"
    private val token = "00000000-0000-4000-8000-000000000001"
    private val otherToken = "00000000-0000-4000-8000-000000000002"
    private val databaseFile get() = File(root, "databases/instance-bootstrap.db")
    private val payloads = listOf("{\"name\":\"recovery fixture\"}".toByteArray(), ByteArray(384 * 1024 + 7) { (it % 251).toByte() })
    private val entries get() = payloads.mapIndexed { index, bytes -> BootstrapProtocol.Entry(index.toLong(),
        if (index == 0) "data/card.json" else "server.js", if (index == 0) "user_data" else "source",
        "object-$index", bytes.size.toLong(), BootstrapFiles.digest(bytes)) }
    private val scope get() = BootstrapProtocol.Scope("peer", id, "mapping", "root", "instance",
        setOf("source", "user_data"), 8 * 1024 * 1024, 4 * 1024 * 1024, 1)
    private val indexDigest get() = BootstrapFiles.digest(entries.joinToString("") { it.canonical() + "\n" }.toByteArray())
    private val preservingInspector = DatabaseErrorHandler { throw SQLiteDatabaseCorruptException("Disposable fixture is corrupt") }

    // Accessors deliberately do not mkdir. A read must not reconstruct missing
    // database, files, bootstrap, or job directories as a side effect.
    private inner class DatabaseContext : ContextWrapper(RuntimeEnvironment.getApplication()) {
        var openCalls = 0
        override fun getFilesDir() = File(root, "files")
        override fun getDatabasePath(name: String) = File(root, "databases/$name")
        override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?): SQLiteDatabase {
            openCalls++
            return SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name), factory)
        }
        override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?, errorHandler: DatabaseErrorHandler?): SQLiteDatabase {
            openCalls++
            return SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name).path, factory, errorHandler)
        }
    }

    @Before fun setup() {
        assertFalse("Production bootstrap remains disabled", BootstrapProtocol.RELEASE_ENABLED)
        root = Files.createTempDirectory("stsync-recovery-store-").toFile()
        File(root, "files").mkdirs(); File(root, "databases").mkdirs()
        context = DatabaseContext()
        store = InstanceBootstrapStore(context)
    }
    @After fun cleanup() { store.close(); root.deleteRecursively() }

    private fun reopen() { store.close(); context = DatabaseContext(); store = InstanceBootstrapStore(context) }
    private fun fixture(permitted: Boolean = false): InstanceBootstrapStore.Job = InstanceBootstrapStore(DatabaseContext()).use { writer ->
        writer.create(scope)
        writer.ready(id, "snapshot", entries.size.toLong(), entries.sumOf { it.size }, indexDigest)
        writer.page(id, 0, entries, false)
        entries.forEachIndexed { index, entry ->
            writer.content(id, entry.id).writeBytes(payloads[index]); writer.markVerified(id, entry.id)
        }
        val expected = requireNotNull(writer.job(id))
        writer.finish(id, token)
        if (permitted) writer.authorize(id, expected, token)
        requireNotNull(writer.job(id))
    }
    private fun blob(ordinal: Int = 0) = File(context.filesDir,
        "instance-bootstrap/${BootstrapFiles.isolatedJobName(scope.peer, id)}/$ordinal.blob")
    private fun mutate(action: (SQLiteDatabase) -> Unit) =
        SQLiteDatabase.openDatabase(databaseFile.path, null, SQLiteDatabase.OPEN_READWRITE, preservingInspector).use(action)
    private fun <T> inspect(action: (SQLiteDatabase) -> T): T =
        SQLiteDatabase.openDatabase(databaseFile.path, null, SQLiteDatabase.OPEN_READONLY, preservingInspector).use(action)
    private fun permitCount(): Long = inspect { database ->
        database.rawQuery("SELECT COUNT(*) FROM completion_permits WHERE job=?", arrayOf(id)).use {
            assertTrue(it.moveToFirst()); it.getLong(0)
        }
    }
    private fun hash(bytes: ByteArray): String = MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
    private fun hashes(): Map<String, String> = root.walkTopDown().filter { Files.isRegularFile(it.toPath(), LinkOption.NOFOLLOW_LINKS) }
        .associate { it.relativeTo(root).path to hash(it.readBytes()) }
    private fun rows(): List<List<String?>> = inspect { database ->
        database.rawQuery("SELECT * FROM jobs WHERE id=?", arrayOf(id)).use { cursor ->
            val result = mutableListOf<List<String?>>()
            while (cursor.moveToNext()) result += (0 until cursor.columnCount).map { if (cursor.isNull(it)) null else cursor.getString(it) }
            result
        }
    }
    private fun assertNoWriter() {
        assertEquals("Recovery must not open SQLiteOpenHelper", 0, context.openCalls)
        val field = InstanceBootstrapStore::class.java.getDeclaredField("openedDatabase").apply { isAccessible = true }
        assertNull("Recovery must not acquire a Store writer", field.get(store))
    }
    private fun rejects(action: () -> Unit): Exception {
        try { action() } catch (error: Exception) { return error }
        throw AssertionError("Expected recovery to fail closed")
    }
    private fun assertRejectedPreserving(action: () -> Unit = { store.inspectRecovery(id) }) {
        val before = hashes()
        rejects(action)
        assertEquals("Rejected recovery must preserve all fixture bytes", before, hashes())
        assertNoWriter()
    }

    @Test fun reconstructedCandidateKeepsOriginalBindingAndAttemptWithoutCreatingPermit() {
        val original = fixture()
        val before = hashes()
        val record = store.inspectRecovery(id)
        assertEquals(original, record.job); assertFalse(record.permitted)
        assertEquals(token, record.job.completionAttempt)
        store.verifyRecoveryFiles(record)
        assertEquals(record, store.inspectRecovery(id))
        assertNoWriter(); assertEquals(before, hashes()); assertEquals(0L, permitCount())
        reopen()
        assertEquals(record, store.inspectRecovery(id)); store.verifyRecoveryFiles(record)
        assertEquals(before, hashes()); assertNoWriter()
        assertFalse(store.authorized(id, token))
        rejects { store.verifiedDescriptor(id) }
        rejects { store.materializeVerified(id, File(context.filesDir, "must-not-export")) }
        assertFalse(File(context.filesDir, "must-not-export").exists())
    }

    @Test fun existingValidPermitIsOnlyObservedAndNeverReplaced() {
        val original = fixture(true)
        val before = hashes()
        val record = store.inspectRecovery(id)
        assertTrue(record.permitted); assertEquals(original, record.job)
        repeat(2) { store.verifyRecoveryFiles(record); assertEquals(record, store.inspectRecovery(id)) }
        assertEquals(1L, permitCount()); assertEquals(before, hashes()); assertNoWriter()
    }

    @Test fun recoveredScopeCategoriesCannotBeMutatedByCaller() {
        fixture()
        val record = store.inspectRecovery(id)
        rejects { (record.job.scope.categories as MutableSet<String>).add("other") }
        assertEquals(setOf("source", "user_data"), record.job.scope.categories)
        assertEquals(record, store.inspectRecovery(id))
    }

    @Test fun absentDatabaseAndParentDirectoriesAreNeverCreated() {
        File(root, "files").deleteRecursively(); File(root, "databases").deleteRecursively()
        assertTrue(root.listFiles()!!.isEmpty())
        assertRejectedPreserving()
        assertTrue(root.listFiles()!!.isEmpty()); assertFalse(databaseFile.exists())
    }

    @Test fun corruptDatabaseAndAllSidecarsArePreserved() {
        databaseFile.writeText("not SQLite: retained recovery evidence")
        listOf("-journal", "-wal", "-shm", ".backup").forEach { File(databaseFile.path + it).writeText("retained $it") }
        assertRejectedPreserving()
        reopen(); assertRejectedPreserving()
    }

    @Test fun actualVersionOneDatabaseIsRejectedWithoutMigration() {
        SQLiteDatabase.openOrCreateDatabase(databaseFile, null).use { db ->
            db.execSQL("CREATE TABLE jobs (id TEXT PRIMARY KEY, scope TEXT NOT NULL, snapshot TEXT NOT NULL DEFAULT '', state TEXT NOT NULL, files INTEGER NOT NULL DEFAULT 0, bytes INTEGER NOT NULL DEFAULT 0, index_digest TEXT NOT NULL DEFAULT '', next_page INTEGER NOT NULL DEFAULT 0, received_files INTEGER NOT NULL DEFAULT 0, received_bytes INTEGER NOT NULL DEFAULT 0, sealed INTEGER NOT NULL DEFAULT 0)")
            db.execSQL("CREATE TABLE entries (job TEXT NOT NULL, ordinal INTEGER NOT NULL, path TEXT NOT NULL, canonical TEXT NOT NULL, verified INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(job,ordinal), UNIQUE(job,path))")
            db.execSQL("CREATE TABLE paths (job TEXT NOT NULL, folded TEXT NOT NULL, original TEXT NOT NULL, file INTEGER NOT NULL, PRIMARY KEY(job,folded))")
            db.execSQL("CREATE TABLE pages (job TEXT NOT NULL, sequence INTEGER NOT NULL, digest TEXT NOT NULL, PRIMARY KEY(job,sequence))")
            db.version = 1
        }
        assertRejectedPreserving()
        inspect { db ->
            assertEquals(1, db.version)
            db.rawQuery("SELECT COUNT(*) FROM sqlite_master WHERE name='completion_permits'", null).use {
                assertTrue(it.moveToFirst()); assertEquals(0L, it.getLong(0))
            }
        }
    }

    @Test fun legacyReadyAndEveryNonCandidateStateRemainRejected() {
        fixture()
        for (state in listOf("preparing", "indexing", "interrupted", "cancelled", "failed", "unknown", "ready_for_import")) {
            mutate { it.execSQL("UPDATE jobs SET state=?,completion_attempt='' WHERE id=?", arrayOf(state, id)) }
            assertRejectedPreserving()
        }
        mutate { it.execSQL("UPDATE jobs SET state='ready_for_import',completion_attempt=? WHERE id=?", arrayOf(token, id)) }
        assertRejectedPreserving()
        assertEquals(0L, permitCount())
    }

    @Test fun candidateWithAnyPermitIsRejectedEvenWhenItWasPreviouslyValid() {
        fixture(true)
        mutate { it.execSQL("UPDATE jobs SET state='completion_pending' WHERE id=?", arrayOf(id)) }
        assertRejectedPreserving(); assertEquals(1L, permitCount())
        mutate { it.execSQL("UPDATE completion_permits SET attempt='invalid',version=999,binding='invalid' WHERE job=?", arrayOf(id)) }
        assertRejectedPreserving(); assertEquals(1L, permitCount())
    }

    @Test fun missingOrInvalidReadyPermitIsNeverRepaired() {
        fixture(true)
        val original = inspect { db -> db.rawQuery("SELECT attempt,version,binding FROM completion_permits WHERE job=?", arrayOf(id)).use {
            assertTrue(it.moveToFirst()); arrayOf<Any>(it.getString(0), it.getLong(1), it.getString(2))
        } }
        for ((column, value) in listOf("attempt" to otherToken, "version" to 999L, "version" to 1.25, "binding" to "invalid")) {
            mutate { it.execSQL("UPDATE completion_permits SET $column=? WHERE job=?", arrayOf(value, id)) }
            assertRejectedPreserving()
            mutate { it.execSQL("UPDATE completion_permits SET attempt=?,version=?,binding=? WHERE job=?", original + id) }
        }
        mutate { it.execSQL("DELETE FROM completion_permits WHERE job=?", arrayOf(id)) }
        assertRejectedPreserving(); assertEquals(0L, permitCount())
    }

    @Test fun malformedScopeFieldsBudgetsAndCanonicalAttemptAreRejected() {
        fixture()
        val original = inspect { db -> db.rawQuery("SELECT scope FROM jobs WHERE id=?", arrayOf(id)).use { it.moveToFirst(); it.getString(0) } }
        val changes = listOf<Pair<String, Any>>("peer" to "", "peer" to 7, "job" to "different", "mapping" to "",
            "root" to "", "source" to "../escape", "categories" to JSONArray(listOf("user_data")),
            "categories" to JSONArray(listOf("source", "source")), "categories" to JSONArray(listOf("source", "unknown")),
            "max_bytes" to "0", "max_bytes" to "1", "max_file_bytes" to "0", "max_file_bytes" to "1",
            "max_file_bytes" to "999999999", "reserve_bytes" to "0", "reserve_bytes" to "-1", "max_bytes" to 999999,
            "extra" to "unexpected")
        for ((key, value) in changes) {
            mutate { it.execSQL("UPDATE jobs SET scope=? WHERE id=?", arrayOf(JSONObject(original).put(key, value).toString(), id)) }
            assertRejectedPreserving()
        }
        mutate { it.execSQL("UPDATE jobs SET scope=? WHERE id=?", arrayOf(original, id)) }
        for (attempt in listOf("", "1-1-1-1-1", "00000000-0000-4000-8000-00000000000A", "not-a-uuid")) {
            mutate { it.execSQL("UPDATE jobs SET completion_attempt=? WHERE id=?", arrayOf(attempt, id)) }
            assertRejectedPreserving()
        }
    }

    @Test fun invalidCompleteCountersSnapshotDigestAndSqlTypesAreRejected() {
        fixture()
        val originals = inspect { db -> db.rawQuery("SELECT * FROM jobs WHERE id=?", arrayOf(id)).use { c ->
            c.moveToFirst()
            listOf("snapshot", "index_digest", "files", "bytes", "next_page", "received_files", "received_bytes", "sealed")
                .associateWith { name -> if (name in setOf("snapshot", "index_digest")) c.getString(c.getColumnIndexOrThrow(name)) as Any
                    else c.getLong(c.getColumnIndexOrThrow(name)) as Any }
        } }
        for ((column, value) in listOf("snapshot" to "", "snapshot" to "bad\nidentity", "index_digest" to "invalid",
            "files" to 0L, "files" to 2.5, "bytes" to -1L, "next_page" to 0L, "next_page" to 2L,
            "received_files" to 1L, "received_bytes" to 0L, "sealed" to 2L)) {
            mutate { it.execSQL("UPDATE jobs SET $column=? WHERE id=?", arrayOf(value, id)) }
            assertRejectedPreserving()
            mutate { it.execSQL("UPDATE jobs SET $column=? WHERE id=?", arrayOf(originals.getValue(column), id)) }
        }
    }

    @Test fun sqlIndexMustMatchCanonicalOrdinalPathVerifiedAndDigest() {
        fixture()
        val changes = listOf<Pair<String, Any>>("ordinal" to 9L, "path" to "different.json", "verified" to 0L,
            "verified" to 1.5, "canonical" to (entries[0].canonical() + " "),
            "canonical" to entries[0].copy(digest = BootstrapFiles.digest("different".toByteArray())).canonical())
        val originals = mapOf<String, Any>("ordinal" to 0L, "path" to entries[0].path, "verified" to 1L, "canonical" to entries[0].canonical())
        for ((column, value) in changes) {
            mutate { it.execSQL("UPDATE entries SET $column=? WHERE job=? AND ordinal=0", arrayOf(value, id)) }
            assertRejectedPreserving()
            mutate { it.execSQL("UPDATE entries SET $column=? WHERE job=? AND ordinal=?", arrayOf(originals.getValue(column), id, if (column == "ordinal") value else 0L)) }
        }
        mutate { it.execSQL("DELETE FROM paths WHERE job=? AND original='data'", arrayOf(id)) }
        assertRejectedPreserving()
    }

    @Test fun missingBlobOrDirectoryIsRejectedWithoutRecreation() {
        fixture()
        val record = store.inspectRecovery(id)
        blob().delete()
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        assertFalse(blob().exists())
        blob().parentFile!!.deleteRecursively()
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        assertFalse(blob().parentFile!!.exists())
        File(context.filesDir, "instance-bootstrap").deleteRecursively()
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        assertFalse(File(context.filesDir, "instance-bootstrap").exists())
        assertEquals(0L, permitCount())
    }

    @Test fun blobLengthDigestAndDirectoryInsteadOfFileAreRejected() {
        fixture()
        val record = store.inspectRecovery(id)
        blob().writeBytes(payloads[0] + byteArrayOf(1))
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        blob().writeBytes(ByteArray(payloads[0].size) { 2 })
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        blob().delete(); blob().mkdir()
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        assertTrue(blob().isDirectory); assertEquals(0L, permitCount())
    }

    @Test fun fileAndJobDirectoryAndBootstrapParentSymlinksAreRejected() {
        fixture()
        val record = store.inspectRecovery(id)
        val outside = File(root, "outside-blob").apply { writeBytes(payloads[0]) }
        blob().delete(); Files.createSymbolicLink(blob().toPath(), outside.toPath())
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        Files.delete(blob().toPath()); blob().writeBytes(payloads[0])
        val jobDirectory = blob().parentFile!!
        val movedJob = File(root, "outside-job")
        Files.move(jobDirectory.toPath(), movedJob.toPath()); Files.createSymbolicLink(jobDirectory.toPath(), movedJob.toPath())
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        Files.delete(jobDirectory.toPath()); Files.move(movedJob.toPath(), jobDirectory.toPath())
        val bootstrap = jobDirectory.parentFile!!
        val movedBootstrap = File(root, "outside-bootstrap")
        Files.move(bootstrap.toPath(), movedBootstrap.toPath()); Files.createSymbolicLink(bootstrap.toPath(), movedBootstrap.toPath())
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        Files.delete(bootstrap.toPath()); Files.move(movedBootstrap.toPath(), bootstrap.toPath())
        val files = context.filesDir
        val movedFiles = File(root, "outside-files")
        Files.move(files.toPath(), movedFiles.toPath()); Files.createSymbolicLink(files.toPath(), movedFiles.toPath())
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        Files.delete(files.toPath()); Files.move(movedFiles.toPath(), files.toPath())
        store.verifyRecoveryFiles(record)
    }

    @Test fun cancellationIsCheckedForEachFileAndEveryHashBufferWithoutWrites() {
        fixture()
        val record = store.inspectRecovery(id)
        val before = hashes()
        var totalChecks = 0
        store.verifyRecoveryFiles(record) { totalChecks++ }
        assertTrue("Large blob must have multiple cancellable hash buffers", totalChecks >= 12)
        val marker = CancellationException("cancelled by fixture")
        for (at in 1..totalChecks) {
            var calls = 0
            val observed = rejects { store.verifyRecoveryFiles(record) { calls++; if (calls == at) throw marker } }
            assertSame(marker, observed); assertEquals(at, calls)
            assertEquals(before, hashes()); assertEquals(0L, permitCount())
        }
        assertEquals(record, store.inspectRecovery(id)); assertNoWriter()
    }

    @Test fun changedBindingBeforeAuditCannotReusePreviouslyInspectedRecord() {
        fixture()
        val record = store.inspectRecovery(id)
        mutate { it.execSQL("UPDATE jobs SET completion_attempt=? WHERE id=?", arrayOf(otherToken, id)) }
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        assertEquals(otherToken, store.inspectRecovery(id).job.completionAttempt)
        assertEquals(0L, permitCount())
    }

    @Test fun bindingIsRereadAfterFileAuditAndChangedJobIsNotAuthorized() {
        fixture()
        val record = store.inspectRecovery(id)
        var checks = 0
        store.verifyRecoveryFiles(record) { checks++ }
        val beforeFiles = payloads.mapIndexed { index, _ -> blob(index).readBytes() }
        var calls = 0
        rejects {
            store.verifyRecoveryFiles(record) {
                calls++
                // The final callback follows cursor closure, so the independent
                // writer commits before the mandatory post-audit binding read.
                if (calls == checks) mutate { it.execSQL("UPDATE jobs SET completion_attempt=? WHERE id=?", arrayOf(otherToken, id)) }
            }
        }
        assertEquals(checks, calls)
        beforeFiles.forEachIndexed { index, bytes -> assertArrayEquals(bytes, blob(index).readBytes()) }
        assertEquals(otherToken, store.inspectRecovery(id).job.completionAttempt)
        assertEquals(0L, permitCount()); assertNoWriter()
    }

    @Test fun validPermitAppearingAfterInspectionCannotSilentlyChangeCandidateResult() {
        fixture()
        val record = store.inspectRecovery(id)
        InstanceBootstrapStore(DatabaseContext()).use { it.authorize(id, record.job, token) }
        assertRejectedPreserving { store.verifyRecoveryFiles(record) }
        val authorized = store.inspectRecovery(id)
        assertTrue(authorized.permitted); assertEquals(token, authorized.job.completionAttempt)
        store.verifyRecoveryFiles(authorized)
        assertEquals(1L, permitCount())
    }

    @Test fun trustedAncestorSymlinkAboveFilesDirectoryDoesNotRejectValidRecovery() {
        fixture()
        val record = store.inspectRecovery(id)
        val alias = File(root, "trusted-platform-alias")
        val trustedParent = File(root, "trusted-parent").apply { mkdirs() }
        val actualFiles = File(trustedParent, "files")
        Files.move(context.filesDir.toPath(), actualFiles.toPath())
        Files.createSymbolicLink(alias.toPath(), trustedParent.toPath())
        val aliasedContext = object : ContextWrapper(context) {
            override fun getFilesDir() = File(alias, "files")
        }
        try {
            InstanceBootstrapStore(aliasedContext).use { aliased ->
                assertEquals(record, aliased.inspectRecovery(id))
                aliased.verifyRecoveryFiles(record)
            }
        } finally {
            Files.delete(alias.toPath())
            Files.move(actualFiles.toPath(), context.filesDir.toPath())
        }
        store.verifyRecoveryFiles(record)
    }

    private fun assertClosePermanentlyUncertain(target: InstanceBootstrapStore) {
        repeat(3) {
            val failure = rejects { target.close() }
            assertEquals("初始化数据库句柄关闭结果未知，不能确认关闭完成", failure.message)
            assertNull(failure.cause)
            assertTrue(failure.suppressed.isEmpty())
        }
    }

    @Test fun readerCloseThatReallyClosedThenThrewPermanentlyPreventsCloseConfirmation() {
        fixture()
        val before = hashes()
        val marker = IllegalStateException("injected after close")
        lateinit var handle: SQLiteDatabase
        val fault = InstanceBootstrapStore(context) { database ->
            handle = database
            database.close()
            throw marker
        }
        assertSame(marker, rejects { fault.inspectRecovery(id) })
        assertFalse("The native database actually closed", handle.isOpen)
        assertClosePermanentlyUncertain(fault)
        assertEquals(before, hashes())
    }

    @Test fun readerCloseThatThrewBeforeClosingIsNeverRetriedOrConfirmed() {
        fixture()
        val before = hashes()
        val marker = IllegalStateException("injected before close")
        lateinit var handle: SQLiteDatabase
        var calls = 0
        val fault = InstanceBootstrapStore(context) { database ->
            calls++
            handle = database
            if (calls == 1) throw marker
            database.close()
        }
        assertSame(marker, rejects { fault.inspectRecovery(id) })
        try {
            assertTrue("The first close left a live native handle", handle.isOpen)
            assertClosePermanentlyUncertain(fault)
            assertEquals("An uncertain close must not be retried", 1, calls)
            assertTrue(handle.isOpen)
        } finally {
            // The fixture knows its injected exception preceded native close.
            // Production cannot infer that and must not retry this handle.
            handle.close()
        }
        assertClosePermanentlyUncertain(fault)
        assertEquals(before, hashes())
    }

    @Test fun swallowedAuthorizationReadCloseFailureCannotReleaseStoreOwnership() {
        fixture(true)
        val marker = IllegalStateException("injected after permission read close")
        val fault = InstanceBootstrapStore(context) { database -> database.close(); throw marker }
        assertFalse(fault.authorized(id, token))
        assertClosePermanentlyUncertain(fault)
        assertEquals(1L, permitCount())
        assertTrue(store.authorized(id, token))
    }

    @Test fun readerFailureCleanupCloseFailureIsRememberedEvenWhenReadErrorWins() {
        fixture()
        mutate { it.version = 4 }
        val before = hashes()
        val marker = IllegalStateException("injected cleanup close")
        var calls = 0
        val fault = InstanceBootstrapStore(context) { database -> calls++; database.close(); throw marker }
        val failure = rejects { fault.inspectRecovery(id) }
        assertNotSame(marker, failure)
        assertTrue(failure.suppressed.any { it === marker })
        assertEquals(1, calls)
        assertClosePermanentlyUncertain(fault)
        assertEquals(before, hashes())
    }

    @Test fun preflightReaderCloseFailurePreventsWriterOpenAndCloseConfirmation() {
        fixture()
        val before = hashes()
        val marker = IllegalStateException("injected preflight close")
        var calls = 0
        val fault = InstanceBootstrapStore(context) { database -> calls++; database.close(); throw marker }
        assertSame(marker, rejects { fault.job(id) })
        assertEquals(1, calls)
        val field = InstanceBootstrapStore::class.java.getDeclaredField("openedDatabase").apply { isAccessible = true }
        assertNull(field.get(fault))
        assertClosePermanentlyUncertain(fault)
        assertEquals(before, hashes())
    }

    @Test fun authorizeTemporaryWriterCloseFailureIsStickyAfterRealPermitCommit() {
        val expected = fixture()
        val marker = IllegalStateException("injected after authorization writer close")
        var calls = 0
        val fault = InstanceBootstrapStore(context) { database ->
            calls++
            database.close()
            if (calls == 2) throw marker
        }
        assertSame(marker, rejects { fault.authorize(id, expected, token) })
        assertEquals(2, calls)
        assertEquals(1L, permitCount())
        assertTrue(store.authorized(id, token))
        assertClosePermanentlyUncertain(fault)
    }

    @Test fun failedExistingWriterOpenCleanupCloseFailureIsStickyAndNeverRetried() {
        fixture()
        val marker = IllegalStateException("injected failed writer cleanup close")
        var calls = 0
        lateinit var handle: SQLiteDatabase
        val fault = InstanceBootstrapStore(context) { database ->
            calls++
            if (calls == 2) { handle = database; throw marker }
            database.close()
            // Advance the disposable fixture after preflight, before the actual
            // writer opens, so its own version check fails under its write lock.
            if (calls == 1) mutate { it.version = 4 }
        }
        val failure = rejects { fault.job(id) }
        assertNotSame(marker, failure)
        assertTrue(failure.suppressed.any { it === marker })
        try {
            assertEquals(2, calls); assertTrue(handle.isOpen)
            assertClosePermanentlyUncertain(fault)
            assertEquals(2, calls); assertTrue(handle.isOpen)
        } finally { handle.close() }
        assertClosePermanentlyUncertain(fault)
        inspect { assertEquals(4, it.version) }
    }

    @Test fun normalCloseReturnWithRealOutstandingReferenceIsPermanentlyUncertain() {
        fixture()
        val before = hashes()
        lateinit var handle: SQLiteDatabase
        var calls = 0
        val fault = InstanceBootstrapStore(context) { database ->
            calls++
            handle = database
            database.acquireReference()
            database.close()
            assertTrue("A real retained reference keeps the native database open", database.isOpen)
        }
        try {
            val failure = rejects { fault.inspectRecovery(id) }
            assertEquals("初始化数据库句柄未完全关闭", failure.message)
            assertEquals(1, calls)
            assertTrue(handle.isOpen)
            assertClosePermanentlyUncertain(fault)
            assertEquals("Store.close cannot consume the retained reference", 1, calls)
            assertTrue("Only the borrower may release its reference", handle.isOpen)
        } finally {
            // Release the reference owned by this test, not a substitute close.
            handle.releaseReference()
        }
        assertFalse(handle.isOpen)
        assertClosePermanentlyUncertain(fault)
        assertEquals(1, calls)
        assertEquals(before, hashes())
    }

    @Test fun helperOwnedWriterCloseCannotConsumeBorrowerReferenceOnRepeatedClose() {
        var calls = 0
        val fault = InstanceBootstrapStore(context) { database -> calls++; database.close() }
        fault.create(scope)
        val field = InstanceBootstrapStore::class.java.getDeclaredField("openedDatabase").apply { isAccessible = true }
        val writer = field.get(fault) as SQLiteDatabase
        val helperField = InstanceBootstrapStore::class.java.getDeclaredField("helper").apply { isAccessible = true }
        val helper = helperField.get(fault) as android.database.sqlite.SQLiteOpenHelper
        assertSame("This must exercise the helper-owned writer", writer, helper.writableDatabase)
        assertEquals(0, calls)
        writer.acquireReference()
        try {
            assertClosePermanentlyUncertain(fault)
            assertEquals("Helper and Store must share one close path", 1, calls)
            assertTrue("Repeated Store.close must leave the borrower's reference alive", writer.isOpen)
        } finally { writer.releaseReference() }
        assertFalse(writer.isOpen)
        assertClosePermanentlyUncertain(fault)
        assertEquals(1, calls)
    }

    @Test fun helperContextCallbackOpeningFixtureHandleThenThrowingCannotConfirmStoreClosed() {
        val marker = IllegalStateException("Context callback failed inside helper initialization")
        var handle: SQLiteDatabase? = null
        var pathLookups = 0
        val failingContext = object : ContextWrapper(context) {
            override fun getDatabasePath(name: String): File {
                val path = super.getDatabasePath(name)
                pathLookups++
                if (pathLookups == 2) {
                    // API 34 calls this callback after helper entry. The first
                    // lookup belongs to the Store constructor. This is a Context
                    // callback fault, not a claim about native helper-open failure.
                    handle = SQLiteDatabase.openOrCreateDatabase(File(root, "databases/helper-callback-fixture.db"), null)
                    throw marker
                }
                return path
            }
        }
        val fault = InstanceBootstrapStore(failingContext)
        assertEquals(1, pathLookups)
        try {
            assertSame(marker, rejects { fault.create(scope) })
            assertEquals(2, pathLookups)
            assertTrue("The callback retains its real fixture handle", requireNotNull(handle).isOpen)
            assertFalse("The helper did not reach its native database open", databaseFile.exists())
            val field = InstanceBootstrapStore::class.java.getDeclaredField("openedDatabase").apply { isAccessible = true }
            assertNull("The helper never returned a handle to register", field.get(fault))
            assertClosePermanentlyUncertain(fault)
            assertTrue(requireNotNull(handle).isOpen)
            rejects { fault.job(id) }
            assertEquals(2, pathLookups)
        } finally {
            // This callback's fixture handle is owned and cleaned up by the test.
            handle?.close()
        }
        assertClosePermanentlyUncertain(fault)
    }

    @Test fun preflightRefusalBeforeHelperEntryDoesNotInventCloseUncertainty() {
        fixture()
        mutate { it.version = 4 }
        val before = hashes()
        val fault = InstanceBootstrapStore(context)
        rejects { fault.job(id) }
        fault.close(); fault.close()
        assertEquals(before, hashes())
        assertEquals(0, context.openCalls)
    }

    @Test fun normalHelperWriterCloseIsOncePerReferenceAndStoreCanReopen() {
        val closed = mutableListOf<SQLiteDatabase>()
        val fault = InstanceBootstrapStore(context) { database -> closed += database; database.close() }
        fault.create(scope)
        val original = requireNotNull(fault.job(id))
        fault.close(); fault.close()
        assertEquals(1, closed.size)
        assertFalse(closed[0].isOpen)
        assertEquals(original, fault.job(id))
        // Reopening an existing database closes a fresh preflight reader.
        assertEquals(2, closed.size)
        fault.close(); fault.close()
        assertEquals(3, closed.size)
        assertNotSame(closed[0], closed[1]); assertNotSame(closed[0], closed[2]); assertNotSame(closed[1], closed[2])
        assertTrue(closed.none { it.isOpen })
        assertEquals(original, fault.job(id))
        fault.close()
        assertEquals(5, closed.size)
    }

    @Test fun repeatedRecoveryReadsRetainNoHistoricalHandleCollection() {
        val original = fixture()
        var closes = 0
        val fault = InstanceBootstrapStore(context) { database -> closes++; database.close() }
        assertEquals(original, fault.job(id))
        assertEquals(1, closes) // The preflight reader, not the current writer.
        val writerField = InstanceBootstrapStore::class.java.getDeclaredField("openedDatabase").apply { isAccessible = true }
        val attemptedField = InstanceBootstrapStore::class.java.getDeclaredField("writerCloseAttempted").apply { isAccessible = true }
        val writer = writerField.get(fault) as SQLiteDatabase
        repeat(100) {
            assertEquals(original, fault.inspectRecovery(id).job)
            assertSame(writer, writerField.get(fault))
            assertFalse(attemptedField.getBoolean(fault))
        }
        assertEquals(101, closes)
        assertTrue(writer.isOpen)
        assertFalse("The Store must not retain a collection of historical SQLite handles",
            InstanceBootstrapStore::class.java.declaredFields.any {
                Collection::class.java.isAssignableFrom(it.type) || Map::class.java.isAssignableFrom(it.type)
            })
        fault.close(); fault.close()
        assertTrue(attemptedField.getBoolean(fault))
        assertFalse(writer.isOpen)
        assertEquals(102, closes)
    }

    @Test fun uncertainTemporaryClosePermanentlyBlocksCachedWriterAndNewReaders() {
        fixture()
        val marker = IllegalStateException("injected temporary handle close")
        var calls = 0
        val fault = InstanceBootstrapStore(context) { database ->
            calls++
            database.close()
            if (calls == 2) throw marker
        }
        // Preflight closes normally, then the real writable handle is cached.
        val original = requireNotNull(fault.job(id))
        val field = InstanceBootstrapStore::class.java.getDeclaredField("openedDatabase").apply { isAccessible = true }
        val cached = field.get(fault) as SQLiteDatabase
        assertTrue(cached.isOpen)
        val before = hashes()
        assertSame(marker, rejects { fault.inspectRecovery(id) })
        assertEquals(2, calls); assertTrue(cached.isOpen)
        rejects { fault.job(id) }
        rejects { fault.state(id, "failed") }
        rejects { fault.create(scope.copy(job = "must-not-create")) }
        rejects { fault.inspectRecovery(id) }
        rejects { fault.readRecentJobsPreserving() }
        assertEquals("No reader or writer may reopen after an uncertain close", 2, calls)
        assertEquals(before, hashes())
        assertEquals(original, store.inspectRecovery(id).job)
        assertClosePermanentlyUncertain(fault)
        assertEquals(3, calls); assertFalse(cached.isOpen)
        assertEquals(before, hashes())
    }

    @Test fun operationFailureWithSuccessfulRealClosesDoesNotInventCloseUncertainty() {
        val expected = fixture()
        mutate { it.execSQL("CREATE TRIGGER refuse_recovery_permit BEFORE INSERT ON completion_permits BEGIN SELECT RAISE(ROLLBACK, 'injected transaction rollback'); END") }
        var calls = 0
        val fault = InstanceBootstrapStore(context) { database -> calls++; database.close() }
        rejects { fault.authorize(id, expected, token) }
        assertTrue(calls >= 2)
        fault.close(); fault.close()
        assertEquals(0L, permitCount())
    }

    @Test fun sameStoreWriterUncommittedChangesAreInvisibleToRecovery() {
        fixture()
        val committed = store.inspectRecovery(id)
        // Populate this Store's real writer solely for this isolation test.
        assertEquals(committed.job, store.job(id))
        val field = InstanceBootstrapStore::class.java.getDeclaredField("openedDatabase").apply { isAccessible = true }
        val writer = field.get(store) as SQLiteDatabase
        assertTrue(writer.enableWriteAheadLogging())
        writer.beginTransactionNonExclusive()
        try {
            writer.execSQL("UPDATE jobs SET completion_attempt=? WHERE id=?", arrayOf(otherToken, id))
            assertEquals(otherToken, store.job(id)!!.completionAttempt)
            assertEquals(committed, store.inspectRecovery(id))
            store.verifyRecoveryFiles(committed)
        } finally { writer.endTransaction() }
        assertEquals(committed, store.inspectRecovery(id)); assertEquals(0L, permitCount())
    }
}
