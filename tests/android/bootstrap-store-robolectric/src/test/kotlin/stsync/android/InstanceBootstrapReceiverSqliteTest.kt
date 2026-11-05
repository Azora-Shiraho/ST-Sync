package stsync.android

import android.content.ContextWrapper
import android.database.DatabaseErrorHandler
import android.database.sqlite.SQLiteDatabase
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.annotation.SQLiteMode
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

private data class SqliteSent(val type: Int, val job: String, val body: JSONObject) {
    val b: JSONObject get() = body.getJSONObject("bootstrap")
    val op: String get() = b.getString("op")
}
private class SqliteTransport(override val peerId: String = "peer") : InstanceBootstrapReceiver.Transport {
    val sent = LinkedBlockingQueue<SqliteSent>()
    override fun sendControl(type: Int, taskId: String, extra: JSONObject) {
        sent.put(SqliteSent(type, taskId, JSONObject(extra.toString())))
    }
    fun take(op: String): SqliteSent {
        val message = sent.poll(10, TimeUnit.SECONDS) ?: error("No $op from receiver")
        assertEquals(op, message.op)
        return message
    }
}

private class SqliteReceiverSession(contents: List<String> = listOf("first content", "second content")) : AutoCloseable {
    val root = Files.createTempDirectory("stsync-receiver-sqlite-").toFile()
    val context = object : ContextWrapper(RuntimeEnvironment.getApplication()) {
        override fun getFilesDir() = File(root, "files").apply { mkdirs() }
        override fun getDatabasePath(name: String) = File(root, "databases/$name").apply { parentFile!!.mkdirs() }
        override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?) =
            SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name), factory)
        override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?, errorHandler: DatabaseErrorHandler?) =
            SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name).path, factory, errorHandler)
    }
    val payloads = contents.map { it.toByteArray() }
    val entries = payloads.mapIndexed { index, bytes -> BootstrapProtocol.Entry(index.toLong(), "file$index.txt", "source",
        "object-$index", bytes.size.toLong(), BootstrapFiles.digest(bytes)) }
    val indexDigest = BootstrapFiles.digest(entries.joinToString("") { it.canonical() + "\n" }.toByteArray())
    private val old = mapOf("old-source/server.js" to "old source", "old-data/card.json" to "old user data", "active-target.json" to "old identity")
    var store = InstanceBootstrapStore(context)
    var transport = SqliteTransport()
    private var closed = CountDownLatch(1)
    @Volatile private var closeFailure: Throwable? = null
    val stateWrites = AtomicInteger()
    val completionReads = AtomicInteger()
    var afterFinish: (() -> Unit)? = null
    var afterAuthorize: (() -> Unit)? = null
    var beforeFinalCheck: (() -> Unit)? = null
    var afterFinalCheck: (() -> Unit)? = null
    private fun receiver(): InstanceBootstrapReceiver {
        val database = BootstrapReceiveDatabase(store)
        // Every metadata operation goes to the real SQLite store. Hooks only
        // observe completion/closure; no store result or state is simulated.
        val observed = object : BootstrapReceiveStore by database {
            override fun state(id: String, state: String) {
                stateWrites.incrementAndGet(); database.state(id, state)
            }
            override fun completion(id: String, expected: InstanceBootstrapStore.Job, attempt: String): BootstrapCompletionState {
                completionReads.incrementAndGet(); return database.completion(id, expected, attempt)
            }
            override fun authorize(id: String, expected: InstanceBootstrapStore.Job, attempt: String) {
                database.authorize(id, expected, attempt)
                afterAuthorize?.invoke()
            }
            override fun finish(id: String, attempt: String, checkCancelled: () -> Unit) {
                var checks = 0
                database.finish(id, attempt) {
                    if (++checks == 2) beforeFinalCheck?.invoke()
                    checkCancelled()
                    if (checks == 2) afterFinalCheck?.invoke()
                }
                afterFinish?.invoke()
            }
            override fun close() {
                try { database.close() } catch (error: Throwable) { closeFailure = error; throw error }
                finally { closed.countDown() }
            }
        }
        return InstanceBootstrapReceiver(context.filesDir, observed) { true }
    }
    var receiver = receiver()
    lateinit var token: BootstrapAuthority.Connection
    var id = ""
    init {
        assertFalse(BootstrapProtocol.RELEASE_ENABLED)
        old.forEach { (path, text) -> File(context.filesDir, path).apply { parentFile!!.mkdirs(); writeText(text) } }
        token = receiver.attach(transport, setOf(BootstrapProtocol.CAPABILITY))
    }
    fun await(message: String, condition: () -> Boolean) {
        val end = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
        while (!condition() && System.nanoTime() < end) Thread.sleep(1)
        assertTrue("$message; current state: ${receiver.stateFlow.value}", condition())
    }
    fun phase(phase: String) = await("Expected $phase") { receiver.stateFlow.value.phase == phase }
    fun failed(phase: String = "failed", detail: String? = null) {
        await("Expected inactive $phase") { receiver.stateFlow.value.phase == phase && !receiver.isActive() }
        assertEquals(phase, store.job(id)!!.state)
        if (detail != null) assertTrue(receiver.stateFlow.value.detail, receiver.stateFlow.value.detail.contains(detail))
        val failure = runCatching { store.verifiedDescriptor(id) }.exceptionOrNull()
        assertTrue("Failure must not yield an import descriptor", failure is IllegalArgumentException)
        oldUnchanged()
    }
    fun start() {
        id = receiver.start("mapping", "root", "", setOf("source"), 1, true)
        transport.take("prepare")
    }
    fun message(op: String, extra: JSONObject = JSONObject()) = JSONObject().put("task_id", id).put("bootstrap",
        JSONObject().put("version", 1).put("op", op).put("job_id", id).put("mapping_id", "mapping")
            .put("root_id", "root").put("snapshot_id", "snapshot").also { b -> extra.keys().forEach { b.put(it, extra.get(it)) } })
    private fun summary() = JSONObject().put("scope_digest", store.job(id)!!.scope.digest()).put("index_digest", indexDigest)
        .put("total_files", entries.size.toString()).put("total_bytes", payloads.sumOf { it.size.toLong() }.toString())
    fun ready() { receiver.onControl(token, 13, message("ready", summary())) }
    fun page(sequence: Long = 0, items: List<BootstrapProtocol.Entry> = entries, more: Boolean = false) {
        receiver.onControl(token, 7, message("page", JSONObject().put("sequence", sequence.toString()).put("more", more)
            .put("entries", JSONArray(items.map { it.json() }))))
    }
    fun receiving(): SqliteSent { start(); ready(); transport.take("page_request"); page(); return transport.take("file_request") }
    fun chunk(request: SqliteSent, bytes: ByteArray, sequence: Int = 0) {
        receiver.onChunk(token, request.b.getInt("stream_id"), sequence, bytes)
        val ack = transport.take("file_ack")
        assertEquals(request.b.getInt("stream_id"), ack.b.getInt("stream_id"))
    }
    fun end(request: SqliteSent) {
        receiver.onControl(token, 10, message("file_end", JSONObject().put("entry", request.b.getJSONObject("entry")).put("stream_id", request.b.getInt("stream_id"))))
    }
    fun file(request: SqliteSent) {
        val ordinal = request.b.getJSONObject("entry").getString("entry_id").toInt()
        if (payloads[ordinal].isNotEmpty()) chunk(request, payloads[ordinal])
        end(request); transport.take("file_verified")
    }
    fun allFiles(first: SqliteSent) { file(first); repeat(entries.size - 1) { file(transport.take("file_request")) }; transport.take("finish") }
    fun complete() { receiver.onControl(token, 13, message("complete", summary())) }
    fun successful() {
        phase("ready_for_import"); assertFalse(receiver.isActive())
        assertEquals("ready_for_import", store.job(id)!!.state)
        assertEquals(entries.size.toLong(), store.verifiedDescriptor(id).files)
        assertEquals(payloads.sumOf { it.size.toLong() }, receiver.stateFlow.value.verifiedBytes)
        oldUnchanged()
    }
    fun sql(sql: String) { database { it.execSQL(sql) } }
    fun database(action: (SQLiteDatabase) -> Unit) {
        SQLiteDatabase.openDatabase(context.getDatabasePath("instance-bootstrap.db").path, null, SQLiteDatabase.OPEN_READWRITE).use(action)
    }
    fun counts(): List<Long> = buildList {
        database { db -> listOf("entries", "paths", "pages").forEach { table ->
            db.rawQuery("SELECT COUNT(*) FROM $table", null).use { assertTrue(it.moveToFirst()); add(it.getLong(0)) }
        } }
    }
    private fun stop() {
        receiver.shutdown(); assertTrue("Receiver did not close its real store", closed.await(10, TimeUnit.SECONDS)); assertTrue(receiver.awaitStopped())
        assertNull("Store close failed", closeFailure)
    }
    fun reopen() {
        stop(); store = InstanceBootstrapStore(context); closed = CountDownLatch(1); closeFailure = null
        afterFinish = null; afterAuthorize = null; beforeFinalCheck = null; afterFinalCheck = null; transport = SqliteTransport(); receiver = receiver()
        token = receiver.attach(transport, setOf(BootstrapProtocol.CAPABILITY))
    }
    fun resume() {
        receiver.resume(id); val request = transport.take("resume")
        assertEquals("snapshot", request.b.getString("snapshot_id")); ready()
    }
    fun oldUnchanged() { old.forEach { (path, text) -> assertEquals(text, File(context.filesDir, path).readText()) } }
    override fun close() { stop(); oldUnchanged(); root.deleteRecursively() }
}

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
@SQLiteMode(SQLiteMode.Mode.NATIVE)
class InstanceBootstrapReceiverSqliteTest {
    @Test fun receiverAndRealDatabaseCompleteFilesOnlyAfterTerminalReceipt() {
        SqliteReceiverSession(listOf("content", "")).use { s ->
            s.allFiles(s.receiving()); s.phase("verifying")
            assertNotEquals("ready_for_import", s.store.job(s.id)!!.state)
            assertTrue(s.entries.all { s.store.verified(s.id, it.id) })
            s.complete(); s.successful()
            s.reopen(); assertEquals("ready_for_import", s.store.job(s.id)!!.state)
            val target = File(s.context.filesDir, "fresh-import")
            s.store.materializeVerified(s.id, target); s.store.verifyMaterialized(s.id, target)
        }
    }

