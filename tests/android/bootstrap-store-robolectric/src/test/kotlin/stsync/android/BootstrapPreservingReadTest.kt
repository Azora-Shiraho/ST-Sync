package stsync.android

import android.content.Context
import android.content.ContextWrapper
import android.database.DatabaseErrorHandler
import android.database.sqlite.SQLiteDatabase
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
import java.security.MessageDigest

/** Real host native SQLite evidence only; no device or process-death claim. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
@SQLiteMode(SQLiteMode.Mode.NATIVE)
class BootstrapPreservingReadTest {
    private lateinit var root: File
    private lateinit var readerContext: DatabaseContext
    private lateinit var store: InstanceBootstrapStore
    private val opened = mutableListOf<InstanceBootstrapStore>()
    private val token = "00000000-0000-4000-8000-000000000001"
    private val rawSecret = "private-fixture-content-do-not-expose"
    private val databaseFile get() = File(root, "databases/instance-bootstrap.db")
    private val payload = "console.log('isolated fixture');"
    private val entry: BootstrapProtocol.Entry get() = BootstrapProtocol.Entry(0, "server.js", "source", "object-0",
        payload.toByteArray().size.toLong(), BootstrapFiles.digest(payload.toByteArray()))
    private val digest: String get() = BootstrapFiles.digest((entry.canonical() + "\n").toByteArray())

    private inner class DatabaseContext : ContextWrapper(RuntimeEnvironment.getApplication()) {
        var openCalls = 0
        override fun getFilesDir() = File(root, "files").apply { mkdirs() }
        override fun getDatabasePath(name: String) = File(root, "databases/$name").apply { parentFile!!.mkdirs() }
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
        assertFalse("Production bootstrap must remain disabled", BootstrapProtocol.RELEASE_ENABLED)
        root = Files.createTempDirectory("stsync-preserving-read-").toFile()
        readerContext = DatabaseContext()
        store = InstanceBootstrapStore(readerContext)
        opened += store
    }

    @After fun cleanup() {
        opened.asReversed().forEach { it.close() }
        root.deleteRecursively()
    }

    private fun fixtureStore(): InstanceBootstrapStore = InstanceBootstrapStore(DatabaseContext()).also { opened += it }
    private fun scope(id: String) = BootstrapProtocol.Scope("peer", id, "mapping", "root", "", setOf("source"),
        1024 * 1024, 1024 * 1024, 1)
    private fun candidate(writer: InstanceBootstrapStore, id: String, authorized: Boolean = false) {
        writer.create(scope(id))
        writer.ready(id, "snapshot", 1, entry.size, digest)
        writer.page(id, 0, listOf(entry), false)
        writer.content(id, 0).writeText(payload)
        writer.markVerified(id, 0)
        val expected = requireNotNull(writer.job(id))
        writer.finish(id, token)
        if (authorized) writer.authorize(id, expected, token)
    }
    private fun mutate(action: (SQLiteDatabase) -> Unit) {
        SQLiteDatabase.openDatabase(databaseFile.path, null, SQLiteDatabase.OPEN_READWRITE).use(action)
    }
    private fun snapshot(): Map<String, String> = databaseFile.parentFile!!.listFiles().orEmpty()
        .filter { it.isFile }.associate { it.name to sha(it.readBytes()) }
    private fun sha(bytes: ByteArray) = MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
    private fun assertNoHelperOpened() {
        assertEquals("Preserving reads must not open the reader Store's SQLiteOpenHelper", 0, readerContext.openCalls)
        val field = InstanceBootstrapStore::class.java.getDeclaredField("openedDatabase").apply { isAccessible = true }
        assertNull("Preserving reads must leave the Store writer unopened", field.get(store))
    }
    private fun failure(reason: InstanceBootstrapStore.SummaryReadFailure): InstanceBootstrapStore.SummaryReadException {
        val error = try {
            store.readRecentJobsPreserving()
            throw AssertionError("Expected typed $reason failure, never a silent empty result")
        } catch (error: InstanceBootstrapStore.SummaryReadException) { error }
        return assertFailure(reason, error)
    }
    private fun assertFailure(reason: InstanceBootstrapStore.SummaryReadFailure, observed: Throwable?): InstanceBootstrapStore.SummaryReadException {
        assertTrue("Expected typed $reason failure, got $observed", observed is InstanceBootstrapStore.SummaryReadException)
        val error = observed as InstanceBootstrapStore.SummaryReadException
        assertEquals(reason, error.reason)
        assertNull("Failure must not expose the SQLite/JSON exception chain", error.cause)
        assertTrue(error.suppressed.isEmpty())
        assertFalse(error.message.isNullOrBlank())
        assertFalse(error.message!!.contains(root.path))
        assertFalse(error.message!!.contains(databaseFile.path))
        assertFalse(error.message!!.contains(rawSecret))
        assertNoHelperOpened()
        return error
    }

    @Test fun missingDatabaseIsTypedAndNeverCreated() {
        assertFalse(databaseFile.exists())
        val before = snapshot()
        failure(InstanceBootstrapStore.SummaryReadFailure.MISSING)
        assertFalse(databaseFile.exists())
        assertEquals(before, snapshot())
    }

    @Test fun corruptDatabaseAndExistingSidecarsRemainByteForByteIntact() {
        databaseFile.writeText("not a SQLite database: $rawSecret")
        listOf("-journal", "-wal", "-shm", ".backup").forEach { suffix ->
            File(databaseFile.path + suffix).writeText("$rawSecret sidecar $suffix")
        }
        val bytesBefore = databaseFile.readBytes()
        val before = snapshot()
        val firstResult = runCatching { store.readRecentJobsPreserving() }
        // Preservation is deliberately asserted BEFORE the exception type, so a
        // destructive helper fallback is caught by actual lost bytes, not merely API shape.
        assertTrue("Corrupt database must not be deleted", databaseFile.exists())
        assertArrayEquals("Corrupt database must not be recreated", bytesBefore, databaseFile.readBytes())
        assertEquals("Existing sidecars must remain intact", before, snapshot())
        val first = assertFailure(InstanceBootstrapStore.SummaryReadFailure.CORRUPT_OR_UNREADABLE, firstResult.exceptionOrNull())
        val secondResult = runCatching { store.readRecentJobsPreserving() }
        assertTrue(databaseFile.exists())
        assertArrayEquals(bytesBefore, databaseFile.readBytes())
        assertEquals(before, snapshot())
        val second = assertFailure(InstanceBootstrapStore.SummaryReadFailure.CORRUPT_OR_UNREADABLE, secondResult.exceptionOrNull())
        assertEquals(first.message, second.message)
    }

    @Test fun corruptedHeaderOfAnExistingJobDatabaseIsPreservedInsteadOfRecreatedEmpty() {
        fixtureStore().use { writer ->
            writer.create(scope("retained-job"))
            assertEquals("retained-job", writer.readRecentJobsPreserving().single().jobId)
        }
        val damaged = databaseFile.readBytes().also { bytes ->
            for (index in 0 until 16) bytes[index] = 0x58
        }
        databaseFile.writeBytes(damaged)
        val before = snapshot()
        val outcome = runCatching { store.readRecentJobsPreserving() }
        assertTrue("Existing damaged database must not be deleted", databaseFile.exists())
        assertArrayEquals("Existing damaged database must not be recreated empty", damaged, databaseFile.readBytes())
        assertEquals(before, snapshot())
        assertFailure(InstanceBootstrapStore.SummaryReadFailure.CORRUPT_OR_UNREADABLE, outcome.exceptionOrNull())
    }

    @Test fun genuineVersionOneDatabaseRemainsVersionOneAndUnchanged() {
        SQLiteDatabase.openOrCreateDatabase(databaseFile, null).use { db ->
            db.execSQL("CREATE TABLE jobs (id TEXT PRIMARY KEY, scope TEXT NOT NULL, snapshot TEXT NOT NULL DEFAULT '', state TEXT NOT NULL, files INTEGER NOT NULL DEFAULT 0, bytes INTEGER NOT NULL DEFAULT 0, index_digest TEXT NOT NULL DEFAULT '', next_page INTEGER NOT NULL DEFAULT 0, received_files INTEGER NOT NULL DEFAULT 0, received_bytes INTEGER NOT NULL DEFAULT 0, sealed INTEGER NOT NULL DEFAULT 0)")
            db.execSQL("CREATE TABLE entries (job TEXT NOT NULL, ordinal INTEGER NOT NULL, path TEXT NOT NULL, canonical TEXT NOT NULL, verified INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(job,ordinal), UNIQUE(job,path))")
            db.execSQL("CREATE TABLE paths (job TEXT NOT NULL, folded TEXT NOT NULL, original TEXT NOT NULL, file INTEGER NOT NULL, PRIMARY KEY(job,folded))")
            db.execSQL("CREATE TABLE pages (job TEXT NOT NULL, sequence INTEGER NOT NULL, digest TEXT NOT NULL, PRIMARY KEY(job,sequence))")
            db.version = 1
            assertEquals(1, db.version)
        }
        val before = snapshot()
        failure(InstanceBootstrapStore.SummaryReadFailure.LEGACY)
        assertEquals(before, snapshot())
        SQLiteDatabase.openDatabase(databaseFile.path, null, SQLiteDatabase.OPEN_READONLY).use { db ->
            assertEquals(1, db.version)
            db.rawQuery("PRAGMA table_info(jobs)", null).use { cursor ->
                while (cursor.moveToNext()) assertNotEquals("completion_attempt", cursor.getString(1))
            }
            db.rawQuery("SELECT COUNT(*) FROM sqlite_master WHERE name='completion_permits'", null).use {
                assertTrue(it.moveToFirst()); assertEquals(0L, it.getLong(0))
            }
        }
        assertEquals(before, snapshot())
    }

    @Test fun onlyValidEmptyVersionTwoReturnsEmpty() {
        fixtureStore().use { writer -> writer.create(scope("deleted-fixture")) }
        mutate { it.execSQL("DELETE FROM jobs") }
        assertTrue(store.readRecentJobsPreserving().isEmpty())
        assertNoHelperOpened()
    }

    @Test fun versionTwoWithoutRequiredSchemaFailsInsteadOfReturningEmpty() {
        SQLiteDatabase.openOrCreateDatabase(databaseFile, null).use { db -> db.version = 2 }
        failure(InstanceBootstrapStore.SummaryReadFailure.CORRUPT_OR_UNREADABLE)
    }

    @Test fun preparingPendingAndAuthorizedSummariesAreNewestFirstAndBounded() {
        fixtureStore().use { writer ->
            writer.create(scope("preparing"))
            candidate(writer, "pending")
            candidate(writer, "authorized", true)
        }
        val all = store.readRecentJobsPreserving()
        assertEquals(listOf("authorized", "pending", "preparing"), all.map { it.jobId })
        assertEquals(listOf("ready_for_import", "completion_pending", "preparing"), all.map { it.state })
        all.forEach {
            assertEquals("peer", it.peerId); assertEquals("mapping", it.mappingId)
            assertEquals("root", it.rootId); assertEquals("", it.sourceRelative)
            assertEquals(setOf("source"), it.categories)
        }
        assertEquals(listOf(1L, 1L, 0L), all.map { it.totalFiles })
        assertEquals(listOf(entry.size, entry.size, 0L), all.map { it.totalBytes })
        assertEquals(all.take(2), store.readRecentJobsPreserving(2))
        assertEquals(all.take(1), store.readRecentJobsPreserving(1))
        assertNoHelperOpened()
    }

    @Test fun defaultLimitReturnsOnlyTheLatestSixteenJobs() {
        fixtureStore().use { writer -> repeat(18) { writer.create(scope("preparing-$it")) } }
        val summaries = store.readRecentJobsPreserving()
        assertEquals((17 downTo 2).map { "preparing-$it" }, summaries.map { it.jobId })
        assertEquals(18, store.readRecentJobsPreserving(64).size)
        assertNoHelperOpened()
    }

    @Test fun rawReadyWithoutPermitFailsExplicitly() {
        fixtureStore().use { candidate(it, "pending") }
        mutate { it.execSQL("UPDATE jobs SET state='ready_for_import'") }
        failure(InstanceBootstrapStore.SummaryReadFailure.CORRUPT_OR_UNREADABLE)
    }

    @Test fun invalidPermitBindingFailsExplicitlyAndDoesNotLeakRawContent() {
        fixtureStore().use { candidate(it, "authorized", true) }
        mutate { it.execSQL("UPDATE completion_permits SET binding=?", arrayOf(rawSecret)) }
        failure(InstanceBootstrapStore.SummaryReadFailure.CORRUPT_OR_UNREADABLE)
    }

    @Test fun invalidAuthorizedIndexFailsExplicitlyAndDoesNotLeakRawContent() {
        fixtureStore().use { candidate(it, "authorized", true) }
        mutate { it.execSQL("UPDATE entries SET canonical=?", arrayOf(rawSecret)) }
        failure(InstanceBootstrapStore.SummaryReadFailure.CORRUPT_OR_UNREADABLE)
    }

    @Test fun sameStoreWriterUncommittedReadyAndPermitCannotContaminatePendingSummaryInWal() {
        // This Store intentionally owns an existing writer, unlike the helper-spy tests.
        val writerStore = fixtureStore()
        candidate(writerStore, "pending", true)
        val field = InstanceBootstrapStore::class.java.getDeclaredField("openedDatabase").apply { isAccessible = true }
        val writer = requireNotNull(field.get(writerStore) as? SQLiteDatabase)
        val permit = writer.rawQuery("SELECT job,attempt,version,binding FROM completion_permits", null).use {
            assertTrue(it.moveToFirst())
            arrayOf<Any>(it.getString(0), it.getString(1), it.getInt(2), it.getString(3))
        }
        writer.execSQL("DELETE FROM completion_permits")
        writer.execSQL("UPDATE jobs SET state='completion_pending'")
        assertTrue("Isolation evidence requires native WAL support", writer.enableWriteAheadLogging())
        writer.rawQuery("PRAGMA journal_mode", null).use {
            assertTrue(it.moveToFirst()); assertEquals("wal", it.getString(0).lowercase())
        }
        writer.beginTransactionNonExclusive()
        try {
            writer.execSQL("INSERT INTO completion_permits(job,attempt,version,binding) VALUES (?,?,?,?)", permit)
            writer.execSQL("UPDATE jobs SET state='ready_for_import'")
            writer.rawQuery("SELECT state FROM jobs", null).use {
                assertTrue(it.moveToFirst()); assertEquals("ready_for_import", it.getString(0))
            }
            writer.rawQuery("SELECT COUNT(*) FROM completion_permits", null).use {
                assertTrue(it.moveToFirst()); assertEquals(1L, it.getLong(0))
            }
            // Prove a successful independent committed read, not lock-error rejection.
            SQLiteDatabase.openDatabase(databaseFile.path, null, SQLiteDatabase.OPEN_READONLY).use { independent ->
                independent.rawQuery("SELECT state FROM jobs", null).use {
                    assertTrue(it.moveToFirst()); assertEquals("completion_pending", it.getString(0))
                }
                independent.rawQuery("SELECT COUNT(*) FROM completion_permits", null).use {
                    assertTrue(it.moveToFirst()); assertEquals(0L, it.getLong(0))
                }
            }
            val before = snapshot()
            val databaseBytes = databaseFile.readBytes()
            assertEquals("completion_pending", writerStore.readRecentJobsPreserving().single().state)
            assertEquals("completion_pending", store.readRecentJobsPreserving().single().state)
            val after = snapshot()
            assertArrayEquals("Read-only WAL summaries must preserve the main database bytes", databaseBytes, databaseFile.readBytes())
            assertEquals("Durable database sidecars must be retained unchanged; only SHM bookkeeping may change",
                before.filterKeys { !it.endsWith("-shm") }, after.filterKeys { !it.endsWith("-shm") })
            // SQLite may legitimately update shared-memory bookkeeping while reading WAL.
            // Record observed sidecar changes, without imposing a false no-SHM-write contract.
            println("WAL preserving-read changed files: " + (before.keys + after.keys).filter { before[it] != after[it] })
            assertNoHelperOpened()
        } finally {
            writer.endTransaction() // Deliberately roll back the temporary ready+permit.
        }
        assertEquals("completion_pending", writerStore.readRecentJobsPreserving().single().state)
    }
}
