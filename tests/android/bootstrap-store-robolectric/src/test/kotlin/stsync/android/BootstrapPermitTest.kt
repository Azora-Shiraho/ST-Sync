package stsync.android

import android.content.Context
import android.content.ContextWrapper
import android.database.DatabaseErrorHandler
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteException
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
import java.util.UUID
import java.util.concurrent.Callable
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit

/** Host-side native SQLite evidence, not device or process-death coverage. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
@SQLiteMode(SQLiteMode.Mode.NATIVE)
class BootstrapPermitTest {
    private lateinit var root: File
    private lateinit var context: Context
    private lateinit var store: InstanceBootstrapStore
    private val jobId = "permit-job"
    private val attempt = "00000000-0000-4000-8000-000000000001"
    private val payloads = linkedMapOf(
        "data/card.json" to "{\"name\":\"isolated card\"}",
        "package-lock.json" to "{\"lockfileVersion\":3}",
        "package.json" to "{\"name\":\"isolated-source\"}",
        "server.js" to "console.log('isolated fixture');",
    )
    private val entries get() = payloads.entries.mapIndexed { index, item ->
        BootstrapProtocol.Entry(index.toLong(), item.key, if (item.key.startsWith("data/")) "user_data" else "source",
            "object-$index", item.value.toByteArray().size.toLong(), BootstrapFiles.digest(item.value.toByteArray()))
    }
    private val indexDigest get() = BootstrapFiles.digest(entries.joinToString("") { it.canonical() + "\n" }.toByteArray())
    private val scope get() = BootstrapProtocol.Scope("peer", jobId, "mapping", "root", "", setOf("source", "user_data"),
        1024 * 1024, 1024 * 1024, 1)

    @Before fun setup() {
        assertFalse("The production capability must remain disabled", BootstrapProtocol.RELEASE_ENABLED)
        root = Files.createTempDirectory("stsync-bootstrap-permit-").toFile()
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
    private fun database(action: (SQLiteDatabase) -> Unit) {
        SQLiteDatabase.openDatabase(context.getDatabasePath("instance-bootstrap.db").path, null, SQLiteDatabase.OPEN_READWRITE).use(action)
    }
    private fun permitCount(): Long {
        var count = -1L
        database { db -> db.rawQuery("SELECT COUNT(*) FROM completion_permits WHERE job=?", arrayOf(jobId)).use {
            assertTrue(it.moveToFirst()); count = it.getLong(0)
        } }
        return count
    }
    private fun rejects(action: () -> Unit): Exception {
        var failure: Exception? = null
        try { action() } catch (error: Exception) { failure = error }
        assertNotNull("Expected operation to reject", failure)
        return requireNotNull(failure)
    }
    private fun receiveAll(): InstanceBootstrapStore.Job {
        store.create(scope)
        store.ready(jobId, "snapshot", entries.size.toLong(), entries.sumOf { it.size }, indexDigest)
        store.page(jobId, 0, entries, false)
        entries.forEach { entry ->
            store.content(jobId, entry.id).writeText(payloads.getValue(entry.path))
            store.markVerified(jobId, entry.id)
        }
        return requireNotNull(store.job(jobId))
    }
    private fun authorizeAll(): InstanceBootstrapStore.Job {
        val expected = receiveAll()
        store.finish(jobId, attempt)
        assertEquals(BootstrapCompletionState.READY, store.completion(jobId, expected, attempt))
        store.authorize(jobId, expected, attempt)
        assertTrue(store.authorized(jobId, attempt))
        return expected
    }
    private fun fixtureProjection(directory: File, dataOnly: Boolean = false): File {
        assertTrue(directory.mkdirs())
        payloads.forEach { (path, content) ->
            val relative = if (dataOnly) bootstrapDataRelative(path) else path
            if (relative != null) File(directory, relative).apply { parentFile!!.mkdirs(); writeText(content) }
        }
        return directory
    }
    private fun assertAllExportsReject(candidate: InstanceBootstrapStore = store, targetJobId: String = jobId) {
        val base = File(context.filesDir, "rejected-${UUID.randomUUID()}")
        assertTrue(base.mkdirs())
        val source = fixtureProjection(File(base, "existing-source"))
        val data = fixtureProjection(File(base, "existing-data"), true)
        rejects { candidate.verifiedDescriptor(targetJobId) }
        rejects { candidate.materializeVerified(targetJobId, File(base, "new-source")) }
        rejects { candidate.materializeData(targetJobId, File(base, "new-data")) }
        rejects { candidate.verifyMaterialized(targetJobId, source) }
        rejects { candidate.verifyData(targetJobId, data) }
        assertFalse("Denied export must not create its destination", File(base, "new-source").exists())
        assertFalse("Denied data export must not create its destination", File(base, "new-data").exists())
        assertEquals(payloads.getValue("server.js"), File(source, "server.js").readText())
        assertEquals(payloads.getValue("data/card.json"), File(data, "card.json").readText())
    }
    private fun assertFrozen(expected: InstanceBootstrapStore.Job, token: String) {
        val before = store.job(jobId)
        rejects { store.state(jobId, "cancelled") }
        rejects { store.state(jobId, "ready_for_import") }
        rejects { store.ready(jobId, expected.snapshot, expected.files, expected.bytes, expected.indexDigest) }
        rejects { store.page(jobId, 0, entries, false) }
        rejects { store.markVerified(jobId, 0) }
        rejects { store.finish(jobId, token) }
        rejects { store.finish(jobId, "00000000-0000-4000-8000-000000000002") }
        rejects { store.create(scope) }
        assertEquals(before, store.job(jobId))
    }

    @Test fun candidateCommitAloneNeverGrantsExportAcrossStoresAndReconstruction() {
        val expected = receiveAll()
        store.finish(jobId, attempt)
        assertEquals("completion_pending", store.job(jobId)!!.state)
        assertEquals(attempt, store.job(jobId)!!.completionAttempt)
        assertEquals(0L, permitCount())
        assertEquals(BootstrapCompletionState.READY, store.completion(jobId, expected, attempt))
        assertFalse(store.authorized(jobId, attempt))
        assertAllExportsReject()
        InstanceBootstrapStore(context).use { other ->
            assertEquals(BootstrapCompletionState.READY, other.completion(jobId, expected, attempt))
            assertFalse(other.authorized(jobId, attempt)); assertAllExportsReject(other)
        }
        reopen()
        assertEquals(0L, permitCount()); assertAllExportsReject(); assertFrozen(expected, attempt)
    }

    @Test fun authorizationPersistsAndAllowsIndependentSourceAndDataCopies() {
        val expected = authorizeAll()
        assertEquals(1L, permitCount())
        reopen()
        assertEquals("ready_for_import", store.job(jobId)!!.state)
        assertTrue(store.authorized(jobId, attempt)); assertFalse(store.authorized(jobId, "00000000-0000-4000-8000-000000000003"))
        assertEquals(entries.size.toLong(), store.verifiedDescriptor(jobId).files)
        val source = store.materializeVerified(jobId, File(context.filesDir, "authorized-source"))
        val data = store.materializeData(jobId, File(context.filesDir, "authorized-data"))
        store.verifyMaterialized(jobId, source); store.verifyData(jobId, data)
        assertEquals(payloads.getValue("server.js"), File(source, "server.js").readText())
        assertEquals(payloads.getValue("data/card.json"), File(data, "card.json").readText())
        val before = store.job(jobId)
        store.authorize(jobId, expected, attempt)
        assertEquals(before, store.job(jobId)); assertEquals(1L, permitCount())
        rejects { store.authorize(jobId, expected, "00000000-0000-4000-8000-000000000003") }
        assertFrozen(expected, attempt)
        reopen(); assertTrue(store.authorized(jobId, attempt))
    }

    @Test fun authorizationInsertAbortRollsBackReadinessAndNeverCreatesPermit() {
        val expected = receiveAll(); store.finish(jobId, attempt)
        database { it.execSQL("CREATE TRIGGER permit_abort BEFORE INSERT ON completion_permits BEGIN SELECT RAISE(ABORT, 'injected permit failure'); END") }
        val failure = rejects { store.authorize(jobId, expected, attempt) }
        assertTrue(failure is SQLiteException)
        assertTrue(failure.message.orEmpty().contains("injected permit failure"))
        reopen()
        assertEquals("completion_pending", store.job(jobId)!!.state)
        assertEquals(0L, permitCount()); assertFalse(store.authorized(jobId, attempt)); assertAllExportsReject()
        database { it.execSQL("DROP TRIGGER permit_abort") }
        store.authorize(jobId, expected, attempt)
        reopen(); assertTrue(store.authorized(jobId, attempt)); assertEquals(1L, permitCount())
    }

    @Test fun uncommittedPermitOnTheActualStoreWriterNeverAuthorizesExports() {
        authorizeAll()
        // Reflection obtains the real helper-owned writer; no database is replaced.
        val field = InstanceBootstrapStore::class.java.getDeclaredField("openedDatabase")
        field.isAccessible = true
        val writer = requireNotNull(field.get(store) as? SQLiteDatabase)
        assertTrue(writer.isOpen)
        val permit = writer.rawQuery("SELECT job,attempt,version,binding FROM completion_permits WHERE job=?", arrayOf(jobId)).use {
            assertTrue(it.moveToFirst())
            arrayOf<Any>(it.getString(0), it.getString(1), it.getInt(2), it.getString(3))
        }
        // Preserve a valid binding, but leave the committed fixture unauthorized.
        writer.execSQL("DELETE FROM completion_permits WHERE job=?", arrayOf(jobId))
        writer.execSQL("UPDATE jobs SET state='completion_pending' WHERE id=?", arrayOf(jobId))
        assertTrue("This isolation test requires actual WAL support", writer.enableWriteAheadLogging())
        writer.rawQuery("PRAGMA journal_mode", null).use {
            assertTrue(it.moveToFirst()); assertEquals("wal", it.getString(0).lowercase())
        }
        assertFalse(store.authorized(jobId, attempt))
        writer.beginTransactionNonExclusive()
        try {
            writer.execSQL("INSERT INTO completion_permits (job,attempt,version,binding) VALUES (?,?,?,?)", permit)
            writer.execSQL("UPDATE jobs SET state='ready_for_import' WHERE id=?", arrayOf(jobId))
            assertTrue(writer.inTransaction())
            writer.rawQuery("SELECT state FROM jobs WHERE id=?", arrayOf(jobId)).use {
                assertTrue(it.moveToFirst()); assertEquals("ready_for_import", it.getString(0))
            }
            writer.rawQuery("SELECT COUNT(*) FROM completion_permits WHERE job=?", arrayOf(jobId)).use {
                assertTrue(it.moveToFirst()); assertEquals(1L, it.getLong(0))
            }
            // The separate native connection must see the committed pending row,
            // not just fail to open. This rules out a lock-error-only false positive.
            SQLiteDatabase.openDatabase(context.getDatabasePath("instance-bootstrap.db").path, null, SQLiteDatabase.OPEN_READONLY).use { reader ->
                reader.rawQuery("SELECT state FROM jobs WHERE id=?", arrayOf(jobId)).use {
                    assertTrue(it.moveToFirst()); assertEquals("completion_pending", it.getString(0))
                }
                reader.rawQuery("SELECT COUNT(*) FROM completion_permits WHERE job=?", arrayOf(jobId)).use {
                    assertTrue(it.moveToFirst()); assertEquals(0L, it.getLong(0))
                }
            }
            // Same-store calls are essential: using its own writer for authority
            // would expose the uncommitted valid permit and make these turn red.
            assertFalse(store.authorized(jobId, attempt))
            assertAllExportsReject(store)
            InstanceBootstrapStore(context).use { other ->
                assertFalse(other.authorized(jobId, attempt)); assertAllExportsReject(other)
            }
        } finally {
            // No setTransactionSuccessful: the injected authorization rolls back.
            writer.endTransaction()
        }
        reopen()
        assertEquals("completion_pending", store.job(jobId)!!.state)
        assertEquals(0L, permitCount()); assertFalse(store.authorized(jobId, attempt))
        assertAllExportsReject()
    }

    @Test fun changingAnyBoundJobFieldRejectsExportsAndRestoringItRestoresAuthority() {
        authorizeAll()
        val originals = linkedMapOf<String, Any>()
        val textColumns = setOf("scope", "snapshot", "index_digest", "completion_attempt")
        val columns = textColumns.toList() + listOf("files", "bytes", "next_page", "received_files", "received_bytes", "sealed")
        database { db -> db.rawQuery("SELECT ${columns.joinToString(",")} FROM jobs WHERE id=?", arrayOf(jobId)).use { cursor ->
            assertTrue(cursor.moveToFirst())
            columns.forEachIndexed { index, name -> originals[name] = if (name in textColumns) cursor.getString(index) else cursor.getLong(index) }
        } }
        val mutations = mutableListOf<Triple<String, String, Any>>()
        val scopeChanges = linkedMapOf<String, Any>(
            "peer" to "different-peer", "job" to "different-job", "mapping" to "different-mapping",
            "root" to "different-root", "source" to "different-source", "categories" to JSONArray(listOf("source")),
            "max_bytes" to "2097152", "max_file_bytes" to "2097152", "reserve_bytes" to "2",
        )
        scopeChanges.forEach { (key, value) ->
            mutations += Triple("scope.$key", "scope", JSONObject(originals.getValue("scope") as String).put(key, value).toString())
        }
        mutations += Triple("snapshot", "snapshot", "different-snapshot")
        mutations += Triple("index_digest", "index_digest", BootstrapFiles.digest("different-index".toByteArray()))
        mutations += Triple("completion_attempt", "completion_attempt", "00000000-0000-4000-8000-000000000006")
        listOf("files", "bytes", "next_page", "received_files", "received_bytes").forEach { column ->
            mutations += Triple(column, column, (originals.getValue(column) as Long) + 1)
        }
        mutations += Triple("sealed", "sealed", 0L)
        for ((label, column, value) in mutations) {
            assertTrue("Valid baseline before $label", store.authorized(jobId, attempt))
            database { it.execSQL("UPDATE jobs SET $column=? WHERE id=?", arrayOf(value, jobId)) }
            try {
                assertFalse("Changed $label must invalidate the permit", store.authorized(jobId, attempt))
                assertAllExportsReject()
                reopen()
                assertFalse("Changed $label must remain invalid after reconstruction", store.authorized(jobId, attempt))
                assertAllExportsReject()
            } finally {
                database { it.execSQL("UPDATE jobs SET $column=? WHERE id=?", arrayOf(originals.getValue(column), jobId)) }
            }
            assertTrue("Restoring $label must restore the valid fixture", store.authorized(jobId, attempt))
            assertEquals(entries.size.toLong(), store.verifiedDescriptor(jobId).files)
        }
    }

    @Test fun copyingValidPermitToAnotherCompleteJobCannotAuthorizeThatJob() {
        authorizeAll()
        val secondJob = "second-permit-job"
        val secondScope = scope.copy(job = secondJob, peer = "second-peer")
        store.create(secondScope)
        store.ready(secondJob, "second-snapshot", entries.size.toLong(), entries.sumOf { it.size }, indexDigest)
        store.page(secondJob, 0, entries, false)
        entries.forEach { entry ->
            store.content(secondJob, entry.id).writeText(payloads.getValue(entry.path))
            store.markVerified(secondJob, entry.id)
        }
        val expected = requireNotNull(store.job(secondJob))
        // Even the same attempt and identical contents cannot transfer a permit.
        store.finish(secondJob, attempt)
        assertEquals(BootstrapCompletionState.READY, store.completion(secondJob, expected, attempt))
        database { db ->
            db.execSQL("INSERT INTO completion_permits (job,attempt,version,binding) SELECT ?,attempt,version,binding FROM completion_permits WHERE job=?", arrayOf(secondJob, jobId))
            db.execSQL("UPDATE jobs SET state='ready_for_import' WHERE id=?", arrayOf(secondJob))
            db.rawQuery("SELECT COUNT(*) FROM completion_permits WHERE job=?", arrayOf(secondJob)).use {
                assertTrue(it.moveToFirst()); assertEquals(1L, it.getLong(0))
            }
        }
        assertTrue("The original permit remains valid", store.authorized(jobId, attempt))
        assertFalse(store.authorized(secondJob, attempt))
        assertAllExportsReject(targetJobId = secondJob)
        reopen()
        assertTrue(store.authorized(jobId, attempt)); assertFalse(store.authorized(secondJob, attempt))
        assertAllExportsReject(targetJobId = secondJob)
        // Replace only the corrupt fixture state, then exercise real T2 as a
        // positive control: the second job itself is complete and importable.
        database { db ->
            db.execSQL("DELETE FROM completion_permits WHERE job=?", arrayOf(secondJob))
            db.execSQL("UPDATE jobs SET state='completion_pending' WHERE id=?", arrayOf(secondJob))
        }
        store.authorize(secondJob, expected, attempt)
        assertTrue(store.authorized(secondJob, attempt))
        val source = store.materializeVerified(secondJob, File(context.filesDir, "second-authorized-source"))
        val data = store.materializeData(secondJob, File(context.filesDir, "second-authorized-data"))
        store.verifyMaterialized(secondJob, source); store.verifyData(secondJob, data)
    }

    private fun corruptPermit(sql: String) {
        authorizeAll()
        // Independent SQLite access corrupts only this disposable fixture.
        database { it.execSQL(sql, arrayOf(jobId)) }
        assertFalse(store.authorized(jobId, attempt)); assertAllExportsReject()
        reopen(); assertFalse(store.authorized(jobId, attempt)); assertAllExportsReject()
    }
    @Test fun mismatchedPermitAttemptRejectsEveryExport() = corruptPermit("UPDATE completion_permits SET attempt='other' WHERE job=?")
    @Test fun mismatchedPermitBindingRejectsEveryExport() = corruptPermit("UPDATE completion_permits SET binding='corrupt' WHERE job=?")
    @Test fun unknownPermitVersionRejectsEveryExport() = corruptPermit("UPDATE completion_permits SET version=999 WHERE job=?")
    @Test fun missingPermitRejectsEveryExport() = corruptPermit("DELETE FROM completion_permits WHERE job=?")

    @Test fun competingStoreCandidatesHaveExactlyOneWinnerAndCannotDowngradeAuthorization() {
        val expected = receiveAll()
        InstanceBootstrapStore(context).use { other ->
            // Open both helpers before the barrier so the race is between T1 transactions.
            assertEquals(expected, other.job(jobId))
            val ready = CountDownLatch(2); val start = CountDownLatch(1)
            val pool = Executors.newFixedThreadPool(2)
            try {
                val futures = listOf(store to "00000000-0000-4000-8000-000000000004", other to "00000000-0000-4000-8000-000000000005").map { (writer, token) ->
                    pool.submit(Callable {
                        ready.countDown(); check(start.await(10, TimeUnit.SECONDS))
                        token to runCatching { writer.finish(jobId, token) }.isSuccess
                    })
                }
                assertTrue(ready.await(10, TimeUnit.SECONDS)); start.countDown()
                val results = futures.map { it.get(20, TimeUnit.SECONDS) }
                assertEquals("Only one T1 may claim the frozen candidate", 1, results.count { it.second })
                val winner = results.single { it.second }.first
                val loser = results.single { !it.second }.first
                assertEquals(winner, store.job(jobId)!!.completionAttempt)
                assertEquals(0L, permitCount())
                rejects { other.authorize(jobId, expected, loser) }
                store.authorize(jobId, expected, winner)
                rejects { other.state(jobId, "interrupted") }
                rejects { other.finish(jobId, loser) }
                assertFrozen(expected, winner)
                reopen(); assertTrue(store.authorized(jobId, winner)); assertEquals(1L, permitCount())
            } finally {
                start.countDown(); pool.shutdownNow(); assertTrue(pool.awaitTermination(10, TimeUnit.SECONDS))
            }
        }
    }

    @Test fun realAdapterCannotTrustPreparedMarkerAfterPermitIsMissing() {
        authorizeAll()
        val prepared = BootstrapImportAdapter(context).prepare(jobId)
        assertTrue(File(prepared.sourceDirectory.parentFile, "prepared.json").isFile)
        assertEquals(prepared.attemptId, BootstrapImportAdapter(context).reopen(jobId, prepared.attemptId).attemptId)
        database { it.execSQL("DELETE FROM completion_permits WHERE job=?", arrayOf(jobId)) }
        reopen()
        val imports = File(context.filesDir, "embedded/bootstrap-imports")
        val before = imports.list()!!.toSet()
        rejects { BootstrapImportAdapter(context).prepare(jobId) }
        rejects { BootstrapImportAdapter(context).reopen(jobId, prepared.attemptId) }
        rejects { BootstrapImportAdapter(context).reopen(jobId, prepared.attemptId, true) }
        assertEquals(before, imports.list()!!.toSet())
        assertEquals(payloads.getValue("server.js"), File(prepared.sourceDirectory, "server.js").readText())
        assertEquals(payloads.getValue("data/card.json"), File(prepared.dataDirectory, "card.json").readText())
    }

    @Test fun realVersionOneReadyDatabaseMigratesWithoutGrantingAnExportPermit() {
        store.close()
        // Build the old on-disk schema directly, without a store fake or a v2 downgrade.
        SQLiteDatabase.openOrCreateDatabase(context.getDatabasePath("instance-bootstrap.db"), null).use { db ->
            db.execSQL("CREATE TABLE jobs (id TEXT PRIMARY KEY, scope TEXT NOT NULL, snapshot TEXT NOT NULL DEFAULT '', state TEXT NOT NULL, files INTEGER NOT NULL DEFAULT 0, bytes INTEGER NOT NULL DEFAULT 0, index_digest TEXT NOT NULL DEFAULT '', next_page INTEGER NOT NULL DEFAULT 0, received_files INTEGER NOT NULL DEFAULT 0, received_bytes INTEGER NOT NULL DEFAULT 0, sealed INTEGER NOT NULL DEFAULT 0)")
            db.execSQL("CREATE TABLE entries (job TEXT NOT NULL, ordinal INTEGER NOT NULL, path TEXT NOT NULL, canonical TEXT NOT NULL, verified INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(job,ordinal), UNIQUE(job,path))")
            db.execSQL("CREATE TABLE paths (job TEXT NOT NULL, folded TEXT NOT NULL, original TEXT NOT NULL, file INTEGER NOT NULL, PRIMARY KEY(job,folded))")
            db.execSQL("CREATE TABLE pages (job TEXT NOT NULL, sequence INTEGER NOT NULL, digest TEXT NOT NULL, PRIMARY KEY(job,sequence))")
            val encodedScope = JSONObject().put("peer", scope.peer).put("job", scope.job).put("mapping", scope.mapping)
                .put("root", scope.root).put("source", scope.sourceRelative).put("categories", JSONArray(scope.categories.sorted()))
                .put("reserve_bytes", scope.reserveBytes.toString()).put("max_bytes", scope.maxBytes.toString())
                .put("max_file_bytes", scope.maxFileBytes.toString()).toString()
            val bytes = entries.sumOf { it.size }
            db.execSQL("INSERT INTO jobs (id,scope,snapshot,state,files,bytes,index_digest,next_page,received_files,received_bytes,sealed) VALUES (?,?,?,'ready_for_import',?,?,?,1,?,?,1)",
                arrayOf(jobId, encodedScope, "snapshot", entries.size, bytes, indexDigest, entries.size, bytes))
            val reserved = mutableSetOf<String>()
            entries.forEach { entry ->
                db.execSQL("INSERT INTO entries (job,ordinal,path,canonical,verified) VALUES (?,?,?,?,1)", arrayOf(jobId, entry.id, entry.path, entry.canonical()))
                val components = entry.path.split('/')
                components.indices.forEach { index ->
                    val original = components.take(index + 1).joinToString("/")
                    if (reserved.add(original)) db.execSQL("INSERT INTO paths (job,folded,original,file) VALUES (?,?,?,?)",
                        arrayOf(jobId, BootstrapFiles.collisionKey(original), original, if (index == components.lastIndex) 1 else 0))
                }
                File(context.filesDir, "instance-bootstrap/${BootstrapFiles.isolatedJobName(scope.peer, jobId)}/${entry.id}.blob")
                    .apply { parentFile!!.mkdirs(); writeText(payloads.getValue(entry.path)) }
            }
            val pageDigest = BootstrapFiles.digest((entries.joinToString("\n") { it.canonical() } + "\nfalse").toByteArray())
            db.execSQL("INSERT INTO pages (job,sequence,digest) VALUES (?,0,?)", arrayOf(jobId, pageDigest))
            db.version = 1
        }
        store = InstanceBootstrapStore(context)
        assertEquals("ready_for_import", store.job(jobId)!!.state)
        assertEquals("", store.job(jobId)!!.completionAttempt)
        database { assertEquals(3, it.version) }
        assertEquals(0L, permitCount()); assertFalse(store.authorized(jobId, attempt)); assertAllExportsReject()
        reopen(); assertEquals(0L, permitCount()); assertAllExportsReject()
    }
}