    @Test fun cancelledPartialFileAndLateChunkRecoverThroughNewReceiverAndNewSqliteHelper() {
        SqliteReceiverSession().use { s ->
            s.file(s.receiving()); val second = s.transport.take("file_request")
            val prefix = s.payloads[1].copyOfRange(0, 2)
            s.chunk(second, prefix); s.receiver.cancel(); s.failed("cancelled")
            assertFalse(s.receiver.ownsStream(second.b.getInt("stream_id")))
            assertTrue(s.receiver.stateFlow.value.available)
            s.receiver.onChunk(s.token, second.b.getInt("stream_id"), 1, s.payloads[1].copyOfRange(2, s.payloads[1].size))
            assertTrue(s.receiver.awaitIdle())
            s.token = s.receiver.attach(s.transport, emptySet())
            s.await("Late chunk must be consumed before the FIFO availability barrier") { !s.receiver.stateFlow.value.available }
            assertArrayEquals(prefix, s.store.content(s.id, 1, true).readBytes())
            s.reopen()
            assertEquals("cancelled", s.store.job(s.id)!!.state)
            assertTrue(s.store.verified(s.id, 0)); assertFalse(s.store.verified(s.id, 1))
            s.resume(); val resumed = s.transport.take("file_request")
            assertEquals("1", resumed.b.getJSONObject("entry").getString("entry_id"))
            assertEquals(0L, s.store.content(s.id, 1, true).length())
            s.file(resumed); s.transport.take("finish"); s.complete(); s.successful()
        }
    }

