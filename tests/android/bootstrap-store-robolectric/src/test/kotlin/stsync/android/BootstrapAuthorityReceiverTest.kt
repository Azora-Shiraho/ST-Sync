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
import java.nio.file.Files
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

internal data class AuthoritySent(val type: Int, val job: String, val body: JSONObject) {
    val bootstrap: JSONObject get() = body.getJSONObject("bootstrap")
    val op: String get() = bootstrap.getString("op")
}

internal class AuthorityTransport(override val peerId: String = "peer") : InstanceBootstrapReceiver.Transport {
    val sent = LinkedBlockingQueue<AuthoritySent>()
    @Volatile var beforeSend: ((AuthoritySent) -> Unit)? = null
    override fun sendControl(type: Int, taskId: String, extra: JSONObject) {
        val message = AuthoritySent(type, taskId, JSONObject(extra.toString()))
        beforeSend?.invoke(message)
        sent.put(message)
    }
    fun take(op: String): AuthoritySent {
        val message = sent.poll(10, TimeUnit.SECONDS) ?: error("No $op from receiver")
        assertEquals(op, message.op)
        return message
    }
}

/** A real worker rendezvous, not an elapsed-time approximation of event consumption. */
internal class AuthorityRendezvous {
    private val entered = CountDownLatch(1)
    private val released = CountDownLatch(1)
    @Volatile var owner: Thread? = null
        private set
    fun hold() {
        owner = Thread.currentThread()
        entered.countDown()
        check(released.await(10, TimeUnit.SECONDS)) { "Test did not release the receiver rendezvous" }
    }
    fun awaitEntered() = assertTrue("Receiver did not reach the rendezvous", entered.await(10, TimeUnit.SECONDS))
    fun release() = released.countDown()

    fun assertMonitorBlocks(thread: Thread) {
        val worker = requireNotNull(owner)
        // Android's compile stubs omit java.lang.management. Reflect against
        // the host JVM's public interfaces, not its non-exported implementation.
        val factory = Class.forName("java.lang.management.ManagementFactory")
        val bean = factory.getMethod("getThreadMXBean").invoke(null)
        val infoMethod = Class.forName("java.lang.management.ThreadMXBean")
            .getMethod("getThreadInfo", java.lang.Long.TYPE)
        val infoType = Class.forName("java.lang.management.ThreadInfo")
        val stateMethod = infoType.getMethod("getThreadState")
        val ownerMethod = infoType.getMethod("getLockOwnerId")
        val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
        do {
            val info = infoMethod.invoke(bean, thread.id)
            if (info != null && stateMethod.invoke(info) == Thread.State.BLOCKED && ownerMethod.invoke(info) == worker.id) return
            Thread.yield()
        } while (thread.isAlive && System.nanoTime() < deadline)
        fail("Revocation did not block on the receiver's authority monitor: ${infoMethod.invoke(bean, thread.id)}")
    }
}

internal class AuthorityCall(action: () -> Unit) {
    private val started = CountDownLatch(1)
    private val completed = CountDownLatch(1)
    private val failure = AtomicReference<Throwable?>()
    val thread = Thread({
        started.countDown()
        try { action() } catch (error: Throwable) { failure.set(error) }
        finally { completed.countDown() }
    }, "bootstrap-authority-contender").apply { isDaemon = true; start() }
    init { assertTrue("Contender did not start", started.await(10, TimeUnit.SECONDS)) }
    fun assertPending() = assertEquals("Revocation escaped the authority fence", 1L, completed.count)
    fun await() {
        assertTrue("Contender did not finish", completed.await(10, TimeUnit.SECONDS))
        failure.get()?.let { throw AssertionError("Contender failed", it) }
    }
}

internal enum class AuthorityRevocation { CANCEL, DETACH, CAPABILITY_LOSS, REPLACE }

