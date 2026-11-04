package stsync.android

import android.content.Context
import android.content.ContextWrapper
import android.database.DatabaseErrorHandler
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteException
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

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
@SQLiteMode(SQLiteMode.Mode.NATIVE)
class InstanceBootstrapStoreTest {
    private lateinit var root: File
    private lateinit var context: Context
    private lateinit var store: InstanceBootstrapStore
    private val jobId = "persistent-job"
    private val payloads = listOf("incoming data", "new source", "last source")
    private val entries get() = listOf(
        entry(0, "Data/card.json", "user_data", payloads[0]),
        entry(1, "server.js", "source", payloads[1]),
        entry(2, "src/last.js", "source", payloads[2]),
    )
    private fun entry(id: Long, path: String, category: String, text: String) =
        BootstrapProtocol.Entry(id, path, category, "object-$id", text.toByteArray().size.toLong(), BootstrapFiles.digest(text.toByteArray()))
    private fun digest(items: List<BootstrapProtocol.Entry>) = BootstrapFiles.digest(items.joinToString("") { it.canonical() + "\n" }.toByteArray())

    @Before fun setup() {
        assertFalse("The production capability must remain disabled", BootstrapProtocol.RELEASE_ENABLED)
        root = Files.createTempDirectory("stsync-bootstrap-sqlite-").toFile()
        // Only filesystem locations are redirected. SQLiteOpenHelper and Android's
        // database APIs execute unchanged against Robolectric's native SQLite.
        context = object : ContextWrapper(RuntimeEnvironment.getApplication()) {
            override fun getFilesDir() = File(root, "files").apply { mkdirs() }
            override fun getDatabasePath(name: String) = File(root, "databases/$name").apply { parentFile!!.mkdirs() }
            override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?) =
                SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name), factory)
            override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?, errorHandler: DatabaseErrorHandler?) =
                SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name).path, factory, errorHandler)
        }
        store = InstanceBootstrapStore(context)
    }
    @After fun cleanup() { store.close(); root.deleteRecursively() }
    private fun reopen() { store.close(); store = InstanceBootstrapStore(context) }
    private fun prepare(items: List<BootstrapProtocol.Entry> = entries) {
        store.create(BootstrapProtocol.Scope("peer", jobId, "mapping", "root", "", setOf("source", "user_data"), 1024 * 1024, 1024 * 1024, 1))
        store.ready(jobId, "snapshot", items.size.toLong(), items.sumOf { it.size }, digest(items))
    }
    private fun database(action: (SQLiteDatabase) -> Unit) {
        SQLiteDatabase.openDatabase(context.getDatabasePath("instance-bootstrap.db").path, null, SQLiteDatabase.OPEN_READWRITE).use(action)
    }
    private fun counts(): List<Long> {
        val result = mutableListOf<Long>()
        database { db -> for (table in listOf("jobs", "entries", "paths", "pages")) {
            db.rawQuery("SELECT COUNT(*) FROM $table", null).use { assertTrue(it.moveToFirst()); result += it.getLong(0) }
        } }
        return result
    }
    private fun rejects(action: () -> Unit): Exception {
        var failure: Exception? = null
        try { action() } catch (error: Exception) { failure = error }
        assertNotNull("Expected operation to reject", failure)
        return requireNotNull(failure)
    }
    private fun finishAndAuthorize() {
        val expected = requireNotNull(store.job(jobId))
        val attempt = java.util.UUID.randomUUID().toString()
        store.finish(jobId, attempt); store.authorize(jobId, expected, attempt)
    }
    private fun storeAll() {
        prepare(); store.page(jobId, 0, entries, false)
        entries.forEach { store.content(jobId, it.id).writeText(payloads[it.id.toInt()]); store.markVerified(jobId, it.id) }
        finishAndAuthorize()
    }

    @Test fun jobsPagesAndVerifiedBlobsPersistAcrossCloseAndReopen() {
        prepare(); store.page(jobId, 0, entries.take(1), true)
        store.content(jobId, 0).writeText(payloads[0]); store.markVerified(jobId, 0)
        val before = store.job(jobId)
        reopen()
        assertEquals(before, store.job(jobId)); assertEquals(entries[0], store.entry(jobId, 0)); assertTrue(store.verified(jobId, 0))
        assertEquals(payloads[0], store.content(jobId, 0).readText())
        assertEquals(jobId, store.recentJobs().single().jobId)
        val header = context.getDatabasePath("instance-bootstrap.db").inputStream().use { String(it.readNBytes(16), Charsets.US_ASCII) }
        assertEquals("SQLite format 3\u0000", header)
        database { db -> db.rawQuery("PRAGMA integrity_check", null).use { assertTrue(it.moveToFirst()); assertEquals("ok", it.getString(0)) } }
    }

    @Test fun partialFileAndInterruptedStateRemainUnverifiedAfterReconstruction() {
        prepare(); store.page(jobId, 0, entries, false)
        store.content(jobId, 0).writeText(payloads[0]); store.markVerified(jobId, 0)
        store.content(jobId, 1, true).writeText("partial")
        store.state(jobId, "interrupted"); reopen()
        assertEquals("interrupted", store.job(jobId)!!.state)
        assertTrue(store.verified(jobId, 0)); assertFalse(store.verified(jobId, 1))
        assertEquals("partial", store.content(jobId, 1, true).readText())
        rejects { store.finish(jobId) }
        rejects { store.verifiedDescriptor(jobId) }
        val target = File(context.filesDir, "unready-import")
        rejects { store.materializeVerified(jobId, target) }
        assertFalse(target.exists())
    }

    @Test fun persistedIdenticalPageReplayIsIdempotentAndAlteredReplayIsRejected() {
        prepare(); store.page(jobId, 0, entries.take(1), true); reopen()
        val before = store.job(jobId); val beforeCounts = counts()
        store.page(jobId, 0, entries.take(1), true)
        assertEquals(before, store.job(jobId)); assertEquals(beforeCounts, counts())
        rejects { store.page(jobId, 0, listOf(entries[0].copy(objectId = "different")), true) }
        rejects { store.page(jobId, 2, entries.drop(1), false) }
        assertEquals(before, store.job(jobId)); assertEquals(beforeCounts, counts())
        store.page(jobId, 1, entries.drop(1), false); reopen()
        assertTrue(store.job(jobId)!!.sealed)
    }

    @Test fun sqliteAbortHalfwayThroughPageRollsBackEveryTableAndCanRetryAfterReopen() {
        prepare(); store.page(jobId, 0, entries.take(1), true)
        val before = store.job(jobId); val beforeCounts = counts()
        database { it.execSQL("CREATE TRIGGER injected_abort BEFORE INSERT ON entries WHEN NEW.ordinal=2 BEGIN SELECT RAISE(ABORT, 'injected page write failure'); END") }
        val failure = rejects { store.page(jobId, 1, entries.drop(1), false) }
        assertTrue(failure is SQLiteException)
        assertTrue(failure.message.orEmpty().contains("injected page write failure"))
        reopen()
        assertEquals(before, store.job(jobId)); assertEquals(beforeCounts, counts())
        assertNull(store.entry(jobId, 1)); assertNull(store.entry(jobId, 2))
        database { it.execSQL("DROP TRIGGER injected_abort") }
        store.page(jobId, 1, entries.drop(1), false); reopen()
        assertTrue(store.job(jobId)!!.sealed); assertEquals(3L, store.job(jobId)!!.receivedFiles)
    }

    @Test fun finalIndexDigestFailureRollsBackPageAndPathReservations() {
        prepare(); store.page(jobId, 0, entries.take(1), true)
        val before = store.job(jobId); val beforeCounts = counts()
        val badFinal = entries.drop(1).map { if (it.id == 2L) it.copy(digest = BootstrapFiles.digest("wrong".toByteArray())) else it }
        val failure = rejects { store.page(jobId, 1, badFinal, false) }
        assertEquals("初始化索引摘要不匹配", failure.message); reopen()
        assertEquals(before, store.job(jobId)); assertEquals(beforeCounts, counts())
        store.page(jobId, 1, entries.drop(1), false)
        assertTrue(store.job(jobId)!!.sealed)
    }

    @Test fun crossPageDirectoryCaseCollisionRollsBackWithoutPoisoningCorrectRetry() {
        val good = listOf(entry(0, "Dir/a.txt", "source", "a"), entry(1, "Dir/b.txt", "source", "b"))
        prepare(good); store.page(jobId, 0, good.take(1), true)
        val before = store.job(jobId); val beforeCounts = counts()
        val failure = rejects { store.page(jobId, 1, listOf(good[1].copy(path = "dir/b.txt")), false) }
        assertEquals("初始化文件或目录路径冲突", failure.message); reopen()
        assertEquals(before, store.job(jobId)); assertEquals(beforeCounts, counts())
        store.page(jobId, 1, good.drop(1), false); assertTrue(store.job(jobId)!!.sealed)
    }

    @Test fun finishedJobCanBeReopenedAndMaterializedOnlyIntoFreshIndependentCopies() {
        val oldSource = File(context.filesDir, "old-source/server.js").apply { parentFile!!.mkdirs(); writeText("old source") }
        val oldData = File(context.filesDir, "old-data/card.json").apply { parentFile!!.mkdirs(); writeText("old user data") }
        storeAll(); reopen()
        assertEquals("ready_for_import", store.job(jobId)!!.state)
        val descriptor = store.verifiedDescriptor(jobId)
        assertEquals(3L, descriptor.files); assertEquals(digest(entries), descriptor.indexDigest)
        val target = File(context.filesDir, "fresh-source")
        store.materializeVerified(jobId, target); store.verifyMaterialized(jobId, target)
        val data = File(context.filesDir, "fresh-data")
        store.materializeData(jobId, data); assertEquals(payloads[0], File(data, "card.json").readText())
        rejects { store.materializeVerified(jobId, oldSource.parentFile!!) }
        rejects { store.materializeData(jobId, oldData.parentFile!!) }
        assertEquals("old source", oldSource.readText()); assertEquals("old user data", oldData.readText())
    }

    @Test fun failedVerifiedAndCompletionWritesNeverPersistImportReadiness() {
        prepare(); store.page(jobId, 0, entries, false)
        entries.forEach { store.content(jobId, it.id).writeText(payloads[it.id.toInt()]) }
        store.markVerified(jobId, 0); store.markVerified(jobId, 2)
        database { it.execSQL("CREATE TRIGGER injected_verified_abort BEFORE UPDATE OF verified ON entries WHEN NEW.ordinal=1 BEGIN SELECT RAISE(ABORT, 'injected verified failure'); END") }
        val verificationFailure = rejects { store.markVerified(jobId, 1) }
        assertTrue(verificationFailure is SQLiteException)
        assertTrue(verificationFailure.message.orEmpty().contains("injected verified failure"))
        reopen(); assertFalse(store.verified(jobId, 1)); rejects { store.finish(jobId) }
        rejects { store.verifiedDescriptor(jobId) }
        database { it.execSQL("DROP TRIGGER injected_verified_abort") }
        store.markVerified(jobId, 1)
        database { it.execSQL("CREATE TRIGGER injected_finish_abort BEFORE UPDATE OF state ON jobs WHEN NEW.state='completion_pending' BEGIN SELECT RAISE(ABORT, 'injected completion failure'); END") }
        val completionFailure = rejects { store.finish(jobId) }
        assertTrue(completionFailure is SQLiteException)
        assertTrue(completionFailure.message.orEmpty().contains("injected completion failure"))
        reopen(); assertNotEquals("ready_for_import", store.job(jobId)!!.state)
        val target = File(context.filesDir, "failed-completion-import")
        rejects { store.materializeVerified(jobId, target) }; assertFalse(target.exists())
        database { it.execSQL("DROP TRIGGER injected_finish_abort") }
        finishAndAuthorize(); reopen()
        assertEquals("ready_for_import", store.job(jobId)!!.state)
        assertEquals(3L, store.verifiedDescriptor(jobId).files)
    }

    @Test fun independentCompletionReadbackChecksIdentityIndexTotalsAndVerifiedFlags() {
        prepare(); store.page(jobId, 0, entries, false)
        entries.forEach { store.content(jobId, it.id).writeText(payloads[it.id.toInt()]); store.markVerified(jobId, it.id) }
        val expected = requireNotNull(store.job(jobId))
        val attempt = java.util.UUID.randomUUID().toString()
        assertEquals(BootstrapCompletionState.NOT_READY, store.completion(jobId, expected, attempt))
        store.finish(jobId, attempt)
        assertEquals(BootstrapCompletionState.READY, store.completion(jobId, expected, attempt))
        database { it.execSQL("UPDATE entries SET verified=0 WHERE ordinal=1") }
        assertEquals(BootstrapCompletionState.UNKNOWN, store.completion(jobId, expected, attempt))
        database { it.execSQL("UPDATE entries SET verified=1 WHERE ordinal=1"); it.execSQL("UPDATE jobs SET bytes=bytes+1") }
        assertEquals(BootstrapCompletionState.UNKNOWN, store.completion(jobId, expected, attempt))
        database { it.execSQL("UPDATE jobs SET bytes=bytes-1"); it.execSQL("UPDATE entries SET canonical=? WHERE ordinal=1", arrayOf(entries[1].copy(digest = BootstrapFiles.digest("changed".toByteArray())).canonical())) }
        assertEquals(BootstrapCompletionState.UNKNOWN, store.completion(jobId, expected, attempt))
        database { it.execSQL("UPDATE entries SET canonical=? WHERE ordinal=1", arrayOf(entries[1].canonical())); it.execSQL("UPDATE jobs SET snapshot='changed'") }
        assertEquals(BootstrapCompletionState.UNKNOWN, store.completion(jobId, expected, attempt))
    }

    @Test fun changedVerifiedBlobAndCancelledCopyNeverValidateAnImportOrTouchOldData() {
        val old = File(context.filesDir, "old-data/card.json").apply { parentFile!!.mkdirs(); writeText("keep old data") }
        storeAll(); reopen()
        val interrupted = File(context.filesDir, "cancelled-copy")
        var checks = 0
        val cancelled = rejects { store.materializeVerified(jobId, interrupted) { if (++checks == 4) error("injected cancellation") } }
        assertEquals("injected cancellation", cancelled.message); assertEquals(4, checks)
        rejects { store.verifyMaterialized(jobId, interrupted) }
        store.content(jobId, 0).writeText("tampered blob"); reopen()
        val bad = File(context.filesDir, "tampered-copy")
        rejects { store.materializeVerified(jobId, bad) }
        assertFalse(File(bad, "Data/card.json").exists())
        assertEquals("keep old data", old.readText())
    }
}