    @Test fun sqlitePageAbortFailsReceiverAndResumesAtUncommittedPageAfterReopen() {
        SqliteReceiverSession(listOf("a", "b", "c")).use { s ->
            s.start(); s.ready(); s.transport.take("page_request")
            s.page(items = s.entries.take(1), more = true); s.transport.take("page_request")
            val before = s.counts()
            s.page(items = s.entries.take(1), more = true); s.transport.take("page_request")
            assertEquals(before, s.counts())
            s.sql("CREATE TRIGGER receiver_page_abort BEFORE INSERT ON entries WHEN NEW.ordinal=2 BEGIN SELECT RAISE(ABORT, 'receiver page abort'); END")
            s.page(1, s.entries.drop(1)); s.failed(detail = "receiver page abort")
            assertEquals(before, s.counts()); assertEquals(1L, s.store.job(s.id)!!.nextPage)
            assertNull(s.store.entry(s.id, 1)); assertNull(s.store.entry(s.id, 2))
            s.sql("DROP TRIGGER receiver_page_abort"); s.reopen(); s.resume()
            assertEquals("1", s.transport.take("page_request").b.getString("sequence"))
            s.page(1, s.entries.drop(1)); s.allFiles(s.transport.take("file_request")); s.complete(); s.successful()
        }
    }