internal class AuthorityReceiverFixture(attachInitially: Boolean = true) : AutoCloseable {
    val root = Files.createTempDirectory("stsync-authority-sqlite-").toFile()
    val context = object : ContextWrapper(RuntimeEnvironment.getApplication()) {
        override fun getFilesDir() = File(root, "files").apply { mkdirs() }
        override fun getDatabasePath(name: String) = File(root, "databases/$name").apply { parentFile!!.mkdirs() }
        override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?) =
            SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name), factory)
        override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?, errorHandler: DatabaseErrorHandler?) =
            SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name).path, factory, errorHandler)
    }
    val payloads = listOf("{\"name\":\"isolated data\"}".toByteArray(), "isolated source".toByteArray())
    val entries = payloads.mapIndexed { index, bytes -> BootstrapProtocol.Entry(index.toLong(),
        if (index == 0) "data/card.json" else "server.js", if (index == 0) "user_data" else "source",
        "object-$index", bytes.size.toLong(), BootstrapFiles.digest(bytes)) }
    private val indexDigest = BootstrapFiles.digest(entries.joinToString("") { it.canonical() + "\n" }.toByteArray())
    private val old = mapOf("existing-source/server.js" to "old source", "existing-data/card.json" to "old data",
        "active-target.json" to "old identity")
    private val barriers = mutableListOf<AuthorityRendezvous>()
    private var closed = CountDownLatch(1)
    private val closeFailure = AtomicReference<Throwable?>()
    var store = InstanceBootstrapStore(context)
        private set
    var transport = AuthorityTransport()
        private set
    lateinit var connection: BootstrapAuthority.Connection
        private set
    var id = ""
    val authorizations = AtomicInteger()
    val authorizationReads = AtomicInteger()
    @Volatile var gateHook: (() -> Unit)? = null
    @Volatile var afterFinish: (() -> Unit)? = null
    @Volatile var afterAuthorize: (() -> Unit)? = null
    @Volatile var afterAuthorized: (() -> Unit)? = null

    private fun newReceiver(): InstanceBootstrapReceiver {
        val database = BootstrapReceiveDatabase(store)
        // Hooks run after real SQLite work and never substitute a result.
        val observed = object : BootstrapReceiveStore by database {
            override fun finish(id: String, attempt: String, checkCancelled: () -> Unit) {
                database.finish(id, attempt, checkCancelled)
                afterFinish?.invoke()
            }
            override fun authorize(id: String, expected: InstanceBootstrapStore.Job, attempt: String) {
                authorizations.incrementAndGet()
                database.authorize(id, expected, attempt)
                afterAuthorize?.invoke()
            }
            override fun authorized(id: String, attempt: String): Boolean {
                val result = database.authorized(id, attempt)
                authorizationReads.incrementAndGet()
                afterAuthorized?.invoke()
                return result
            }
            override fun close() {
                try { database.close() } catch (error: Throwable) { closeFailure.set(error); throw error }
                finally { closed.countDown() }
            }
        }
        return InstanceBootstrapReceiver(context.filesDir, observed) { gateHook?.invoke(); true }
    }
    var receiver = newReceiver()
        private set
    init {
        assertFalse("The production gate must remain closed", BootstrapProtocol.RELEASE_ENABLED)
        old.forEach { (path, text) -> File(context.filesDir, path).apply { parentFile!!.mkdirs(); writeText(text) } }
        if (attachInitially) { connect(); idle() }
    }
    fun barrier() = AuthorityRendezvous().also { barriers.add(it) }
    fun idle() = assertTrue("Receiver did not consume its FIFO barrier: ${receiver.stateFlow.value}", receiver.awaitIdle())
    fun phase(expected: String) { idle(); assertEquals(expected, receiver.stateFlow.value.phase) }
    fun connect() {
        transport = AuthorityTransport() // Same peer identity, a distinct authenticated session token.
        connection = receiver.attach(transport, setOf(BootstrapProtocol.CAPABILITY))
    }
    fun revoke(kind: AuthorityRevocation) {
        when (kind) {
            AuthorityRevocation.CANCEL -> receiver.cancel()
            AuthorityRevocation.DETACH -> receiver.detach(connection)
            AuthorityRevocation.CAPABILITY_LOSS -> receiver.updateCapabilities(connection, emptySet())
            AuthorityRevocation.REPLACE -> connect()
        }
    }
    fun startQueued(): String = receiver.start("mapping", "root", "", setOf("source", "user_data"), 1, true)
    fun start() { id = startQueued(); transport.take("prepare") }
    fun message(op: String, extra: JSONObject = JSONObject()) = JSONObject().put("task_id", id).put("bootstrap",
        JSONObject().put("version", 1).put("op", op).put("job_id", id).put("mapping_id", "mapping")
            .put("root_id", "root").put("snapshot_id", "snapshot").also { body ->
                extra.keys().forEach { body.put(it, extra.get(it)) }
            })
    private fun summary() = JSONObject().put("scope_digest", store.job(id)!!.scope.digest()).put("index_digest", indexDigest)
        .put("total_files", entries.size.toString()).put("total_bytes", payloads.sumOf { it.size.toLong() }.toString())
    fun ready() = receiver.onControl(connection, 13, message("ready", summary()))
    fun receiving(): AuthoritySent {
        start(); ready(); transport.take("page_request")
        receiver.onControl(connection, 7, message("page", JSONObject().put("sequence", "0").put("more", false)
            .put("entries", JSONArray(entries.map { it.json() }))))
        return transport.take("file_request")
    }
    fun chunk(request: AuthoritySent, bytes: ByteArray, sequence: Int = 0) =
        receiver.onChunk(connection, request.bootstrap.getInt("stream_id"), sequence, bytes)
    fun file(request: AuthoritySent) {
        val ordinal = request.bootstrap.getJSONObject("entry").getString("entry_id").toInt()
        chunk(request, payloads[ordinal]); transport.take("file_ack")
        receiver.onControl(connection, 10, message("file_end", JSONObject()
            .put("entry", request.bootstrap.getJSONObject("entry")).put("stream_id", request.bootstrap.getInt("stream_id"))))
        transport.take("file_verified")
    }
    fun allFiles(first: AuthoritySent = receiving()) {
        file(first); repeat(entries.size - 1) { file(transport.take("file_request")) }; transport.take("finish")
        phase("verifying")
    }
    fun complete() = receiver.onControl(connection, 13, message("complete", summary()))
    fun resume() { receiver.resume(id); transport.take("resume"); ready() }
    fun permitCount(): Long = SQLiteDatabase.openDatabase(context.getDatabasePath("instance-bootstrap.db").path,
        null, SQLiteDatabase.OPEN_READONLY).use { db ->
        db.rawQuery("SELECT COUNT(*) FROM completion_permits WHERE job=?", arrayOf(id)).use {
            assertTrue(it.moveToFirst()); it.getLong(0)
        }
    }
    fun rejectsExport(candidate: InstanceBootstrapStore = store) {
        val source = File(context.filesDir, "rejected-source-${UUID.randomUUID()}")
        val data = File(context.filesDir, "rejected-data-${UUID.randomUUID()}")
        assertTrue("Candidate must not yield a descriptor", runCatching { candidate.verifiedDescriptor(id) }.exceptionOrNull() is IllegalArgumentException)
        assertTrue("Candidate must not export source", runCatching { candidate.materializeVerified(id, source) }.exceptionOrNull() is IllegalArgumentException)
        assertTrue("Candidate must not export data", runCatching { candidate.materializeData(id, data) }.exceptionOrNull() is IllegalArgumentException)
        assertFalse(source.exists()); assertFalse(data.exists())
    }
    fun candidate() {
        assertFalse(receiver.isActive())
        val row = requireNotNull(store.job(id))
        assertEquals("completion_pending", row.state); assertTrue(row.completionAttempt.isNotEmpty())
        assertEquals(0L, permitCount()); assertFalse(store.authorized(id, row.completionAttempt))
        entries.forEach { assertTrue(store.verified(id, it.id)); assertArrayEquals(payloads[it.id.toInt()], store.content(id, it.id).readBytes()) }
        rejectsExport(); oldUnchanged()
    }
    fun successful() {
        phase("ready_for_import"); assertFalse(receiver.isActive())
        val row = requireNotNull(store.job(id))
        assertEquals("ready_for_import", row.state); assertEquals(1L, permitCount())
        assertTrue(store.authorized(id, row.completionAttempt)); assertEquals(entries.size.toLong(), store.verifiedDescriptor(id).files)
        assertFalse(receiver.stateFlow.value.detail.contains("取消")); oldUnchanged()
    }
    private fun stop() {
        barriers.forEach { it.release() }
        receiver.shutdown()
        assertTrue("Receiver did not close its real SQLite store", closed.await(10, TimeUnit.SECONDS)); assertTrue(receiver.awaitStopped())
        assertNull("Real store close failed", closeFailure.get())
    }
    fun reopen() {
        stop(); gateHook = null; afterFinish = null; afterAuthorize = null; afterAuthorized = null
        closed = CountDownLatch(1); closeFailure.set(null); store = InstanceBootstrapStore(context); receiver = newReceiver()
        connect(); idle()
    }
    private fun oldUnchanged() = old.forEach { (path, text) -> assertEquals(text, File(context.filesDir, path).readText()) }
    override fun close() { stop(); oldUnchanged(); root.deleteRecursively() }
}