    @Test fun movedBlobWithFailedVerifiedCommitIsRetriedWithoutOverwritingCompletedContent() {
        SqliteReceiverSession(listOf("whole content")).use { s ->
            val request = s.receiving()
            s.sql("CREATE TRIGGER receiver_verified_abort BEFORE UPDATE OF verified ON entries BEGIN SELECT RAISE(ABORT, 'receiver verified abort'); END")
            s.chunk(request, s.payloads[0]); s.end(request); s.failed(detail = "receiver verified abort")
            assertFalse(s.store.verified(s.id, 0)); assertFalse(s.store.content(s.id, 0, true).exists())
            assertArrayEquals(s.payloads[0], s.store.content(s.id, 0).readBytes())
            s.sql("DROP TRIGGER receiver_verified_abort"); s.reopen(); s.resume()
            s.file(s.transport.take("file_request")); s.transport.take("finish"); s.complete(); s.successful()
            val blob = s.store.content(s.id, 0)
            assertFalse(File(blob.parentFile, "0.partial").exists())
        }
    }

    @Test fun completionCommitAbortNeverPublishesReadyAndCanFinishAfterReopen() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            s.sql("CREATE TRIGGER receiver_complete_abort BEFORE UPDATE OF state ON jobs WHEN NEW.state='completion_pending' BEGIN SELECT RAISE(ABORT, 'receiver complete abort'); END")
            s.complete(); s.failed(detail = "receiver complete abort")
            s.sql("DROP TRIGGER receiver_complete_abort"); s.reopen(); s.resume()
            s.transport.take("finish"); assertTrue(s.transport.sent.isEmpty())
            s.complete(); s.successful()
        }
    }

    @Test fun cancellationObservedByFinalTransactionCheckRollsBackReadiness() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            s.beforeFinalCheck = { assertEquals("completion_pending", s.store.job(s.id)!!.state); s.receiver.cancel() }
            s.complete(); s.failed("cancelled"); s.reopen()
            assertEquals("cancelled", s.store.job(s.id)!!.state)
            assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
            s.resume(); s.transport.take("finish"); s.complete(); s.successful()
        }
    }

    @Test fun cancelAfterCandidateCommitWithholdsPermitWithoutTryingToDowngrade() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            s.sql("CREATE TRIGGER cancelled_state_abort BEFORE UPDATE OF state ON jobs WHEN NEW.state='cancelled' BEGIN SELECT RAISE(ABORT, 'cancelled state abort'); END")
            s.afterFinish = { s.receiver.cancel() }
            s.complete()
            s.await("Completion/cancel race must settle") { !s.receiver.isActive() && s.receiver.stateFlow.value.phase in setOf("completion_pending", "cancelled", "persistence_failed") }
            assertEquals("completion_pending", s.receiver.stateFlow.value.phase)
            s.phase("completion_pending"); assertFalse(s.receiver.isActive()); assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
            assertTrue(s.receiver.awaitIdle())
            s.token = s.receiver.attach(s.transport, emptySet())
            s.await("Late cancel command must be consumed") { !s.receiver.stateFlow.value.available }
            assertEquals("completion_pending", s.receiver.stateFlow.value.phase)
            s.reopen(); assertEquals("completion_pending", s.store.job(s.id)!!.state)
            assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
        }
    }

    @Test fun cancelAfterFinalT1CheckPreservesCandidateButWithholdsPermit() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            s.afterFinalCheck = { s.receiver.cancel() }
            s.complete(); s.phase("completion_pending"); assertFalse(s.receiver.isActive()); assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
            assertTrue(s.receiver.awaitIdle())
            s.token = s.receiver.attach(s.transport, emptySet())
            s.await("Late cancel command must be consumed") { !s.receiver.stateFlow.value.available }
            assertEquals("completion_pending", s.receiver.stateFlow.value.phase)
            s.reopen(); assertEquals("completion_pending", s.store.job(s.id)!!.state)
            assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
        }
    }

    @Test fun cancellationInsideTransactionWithFailedCancellationWriteRemainsUnimportableAfterReopen() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            s.sql("CREATE TRIGGER cancelled_state_abort BEFORE UPDATE OF state ON jobs WHEN NEW.state='cancelled' BEGIN SELECT RAISE(ABORT, 'cancelled state abort'); END")
            s.beforeFinalCheck = { s.receiver.cancel() }
            s.complete()
            s.await("Failed cancellation persistence must be explicit") { !s.receiver.isActive() && s.receiver.stateFlow.value.phase == "persistence_failed" }
            assertTrue(s.receiver.stateFlow.value.detail.contains("不能确认取消成功"))
            assertTrue(s.receiver.stateFlow.value.detail.contains("cancelled state abort"))
            assertNotEquals("ready_for_import", s.store.job(s.id)!!.state)
            assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
            s.reopen()
            assertNotEquals("ready_for_import", s.store.job(s.id)!!.state)
            assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
            s.resume(); s.transport.take("finish"); s.complete(); s.successful()
        }
    }

    @Test fun failedCancellationWriteDuringFileTransferDoesNotClaimCancellationSucceeded() {
        SqliteReceiverSession(listOf("content")).use { s ->
            val request = s.receiving(); s.chunk(request, s.payloads[0].copyOfRange(0, 2))
            s.sql("CREATE TRIGGER cancelled_state_abort BEFORE UPDATE OF state ON jobs WHEN NEW.state='cancelled' BEGIN SELECT RAISE(ABORT, 'cancelled state abort'); END")
            s.receiver.cancel()
            s.await("Failed cancellation persistence must be explicit") { !s.receiver.isActive() && s.receiver.stateFlow.value.phase == "persistence_failed" }
            assertTrue(s.receiver.stateFlow.value.detail.contains("不能确认取消成功"))
            assertFalse(s.store.verified(s.id, 0))
            assertNotEquals("ready_for_import", s.store.job(s.id)!!.state)
            s.reopen(); assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
            s.resume(); s.allFiles(s.transport.take("file_request")); s.complete(); s.successful()
        }
    }

    @Test fun thrownT1ReturnAfterCancellationConfirmsCandidateButCannotAuthorize() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            s.sql("CREATE TRIGGER no_downgrade BEFORE UPDATE OF state ON jobs WHEN NEW.state NOT IN ('completion_pending','ready_for_import') BEGIN SELECT RAISE(ABORT, 'must not downgrade completed job'); END")
            val writes = s.stateWrites.get()
            s.afterFinish = { s.receiver.cancel(); throw IOException("injected failure after real commit") }
            s.complete()
            s.await("Commit readback must settle") { !s.receiver.isActive() && s.receiver.stateFlow.value.phase in setOf("completion_pending", "cancelled", "persistence_failed", "completion_unknown") }
            assertEquals("completion_pending", s.receiver.stateFlow.value.phase)
            s.phase("completion_pending"); assertFalse(s.receiver.isActive()); assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
            assertEquals(1, s.completionReads.get()); assertEquals(writes, s.stateWrites.get())
            s.reopen(); assertEquals("completion_pending", s.store.job(s.id)!!.state)
            assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
        }
    }

    @Test fun unreadableIndependentReadbackReportsUnknownWithoutWritingAFabricatedOutcome() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            val path = s.context.getDatabasePath("instance-bootstrap.db")
            val held = File(path.parentFile, "held-completed.db")
            val writes = s.stateWrites.get()
            try {
                s.afterFinish = {
                    assertTrue(path.renameTo(held))
                    throw IOException("injected post-commit error with unavailable independent readback")
                }
                s.complete()
                s.await("Commit uncertainty must settle") { !s.receiver.isActive() && s.receiver.stateFlow.value.phase in setOf("completion_unknown", "ready_for_import", "failed", "cancelled", "persistence_failed") }
                assertEquals("completion_unknown", s.receiver.stateFlow.value.phase)
                assertEquals(1, s.completionReads.get()); assertEquals(writes, s.stateWrites.get())
                // A failed independent path read disables this Store, including
                // its cached writer. Inspect committed state only after reopen.
                assertTrue(runCatching { s.store.job(s.id) }.isFailure)
                assertTrue(runCatching { s.store.state(s.id, "failed") }.isFailure)
                assertFalse(path.exists())
            } finally { if (held.exists()) assertTrue(held.renameTo(path)) }
            s.reopen()
            // No permit was published. A fresh Store must still reject the
            // independently readable, committed candidate after reconstruction.
            assertEquals("completion_pending", s.store.job(s.id)!!.state)
            assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
            val target = File(s.context.filesDir, "unknown-import")
            assertTrue(runCatching { s.store.materializeVerified(s.id, target) }.isFailure)
            assertFalse(target.exists())
            assertFalse(BootstrapProtocol.RELEASE_ENABLED)
        }
    }

    @Test fun permitStateWriteAbortRollsBackInsertedPermitAndCandidateCannotResume() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            s.sql("CREATE TRIGGER permit_state_abort BEFORE UPDATE OF state ON jobs WHEN NEW.state='ready_for_import' BEGIN SELECT RAISE(ABORT, 'permit state abort'); END")
            s.complete(); s.phase("permission_unknown")
            assertTrue(s.receiver.stateFlow.value.detail.contains("permit state abort"))
            assertFalse(s.receiver.isActive()); assertEquals("completion_pending", s.store.job(s.id)!!.state)
            s.database { db -> db.rawQuery("SELECT COUNT(*) FROM completion_permits", null).use { assertTrue(it.moveToFirst()); assertEquals(0L, it.getLong(0)) } }
            s.reopen()
            assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
            s.receiver.resume(s.id)
            assertTrue(s.receiver.awaitIdle())
            s.token = s.receiver.attach(s.transport, emptySet())
            s.await("Rejected resume must be consumed") { !s.receiver.stateFlow.value.available }
            assertTrue(s.transport.sent.isEmpty()); assertFalse(s.receiver.isActive())
            assertEquals("completion_pending", s.store.job(s.id)!!.state); s.oldUnchanged()
        }
    }

    @Test fun thrownReturnAfterPermitCommitUsesIndependentlyConfirmedPermission() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            val writes = s.stateWrites.get()
            s.afterAuthorize = { s.receiver.cancel(); throw IOException("permit committed before return failed") }
            s.complete(); s.successful()
            assertEquals(writes, s.stateWrites.get())
            s.reopen(); assertEquals(1L, s.store.verifiedDescriptor(s.id).files)
        }
    }

    @Test fun unknownPermitReturnDoesNotClaimCancellationAndRecoveredPermissionIsBoundToConfirmedCandidate() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            val path = s.context.getDatabasePath("instance-bootstrap.db")
            val held = File(path.parentFile, "held-permitted.db")
            val writes = s.stateWrites.get()
            try {
                s.afterAuthorize = { assertTrue(path.renameTo(held)); s.receiver.cancel(); throw IOException("permit return and readback unavailable") }
                s.complete(); s.phase("permission_unknown")
                assertFalse(s.receiver.isActive()); assertEquals(writes, s.stateWrites.get())
                assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure)
                assertFalse(path.exists())
            } finally { if (held.exists()) assertTrue(held.renameTo(path)) }
            s.reopen()
            // T2 can only publish a permit after independent confirmation of T1.
            // A lost T2 response is not proof of cancellation or of rollback.
            assertEquals(1L, s.store.verifiedDescriptor(s.id).files)
            assertTrue(s.store.authorized(s.id, s.store.job(s.id)!!.completionAttempt)); s.oldUnchanged()
        }
    }

    @Test fun successfulCandidateReturnWithoutIndependentReadbackCannotPublishPermit() {
        SqliteReceiverSession(listOf("content")).use { s ->
            s.allFiles(s.receiving())
            val path = s.context.getDatabasePath("instance-bootstrap.db")
            val held = File(path.parentFile, "held-candidate.db")
            try {
                s.afterFinish = { assertTrue(path.renameTo(held)) }
                s.complete(); s.phase("permission_unknown")
                assertFalse(path.exists()); assertFalse(s.receiver.isActive())
            } finally { if (held.exists()) assertTrue(held.renameTo(path)) }
            s.reopen()
            assertEquals("completion_pending", s.store.job(s.id)!!.state)
            assertTrue(runCatching { s.store.verifiedDescriptor(s.id) }.isFailure); s.oldUnchanged()
        }
    }

    @Test fun corruptedVerifiedBlobCannotBeReusedAfterRealStoreReopen() {
        SqliteReceiverSession().use { s ->
            s.file(s.receiving()); s.transport.take("file_request")
            s.receiver.pause(); s.failed("interrupted")
            s.store.content(s.id, 0).writeText("corrupt")
            s.reopen(); s.resume(); s.failed(detail = "已校验暂存内容发生变化")
            assertEquals("corrupt", s.store.content(s.id, 0).readText())
            assertFalse(s.store.verified(s.id, 1))
        }
    }
}