/** Real Receiver + native SQLite on host API 34; not device, TLS, or process-death evidence. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
@SQLiteMode(SQLiteMode.Mode.NATIVE)
class BootstrapAuthorityReceiverTest {
    private fun revocationWinsBeforeT2(kind: AuthorityRevocation) {
        AuthorityReceiverFixture().use { fixture ->
            fixture.allFiles()
            val afterT1 = fixture.barrier()
            fixture.afterFinish = { afterT1.hold() }
            fixture.complete(); afterT1.awaitEntered()
            assertEquals("completion_pending", fixture.store.job(fixture.id)!!.state)
            assertEquals(0L, fixture.permitCount())
            fixture.revoke(kind) // Synchronous invalidation must precede the publication fence.
            afterT1.release(); fixture.phase("completion_pending"); fixture.candidate()
            assertEquals(0, fixture.authorizations.get()); assertEquals(0, fixture.authorizationReads.get())
            val before = fixture.store.job(fixture.id)
            InstanceBootstrapStore(fixture.context).use { independent ->
                assertEquals(before, independent.job(fixture.id)); fixture.rejectsExport(independent)
            }
            fixture.reopen(); fixture.candidate(); assertEquals(before, fixture.store.job(fixture.id))
            fixture.receiver.resume(fixture.id); fixture.idle()
            assertFalse(fixture.receiver.isActive()); assertTrue(fixture.transport.sent.isEmpty())
            fixture.candidate() // Re-authentication alone cannot bless an orphaned T1 candidate.
        }
    }
    @Test fun cancelAfterT1PreventsT2AndReconstructionCannotExport() = revocationWinsBeforeT2(AuthorityRevocation.CANCEL)
    @Test fun detachAfterT1PreventsT2AndReconstructionCannotExport() = revocationWinsBeforeT2(AuthorityRevocation.DETACH)
    @Test fun capabilityLossAfterT1PreventsT2AndReconstructionCannotExport() = revocationWinsBeforeT2(AuthorityRevocation.CAPABILITY_LOSS)
    @Test fun sessionReplacementAfterT1PreventsT2AndReconstructionCannotExport() = revocationWinsBeforeT2(AuthorityRevocation.REPLACE)

    private fun committedT2Wins(kind: AuthorityRevocation, holdReadback: Boolean = false) {
        AuthorityReceiverFixture().use { fixture ->
            fixture.allFiles()
            val fence = fixture.barrier()
            if (holdReadback) fixture.afterAuthorized = { fence.hold() } else fixture.afterAuthorize = { fence.hold() }
            fixture.complete(); fence.awaitEntered()
            assertEquals("ready_for_import", fixture.store.job(fixture.id)!!.state)
            assertEquals(1L, fixture.permitCount()) // The real independent transaction has committed.
            val contender = AuthorityCall { fixture.revoke(kind) }
            try {
                fence.assertMonitorBlocks(contender.thread); contender.assertPending()
                assertEquals(if (holdReadback) 1 else 0, fixture.authorizationReads.get())
            } finally { fence.release() }
            contender.await(); fixture.successful()
            assertEquals(1, fixture.authorizations.get()); assertEquals(1, fixture.authorizationReads.get())
            fixture.reopen()
            assertEquals("ready_for_import", fixture.store.job(fixture.id)!!.state)
            assertEquals(1L, fixture.permitCount())
            val export = fixture.store.materializeVerified(fixture.id, File(fixture.context.filesDir, "committed-export"))
            fixture.store.verifyMaterialized(fixture.id, export)
            fixture.entries.forEach { assertArrayEquals(fixture.payloads[it.id.toInt()], File(export, it.path).readBytes()) }
        }
    }
    @Test fun committedT2MakesConcurrentCancelWaitAndCannotBeReportedCancelled() = committedT2Wins(AuthorityRevocation.CANCEL)
    @Test fun committedT2MakesConcurrentDetachWaitAndPreservesPermit() = committedT2Wins(AuthorityRevocation.DETACH)
    @Test fun committedT2MakesConcurrentCapabilityLossWaitAndPreservesPermit() = committedT2Wins(AuthorityRevocation.CAPABILITY_LOSS)
    @Test fun committedT2MakesConcurrentSessionReplacementWaitAndPreservesPermit() = committedT2Wins(AuthorityRevocation.REPLACE)
    @Test fun independentPermitReadbackRemainsInsideAuthorityFence() = committedT2Wins(AuthorityRevocation.CANCEL, holdReadback = true)

    @Test fun oldSessionControlChunkCapabilitiesAndDetachCannotMutateReplacementJob() {
        AuthorityReceiverFixture().use { fixture ->
            val oldRequest = fixture.receiving()
            val oldToken = fixture.connection
            val oldTransport = fixture.transport
            val oldId = fixture.id
            fixture.connect(); fixture.idle()
            assertEquals("interrupted", fixture.store.job(oldId)!!.state)
            val oldRow = fixture.store.job(oldId)
            val newRequest = fixture.receiving()
            fixture.idle()
            val before = fixture.receiver.stateFlow.value
            val newStream = newRequest.bootstrap.getInt("stream_id")
            // Forged current-job fields still must not give an old session authority.
            fixture.receiver.onControl(oldToken, 15, fixture.message("complete"))
            fixture.receiver.onChunk(oldToken, newStream, 0, byteArrayOf(1))
            fixture.receiver.updateCapabilities(oldToken, emptySet())
            fixture.receiver.detach(oldToken)
            fixture.receiver.onChunk(oldToken, oldRequest.bootstrap.getInt("stream_id"), 0, byteArrayOf(2))
            fixture.idle()
            assertEquals(before, fixture.receiver.stateFlow.value)
            assertEquals(oldRow, fixture.store.job(oldId))
            assertTrue(fixture.receiver.isActive()); assertTrue(fixture.receiver.ownsStream(newStream))
            assertEquals(0L, fixture.store.content(fixture.id, 0, true).length())
            assertTrue(fixture.transport.sent.isEmpty()); assertTrue(oldTransport.sent.isEmpty())
            fixture.allFiles(newRequest); fixture.complete(); fixture.successful()
        }
    }

    @Test fun consumedSessionCannotStartOrResumeAgainAndCapabilitiesCannotResetIt() {
        AuthorityReceiverFixture().use { fixture ->
            val request = fixture.receiving()
            fixture.receiver.cancel(); fixture.phase("cancelled")
            fixture.transport.take("cancel")
            assertFalse(fixture.receiver.ownsStream(request.bootstrap.getInt("stream_id")))
            val cancelled = fixture.store.job(fixture.id)
            val second = fixture.startQueued(); fixture.idle()
            assertNull(fixture.store.job(second)); assertFalse(fixture.receiver.isActive())
            assertTrue(fixture.receiver.stateFlow.value.detail, fixture.receiver.stateFlow.value.detail.contains("重新连接"))
            fixture.receiver.resume(fixture.id); fixture.idle()
            assertTrue(fixture.receiver.stateFlow.value.detail, fixture.receiver.stateFlow.value.detail.contains("重新连接"))
            assertEquals(cancelled, fixture.store.job(fixture.id)); assertTrue(fixture.transport.sent.isEmpty())
            fixture.receiver.updateCapabilities(fixture.connection, emptySet())
            fixture.receiver.updateCapabilities(fixture.connection, setOf(BootstrapProtocol.CAPABILITY))
            fixture.idle()
            val third = fixture.startQueued(); fixture.idle()
            assertNull(fixture.store.job(third)); assertTrue(fixture.transport.sent.isEmpty())
            assertTrue(fixture.receiver.stateFlow.value.detail, fixture.receiver.stateFlow.value.detail.contains("重新连接"))
            fixture.connect(); fixture.idle(); fixture.resume()
            fixture.allFiles(fixture.transport.take("file_request")); fixture.complete(); fixture.successful()
            val fourth = fixture.startQueued(); fixture.idle()
            assertNull(fixture.store.job(fourth)); assertEquals(1L, fixture.permitCount())
            assertTrue(fixture.receiver.stateFlow.value.detail, fixture.receiver.stateFlow.value.detail.contains("重新连接"))
            assertFalse(fixture.receiver.isActive()); assertTrue(fixture.transport.sent.isEmpty())
        }
    }

    @Test fun cancelAndLateChunkAfterAuthorizedCompletionCannotReportCancellation() {
        AuthorityReceiverFixture().use { fixture ->
            val request = fixture.receiving()
            val stream = request.bootstrap.getInt("stream_id")
            fixture.allFiles(request); fixture.complete(); fixture.successful()
            val completed = fixture.receiver.stateFlow.value
            val row = fixture.store.job(fixture.id)
            fixture.receiver.cancel()
            fixture.receiver.onChunk(fixture.connection, stream, 1, byteArrayOf(1))
            fixture.idle()
            assertEquals(completed, fixture.receiver.stateFlow.value)
            assertEquals(row, fixture.store.job(fixture.id))
            fixture.successful()
            assertTrue(fixture.transport.sent.isEmpty())
        }
    }

    @Test fun cancellationOfQueuedStartPreventsJobCreationAndNetworkPrepare() {
        AuthorityReceiverFixture(attachInitially = false).use { fixture ->
            val gate = fixture.barrier()
            fixture.gateHook = { gate.hold() }
            fixture.connect(); gate.awaitEntered()
            val pending = fixture.startQueued()
            fixture.receiver.cancel()
            fixture.gateHook = null; gate.release(); fixture.idle()
            assertNull(fixture.store.job(pending)); assertFalse(fixture.receiver.isActive())
            assertTrue(fixture.transport.sent.isEmpty())
            fixture.connect(); fixture.idle(); fixture.start()
            assertTrue(fixture.receiver.isActive()); assertNotNull(fixture.store.job(fixture.id))
        }
    }

    @Test fun cancellationOfQueuedResumeCannotRestartPriorJobOrTransmitResume() {
        AuthorityReceiverFixture().use { fixture ->
            fixture.receiving(); fixture.receiver.cancel(); fixture.phase("cancelled"); fixture.transport.take("cancel")
            val cancelled = fixture.store.job(fixture.id)
            val gate = fixture.barrier()
            fixture.gateHook = { gate.hold() }; fixture.connect(); gate.awaitEntered()
            fixture.receiver.resume(fixture.id); fixture.receiver.cancel()
            fixture.gateHook = null; gate.release(); fixture.idle()
            assertEquals(cancelled, fixture.store.job(fixture.id)); assertFalse(fixture.receiver.isActive())
            assertTrue(fixture.transport.sent.isEmpty())
            fixture.connect(); fixture.idle(); fixture.resume()
            fixture.allFiles(fixture.transport.take("file_request")); fixture.complete(); fixture.successful()
        }
    }


    @Test fun queuedReplacementImmediatelyDetachedStillClosesPreviousSessionStream() {
        AuthorityReceiverFixture().use { fixture ->
            val request = fixture.receiving()
            val oldToken = fixture.connection
            val oldTransport = fixture.transport
            val stream = request.bootstrap.getInt("stream_id")
            val blockedAck = fixture.barrier()
            oldTransport.beforeSend = { if (it.op == "file_ack") blockedAck.hold() }
            val prefix = fixture.payloads[0].copyOfRange(0, 3)
            fixture.chunk(request, prefix); blockedAck.awaitEntered()
            fixture.connect()
            fixture.receiver.detach(fixture.connection)
            blockedAck.release(); oldTransport.beforeSend = null
            fixture.phase("interrupted")
            assertFalse(fixture.receiver.isActive()); assertFalse(fixture.receiver.ownsStream(stream))
            assertFalse(fixture.receiver.stateFlow.value.available)
            assertEquals("interrupted", fixture.store.job(fixture.id)!!.state)
            assertArrayEquals(prefix, fixture.store.content(fixture.id, 0, true).readBytes())
            fixture.receiver.onChunk(oldToken, stream, 1, fixture.payloads[0].copyOfRange(3, fixture.payloads[0].size))
            fixture.idle()
            assertArrayEquals(prefix, fixture.store.content(fixture.id, 0, true).readBytes())
            assertTrue(fixture.transport.sent.isEmpty())
        }
    }

    @Test fun coalescedCapabilityLossAndRestoreCannotRevivePreviousAttempt() {
        AuthorityReceiverFixture().use { fixture ->
            val request = fixture.receiving()
            val stream = request.bootstrap.getInt("stream_id")
            val blockedAck = fixture.barrier()
            fixture.transport.beforeSend = { if (it.op == "file_ack") blockedAck.hold() }
            val prefix = fixture.payloads[0].copyOfRange(0, 3)
            fixture.chunk(request, prefix); blockedAck.awaitEntered()
            fixture.receiver.updateCapabilities(fixture.connection, emptySet())
            fixture.receiver.updateCapabilities(fixture.connection, setOf(BootstrapProtocol.CAPABILITY))
            blockedAck.release(); fixture.transport.beforeSend = null
            fixture.phase("interrupted")
            assertFalse(fixture.receiver.isActive()); assertFalse(fixture.receiver.ownsStream(stream))
            assertTrue(fixture.receiver.stateFlow.value.available)
            assertEquals("interrupted", fixture.store.job(fixture.id)!!.state)
            assertArrayEquals(prefix, fixture.store.content(fixture.id, 0, true).readBytes())
            fixture.receiver.onChunk(fixture.connection, stream, 1, fixture.payloads[0].copyOfRange(3, fixture.payloads[0].size))
            fixture.idle()
            assertArrayEquals(prefix, fixture.store.content(fixture.id, 0, true).readBytes())
            fixture.transport.take("file_ack")
            val rejected = fixture.startQueued(); fixture.idle()
            assertNull(fixture.store.job(rejected)); assertFalse(fixture.receiver.isActive())
            assertTrue(fixture.transport.sent.isEmpty())
        }
    }

    @Test fun fullCommandQueueCannotDropCancelWhilePrepareIsInFlight() {
        AuthorityReceiverFixture().use { fixture ->
            val blockedPrepare = fixture.barrier()
            fixture.transport.beforeSend = { if (it.op == "prepare") blockedPrepare.hold() }
            fixture.id = fixture.startQueued(); blockedPrepare.awaitEntered()
            val rejected = List(8) { fixture.startQueued() }
            fixture.receiver.cancel()
            blockedPrepare.release(); fixture.transport.beforeSend = null
            fixture.phase("cancelled")
            assertFalse(fixture.receiver.isActive())
            assertEquals("cancelled", fixture.store.job(fixture.id)!!.state)
            rejected.forEach { assertNull(fixture.store.job(it)) }
            fixture.transport.take("prepare"); fixture.transport.take("cancel")
            assertTrue(fixture.transport.sent.isEmpty())
            fixture.rejectsExport()
        }
    }

    @Test fun fullCommandQueueCannotDropCancellationCleanupOrLeaveStreamOpen() {
        AuthorityReceiverFixture().use { fixture ->
            val request = fixture.receiving()
            val stream = request.bootstrap.getInt("stream_id")
            val blockedAck = fixture.barrier()
            fixture.transport.beforeSend = { if (it.op == "file_ack") blockedAck.hold() }
            val prefix = fixture.payloads[0].copyOfRange(0, 3)
            fixture.chunk(request, prefix); blockedAck.awaitEntered()
            // The worker is held inside a real chunk acknowledgement. These eight
            // commands fill its bounded queue without relying on thread scheduling.
            val rejected = List(8) { fixture.startQueued() }
            fixture.receiver.cancel()
            blockedAck.release(); fixture.transport.beforeSend = null
            fixture.phase("cancelled")
            assertFalse(fixture.receiver.isActive()); assertFalse(fixture.receiver.ownsStream(stream))
            assertEquals("cancelled", fixture.store.job(fixture.id)!!.state)
            assertArrayEquals(prefix, fixture.store.content(fixture.id, 0, true).readBytes())
            rejected.forEach { assertNull(fixture.store.job(it)) }
            fixture.receiver.onChunk(fixture.connection, stream, 1, fixture.payloads[0].copyOfRange(3, fixture.payloads[0].size))
            fixture.idle()
            assertArrayEquals(prefix, fixture.store.content(fixture.id, 0, true).readBytes())
            assertEquals("cancelled", fixture.store.job(fixture.id)!!.state)
            fixture.rejectsExport()
            fixture.reopen()
            assertEquals("cancelled", fixture.store.job(fixture.id)!!.state)
            assertArrayEquals(prefix, fixture.store.content(fixture.id, 0, true).readBytes())
        }
    }
}
