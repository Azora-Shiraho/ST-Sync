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
import java.nio.file.LinkOption
import java.nio.file.attribute.BasicFileAttributes
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

private data class DesktopSent(val type: Int, val job: String, val body: JSONObject) {
    val b: JSONObject get() = body.getJSONObject("bootstrap")
    val op: String get() = b.getString("op")
}

/** Only the wire is substituted. Pages and payloads come from the C++ source. */
private class DesktopWire : InstanceBootstrapReceiver.Transport {
    override val peerId = "desktop-owned-fixture"
    val sent = LinkedBlockingQueue<DesktopSent>()
    override fun sendControl(type: Int, taskId: String, extra: JSONObject) {
        sent.put(DesktopSent(type, taskId, JSONObject(extra.toString())))
    }
    fun take(op: String): DesktopSent {
        val message = sent.poll(30, TimeUnit.SECONDS) ?: error("Receiver did not send $op")
        assertEquals("Unexpected receiver control: ${message.body}", op, message.op)
        return message
    }
}

private data class DesktopFileProof(val size: Long, val digest: String, val modified: Long)
private fun desktopTree(root: File): Map<String, DesktopFileProof> = root.walkTopDown().filter { it.isFile }.associate {
    assertFalse("Fixture must not contain symlinks", Files.isSymbolicLink(it.toPath()))
    it.relativeTo(root).invariantSeparatorsPath to DesktopFileProof(it.length(), BootstrapFiles.hash(it), it.lastModified())
}

private class DesktopRoundTripSession : AutoCloseable {
    val root: File = run {
        val parent = File(requireNotNull(System.getProperty("stsync.bootstrap.fixtureWorkRoot")) {
            "Run this class only through the explicit desktop roundtrip Gradle property"
        })
        require(parent.mkdirs() || parent.isDirectory)
        Files.createTempDirectory(parent.toPath(), "owned-roundtrip-").toFile()
    }
    val context = object : ContextWrapper(RuntimeEnvironment.getApplication()) {
        override fun getFilesDir() = File(root, "android/files").apply { mkdirs() }
        override fun getDatabasePath(name: String) = File(root, "android/databases/$name").apply { parentFile!!.mkdirs() }
        override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?) =
            SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name), factory)
        override fun openOrCreateDatabase(name: String, mode: Int, factory: SQLiteDatabase.CursorFactory?, errorHandler: DatabaseErrorHandler?) =
            SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name).path, factory, errorHandler)
    }
    private val oldRoot = File(context.filesDir, "embedded/previous-instance")
    private val activeMarker = File(context.filesDir, "embedded/active-target.json")
    private val runtimeMarker = File(context.filesDir, "runtimes/embedded.json")
    private val oldFiles: Map<String, DesktopFileProof>
    private val markerBytes: ByteArray
    private val runtimeBytes: ByteArray
    var store = InstanceBootstrapStore(context)
    var wire = DesktopWire()
    private var closed = CountDownLatch(1)
    @Volatile private var closeFailure: Throwable? = null
    private fun newReceiver(): InstanceBootstrapReceiver {
        val database = BootstrapReceiveDatabase(store)
        val observed = object : BootstrapReceiveStore by database {
            override fun close() {
                try { database.close() } catch (error: Throwable) { closeFailure = error; throw error }
                finally { closed.countDown() }
            }
        }
        return InstanceBootstrapReceiver(context.filesDir, observed) { true }
    }
    var receiver = newReceiver()
    var token: BootstrapAuthority.Connection
    var id = ""
    lateinit var fixture: JSONObject
    val fixtureRoot = File(root, "desktop-fixture")
    lateinit var sourceBefore: Map<String, DesktopFileProof>
    val entries = ArrayList<BootstrapProtocol.Entry>()
    val requestedEntries = ArrayList<Long>()
    var acknowledgedChunks = 0
    var largestChunk = 0
    var pageResponses = 0
    val ready: JSONObject get() = fixture.getJSONObject("ready")
    val readyB: JSONObject get() = ready.getJSONObject("bootstrap")
    val pageCount: Long get() = BootstrapProtocol.decimal(fixture, "page_count")
    val snapshot: String get() = readyB.getString("snapshot_id")
    init {
        assertFalse("Production release gate must remain closed", BootstrapProtocol.RELEASE_ENABLED)
        mapOf("source/server.js" to "old source must survive", "data/default-user/old.json" to "old data must survive").forEach { (path, text) ->
            File(oldRoot, path).apply { parentFile!!.mkdirs(); writeText(text) }
        }
        activeMarker.apply { parentFile!!.mkdirs(); writeText("{\"instance_id\":\"previous-instance\",\"generation\":7}") }
        runtimeMarker.apply { parentFile!!.mkdirs(); writeText("{\"schema\":1,\"instance\":{\"installPath\":\"previous-instance/source\",\"dataRoot\":\"previous-instance/data\",\"generation\":7}}") }
        oldFiles = desktopTree(oldRoot); markerBytes = activeMarker.readBytes(); runtimeBytes = runtimeMarker.readBytes()
        token = receiver.attach(wire, setOf(BootstrapProtocol.CAPABILITY))
        idle()
    }
    fun idle() { assertTrue("Receiver FIFO barrier timed out: ${receiver.stateFlow.value}", receiver.awaitIdle(30000)) }
    fun phase(expected: String) {
        idle(); assertEquals(receiver.stateFlow.value.detail, expected, receiver.stateFlow.value.phase)
    }
    fun start(fillerFiles: Int = 32) {
        id = receiver.start("mapping-desktop-roundtrip", "root-owned-fixture", "nested-tavern", BootstrapProtocol.categories, 1, true)
        val prepare = wire.take("prepare")
        assertEquals(id, prepare.job); assertEquals(id, prepare.b.getString("job_id"))
        val request = File(root, "prepare.json").apply { writeText(prepare.body.toString(), Charsets.UTF_8) }
        val executable = File(requireNotNull(System.getProperty("stsync.bootstrap.fixtureExecutable")) {
            "An explicitly selected roundtrip requires the C++ fixture executable"
        })
        require(executable.isAbsolute && executable.isFile && executable.canExecute()) { "C++ fixture executable is missing or not executable: $executable" }
        assertFalse("Emitter output must be a fresh, nonexisting owned path", fixtureRoot.exists())
        val log = File(root, "emitter.log")
        val process = ProcessBuilder(executable.path, "--request", request.path, "--output", fixtureRoot.path,
            "--files", fillerFiles.toString()).redirectErrorStream(true).redirectOutput(log).start()
        if (!process.waitFor(180, TimeUnit.SECONDS)) {
            process.destroyForcibly(); assertTrue("Emitter did not stop", process.waitFor(30, TimeUnit.SECONDS))
            fail("C++ fixture emitter timed out: ${log.readText()}")
        }
        assertEquals("C++ fixture emitter failed: ${log.readText()}", 0, process.exitValue())
        fixture = JSONObject(File(fixtureRoot, "fixture.json").readText(Charsets.UTF_8))
        assertEquals(1, fixture.getInt("format")); assertTrue(fixture.getBoolean("test_only"))
        assertEquals("captured_tree_resource_stream", fixture.getString("input_kind"))
        assertFalse("Synthetic capture must not claim an atomic snapshot", fixture.getBoolean("atomic_snapshot"))
        assertFalse(fixture.getBoolean("publishable")); assertTrue(fixture.getBoolean("source_unchanged"))
        assertEquals("synthetic_owned_fixture", fixture.getString("source_kind"))
        assertEquals("nested-tavern", fixture.getString("source_relative"))
        val summary = fixture.getJSONObject("summary")
        assertFalse(summary.getBoolean("live_transaction_consistency_proven")); assertFalse(summary.getBoolean("publishable"))
        assertEquals("private_copy_with_rescan_not_live_transaction_snapshot", summary.getString("consistency"))
        assertEquals("never", summary.getString("plugin_activation"))
        assertEquals(id, ready.getString("task_id")); assertEquals(id, readyB.getString("job_id"))
        assertEquals("ready", readyB.getString("op")); assertEquals("complete", fixture.getJSONObject("complete").getJSONObject("bootstrap").getString("op"))
        assertTrue(pageCount > 1)
        repeat(pageCount.toInt()) { page ->
            val b = page(page.toLong()).getJSONObject("bootstrap")
            assertEquals(page.toLong(), BootstrapProtocol.decimal(b, "sequence"))
            assertEquals(page.toLong() + 1 < pageCount, b.getBoolean("more"))
            val values = b.getJSONArray("entries"); assertTrue(values.length() in 1..32)
            repeat(values.length()) { entries += BootstrapProtocol.entry(values.getJSONObject(it)) }
        }
        assertEquals(BootstrapProtocol.decimal(readyB, "total_files"), entries.size.toLong())
        assertEquals(BootstrapProtocol.decimal(readyB, "total_bytes"), entries.sumOf { it.size })
        assertEquals(BootstrapProtocol.categories, entries.map { it.category }.toSet())
        assertTrue(entries.any { it.path.any { c -> c.code > 127 } && it.size > 65536 })
        assertTrue(entries.any { it.size == 0L && it.path.startsWith("data/") })
        assertTrue(entries.none { it.path.split('/').any { segment -> segment in setOf(".git", "node_modules") } })
        assertEquals(BootstrapFiles.digest(entries.joinToString("") { it.canonical() + "\n" }.toByteArray(Charsets.UTF_8)), readyB.getString("index_digest"))
        sourceBefore = desktopTree(File(fixtureRoot, "source"))
        // This compatible test tree omits protocol-forbidden paths at creation;
        // a separate desktop fault case proves whole-tree rejection, not exclusion.
        assertTrue(sourceBefore.keys.none { "/.git/" in it || "/node_modules/" in it })
        sourceUnchanged()
    }
    fun page(sequence: Long): JSONObject = JSONObject(File(fixtureRoot, "pages/$sequence.json").readText(Charsets.UTF_8))
    fun acceptReady() { receiver.onControl(token, 13, ready) }
    fun index(transform: (Long, JSONObject) -> Unit = { _, _ -> }) {
        repeat(pageCount.toInt()) { index ->
            val request = wire.take("page_request"); assertEquals(index.toLong(), BootstrapProtocol.decimal(request.b, "sequence"))
            val page = page(index.toLong()); transform(index.toLong(), page)
            receiver.onControl(token, 7, page); pageResponses++
        }
    }
    fun receiving(): DesktopSent { acceptReady(); index(); return wire.take("file_request") }
    fun payload(request: DesktopSent): ByteArray = File(fixtureRoot, "payloads/${request.b.getJSONObject("entry").getString("entry_id")}.bin").readBytes()
    fun chunk(request: DesktopSent, bytes: ByteArray, sequence: Int, transferred: Long) {
        assertTrue(bytes.size in 1..65536)
        receiver.onChunk(token, request.b.getInt("stream_id"), sequence, bytes)
        val ack = wire.take("file_ack")
        assertEquals(12, ack.type); assertEquals(id, ack.job)
        assertEquals(request.b.getInt("stream_id"), ack.b.getInt("stream_id"))
        assertEquals(transferred, BootstrapProtocol.decimal(ack.b, "transferred_bytes"))
        assertEquals(BootstrapProtocol.entry(request.b.getJSONObject("entry")), BootstrapProtocol.entry(ack.b.getJSONObject("entry")))
        acknowledgedChunks++; largestChunk = maxOf(largestChunk, bytes.size)
    }
    fun end(request: DesktopSent) {
        // Explicit fake-wire boundary: file_end echoes the real receiver's entry
        // and stream. Ready, page and complete are unmodified C++ encoded controls.
        val body = JSONObject(ready.toString()).put("kind", "file_end")
        val b = body.getJSONObject("bootstrap")
        b.put("op", "file_end").put("entry", request.b.getJSONObject("entry")).put("stream_id", request.b.getInt("stream_id"))
        receiver.onControl(token, 10, body)
    }
    fun sendFile(request: DesktopSent, transform: (ByteArray) -> ByteArray = { it }, expectVerified: Boolean = true) {
        assertEquals(8, request.type); assertEquals(id, request.job); assertEquals(snapshot, request.b.getString("snapshot_id"))
        val entry = BootstrapProtocol.entry(request.b.getJSONObject("entry"))
        assertEquals(entries[entry.id.toInt()], entry); requestedEntries += entry.id
        val bytes = transform(payload(request)); assertEquals(entry.size, bytes.size.toLong())
        var offset = 0; var sequence = 0
        while (offset < bytes.size) {
            val end = minOf(offset + 65536, bytes.size)
            chunk(request, bytes.copyOfRange(offset, end), sequence++, end.toLong()); offset = end
        }
        end(request)
        if (expectVerified) {
            val verified = wire.take("file_verified")
            assertEquals(13, verified.type); assertEquals(entry, BootstrapProtocol.entry(verified.b.getJSONObject("entry")))
            assertEquals(entry.size, BootstrapProtocol.decimal(verified.b, "transferred_bytes"))
        }
    }
    fun remainingFiles(first: DesktopSent) {
        val firstId = BootstrapProtocol.decimal(first.b.getJSONObject("entry"), "entry_id")
        sendFile(first)
        for (ordinal in firstId + 1 until entries.size.toLong()) {
            val request = wire.take("file_request")
            assertEquals(ordinal, BootstrapProtocol.decimal(request.b.getJSONObject("entry"), "entry_id")); sendFile(request)
        }
        val finish = wire.take("finish")
        assertEquals(snapshot, finish.b.getString("snapshot_id")); assertEquals(readyB.getString("index_digest"), finish.b.getString("index_digest"))
        phase("verifying"); assertNotEquals("ready_for_import", store.job(id)!!.state)
        assertNotNull("All verified bytes still require the desktop terminal receipt", runCatching { store.verifiedDescriptor(id) }.exceptionOrNull())
        assertNotNull("Import must be denied before desktop complete", runCatching { BootstrapImportAdapter(context).prepare(id) }.exceptionOrNull())
        assertFalse(File(context.filesDir, "embedded/bootstrap-imports").exists())
        SQLiteDatabase.openDatabase(context.getDatabasePath("instance-bootstrap.db").path, null, SQLiteDatabase.OPEN_READONLY).use { database ->
            database.rawQuery("SELECT COUNT(*) FROM completion_permits WHERE job=?", arrayOf(id)).use {
                assertTrue(it.moveToFirst()); assertEquals("No import permit before desktop complete", 0L, it.getLong(0))
            }
        }
    }
    fun complete() {
        receiver.onControl(token, 13, fixture.getJSONObject("complete")); phase("ready_for_import")
        assertFalse(receiver.isActive()); assertEquals("ready_for_import", store.job(id)!!.state)
        assertEquals(entries.size.toLong(), store.verifiedDescriptor(id).files)
        assertEquals(entries.sumOf { it.size }, receiver.stateFlow.value.verifiedBytes)
        assertTrue(wire.sent.isEmpty()); oldUnchanged(); sourceUnchanged()
    }
    fun rejected(expected: String = "failed") {
        phase(expected); assertFalse(receiver.isActive()); assertEquals(expected, store.job(id)!!.state)
        assertNotNull("Rejected job must have no descriptor", runCatching { store.verifiedDescriptor(id) }.exceptionOrNull())
        assertNotNull("Rejected job must not import", runCatching { BootstrapImportAdapter(context).prepare(id) }.exceptionOrNull())
        assertFalse(File(context.filesDir, "embedded/bootstrap-imports").exists())
        oldUnchanged(); sourceUnchanged()
    }
    fun stop() {
        receiver.shutdown()
        assertTrue("Receiver did not close Native SQLite store", closed.await(30, TimeUnit.SECONDS))
        assertTrue("Receiver worker did not stop", receiver.awaitStopped(30000))
        assertNull("Native SQLite close failed", closeFailure)
    }
    fun reopen() {
        stop(); store = InstanceBootstrapStore(context); closed = CountDownLatch(1); closeFailure = null
        wire = DesktopWire(); receiver = newReceiver(); token = receiver.attach(wire, setOf(BootstrapProtocol.CAPABILITY)); idle()
    }
    fun resume() {
        receiver.resume(id); val request = wire.take("resume")
        assertEquals(id, request.job); assertEquals(snapshot, request.b.getString("snapshot_id"))
        assertEquals("nested-tavern", request.b.getString("source_relative")); acceptReady()
    }
    fun verifyImport(prepared: BootstrapImportAdapter.Prepared) {
        assertEquals(id, prepared.job.jobId); assertEquals(snapshot, prepared.job.snapshotId)
        assertEquals(readyB.getString("index_digest"), prepared.job.indexDigest)
        assertEquals(readyB.getString("scope_digest"), prepared.job.scopeDigest)
        assertEquals(entries.size.toLong(), prepared.job.files); assertEquals(entries.sumOf { it.size }, prepared.job.bytes)
        assertNotEquals(prepared.sourceDirectory.canonicalPath, prepared.dataDirectory.canonicalPath)
        val proof = JSONObject(File(prepared.sourceDirectory.parentFile, "prepared.json").readText(Charsets.UTF_8))
        assertEquals(id, proof.getString("job_id")); assertEquals(snapshot, proof.getString("snapshot_id"))
        val desktopSource = File(fixtureRoot, "source/${fixture.getString("source_relative")}")
        for (entry in entries) {
            assertEquals(entry, store.entry(id, entry.id)); assertTrue(store.verified(id, entry.id))
            val source = File(prepared.sourceDirectory, entry.path)
            val original = File(desktopSource, entry.path)
            assertEquals(entry.size, source.length()); assertEquals(entry.digest, BootstrapFiles.hash(source))
            assertEquals(entry.digest, BootstrapFiles.hash(original))
            assertFalse(Files.isSameFile(source.toPath(), original.toPath()))
            assertFalse(Files.isSameFile(source.toPath(), store.content(id, entry.id).toPath()))
            bootstrapDataRelative(entry.path)?.let { relative ->
                val data = File(prepared.dataDirectory, relative)
                assertEquals(entry.size, data.length()); assertEquals(entry.digest, BootstrapFiles.hash(data))
                assertFalse("Data must be an independent copy", Files.isSameFile(source.toPath(), data.toPath()))
            }
        }
        assertEquals(entries.map { it.path }.toSet(), desktopTree(prepared.sourceDirectory).keys)
        assertEquals(entries.mapNotNull { bootstrapDataRelative(it.path) }.toSet(), desktopTree(prepared.dataDirectory).keys)
        for (category in prepared.job.categories) {
            val expected = entries.filter { it.category == category.category }
            assertEquals(expected.size.toLong(), category.files); assertEquals(expected.sumOf { it.size }, category.bytes)
            assertEquals(category.files, BootstrapProtocol.decimal(fixture.getJSONObject("summary").getJSONObject("category_files"), category.category))
            assertEquals(category.bytes, BootstrapProtocol.decimal(fixture.getJSONObject("summary").getJSONObject("category_bytes"), category.category))
        }
        store.verifyMaterialized(id, prepared.sourceDirectory); store.verifyData(id, prepared.dataDirectory)
        oldUnchanged(); sourceUnchanged()
    }
    fun oldUnchanged() {
        assertEquals(oldFiles, desktopTree(oldRoot)); assertArrayEquals(markerBytes, activeMarker.readBytes()); assertArrayEquals(runtimeBytes, runtimeMarker.readBytes())
    }
    fun sourceUnchanged() {
        val source = File(fixtureRoot, "source")
        val guard = JSONArray(File(fixtureRoot, "source-guard.json").readText(Charsets.UTF_8))
        val guardedPaths = HashSet<String>()
        repeat(guard.length()) { index ->
            val item = guard.getJSONObject(index); val path = item.getString("path")
            assertTrue(guardedPaths.add(path)); val file = BootstrapFiles.child(source, path)
            assertEquals(BootstrapProtocol.decimal(item, "size_bytes"), file.length()); assertEquals(item.getString("digest"), BootstrapFiles.hash(file))
        }
        assertEquals(guardedPaths, sourceBefore.keys); assertEquals(sourceBefore, desktopTree(source))
    }
    override fun close() {
        stop(); oldUnchanged(); if (::sourceBefore.isInitialized) sourceUnchanged()
        assertTrue("Owned test directory could not be removed", root.deleteRecursively())
    }
}

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
@SQLiteMode(SQLiteMode.Mode.NATIVE)
class DesktopBootstrapRoundTripTest {
    @Test fun desktopPrivateSnapshotOver5000FilesImportsAndReopensIndependentSourceAndData() {
        DesktopRoundTripSession().use { s ->
            s.start(5001); assertTrue(s.entries.size > 5000)
            s.remainingFiles(s.receiving()); assertEquals(s.pageCount, s.pageResponses.toLong()); s.complete()
            assertEquals(s.entries.indices.map { it.toLong() }, s.requestedEntries)
            assertEquals(65536, s.largestChunk); assertTrue(s.acknowledgedChunks > s.entries.count { it.size > 0 })
            val adapter = BootstrapImportAdapter(s.context)
            val prepared = adapter.prepare(s.id); s.verifyImport(prepared)
            s.reopen()
            val reopened = BootstrapImportAdapter(s.context).reopen(s.id, prepared.attemptId)
            assertEquals(prepared.sourceDirectory, reopened.sourceDirectory); assertEquals(prepared.dataDirectory, reopened.dataDirectory)
            s.verifyImport(reopened)
            val second = BootstrapImportAdapter(s.context).prepare(s.id)
            assertNotEquals(prepared.attemptId, second.attemptId); s.verifyImport(second); s.verifyImport(reopened)
        }
    }

    @Test fun cancelledPartialFileResumesSameDesktopSnapshotAfterRealStoreAndReceiverRecreation() {
        DesktopRoundTripSession().use { s ->
            s.start(); var request = s.receiving(); s.sendFile(request)
            val verifiedId = s.requestedEntries.single()
            val verified = s.store.content(s.id, verifiedId)
            val proof = Files.readAttributes(verified.toPath(), BasicFileAttributes::class.java, LinkOption.NOFOLLOW_LINKS)
            request = s.wire.take("file_request")
            while (s.payload(request).isEmpty()) { s.sendFile(request); request = s.wire.take("file_request") }
            val partialId = BootstrapProtocol.decimal(request.b.getJSONObject("entry"), "entry_id")
            val bytes = s.payload(request); assertTrue(bytes.size > 1)
            val prefix = bytes.copyOfRange(0, minOf(19, bytes.size - 1))
            s.chunk(request, prefix, 0, prefix.size.toLong()); s.receiver.cancel(); s.rejected("cancelled")
            assertArrayEquals(prefix, s.store.content(s.id, partialId, true).readBytes())
            s.reopen(); assertEquals("cancelled", s.store.job(s.id)!!.state)
            assertTrue(s.store.verified(s.id, verifiedId)); assertFalse(s.store.verified(s.id, partialId))
            assertArrayEquals(prefix, s.store.content(s.id, partialId, true).readBytes())
            val beforeResume = s.requestedEntries.toList(); s.resume(); val resumed = s.wire.take("file_request")
            assertEquals(partialId, BootstrapProtocol.decimal(resumed.b.getJSONObject("entry"), "entry_id"))
            assertEquals(0L, s.store.content(s.id, partialId, true).length())
            s.remainingFiles(resumed); s.complete()
            assertEquals(beforeResume, s.requestedEntries.filter { it < partialId })
            val after = Files.readAttributes(verified.toPath(), BasicFileAttributes::class.java, LinkOption.NOFOLLOW_LINKS)
            assertEquals(proof.fileKey(), after.fileKey()); assertEquals(proof.lastModifiedTime(), after.lastModifiedTime())
            assertEquals(s.entries[verifiedId.toInt()].digest, BootstrapFiles.hash(verified))
            s.verifyImport(BootstrapImportAdapter(s.context).prepare(s.id))
        }
    }

    @Test fun tamperedDesktopPayloadFailsReceiverDigestAndNeverImports() {
        DesktopRoundTripSession().use { s ->
            s.start(); var request = s.receiving()
            while (s.payload(request).isEmpty()) { s.sendFile(request); request = s.wire.take("file_request") }
            s.sendFile(request, { bytes -> bytes.copyOf().also { it[0] = (it[0].toInt() xor 1).toByte() } }, false)
            s.rejected(); assertTrue(s.receiver.stateFlow.value.detail.contains("摘要"))
            s.reopen(); s.rejectedPersisted()
        }
    }

    @Test fun tamperedDesktopPageFailsFullIndexDigestAndNeverImports() {
        DesktopRoundTripSession().use { s ->
            s.start(); s.acceptReady()
            s.index { sequence, page ->
                if (sequence + 1 == s.pageCount) page.getJSONObject("bootstrap").getJSONArray("entries").getJSONObject(0)
                    .put("digest", "sha256:" + "0".repeat(64))
            }
            s.rejected(); assertTrue(s.receiver.stateFlow.value.detail.contains("摘要"))
            assertFalse(s.store.job(s.id)!!.sealed); assertEquals(s.pageCount - 1, s.store.job(s.id)!!.nextPage)
            val committedEntries = (0 until s.pageCount - 1).sumOf { s.page(it).getJSONObject("bootstrap").getJSONArray("entries").length().toLong() }
            assertEquals(committedEntries, s.store.job(s.id)!!.receivedFiles)
            assertNull(s.store.entry(s.id, committedEntries))
            SQLiteDatabase.openDatabase(s.context.getDatabasePath("instance-bootstrap.db").path, null, SQLiteDatabase.OPEN_READONLY).use { database ->
                mapOf("pages" to s.pageCount - 1, "entries" to committedEntries, "completion_permits" to 0L).forEach { (table, count) ->
                    database.rawQuery("SELECT COUNT(*) FROM $table", null).use { assertTrue(it.moveToFirst()); assertEquals(count, it.getLong(0)) }
                }
                database.rawQuery("SELECT COUNT(*) FROM entries WHERE verified=1", null).use { assertTrue(it.moveToFirst()); assertEquals(0L, it.getLong(0)) }
            }
            s.reopen(); s.rejectedPersisted()
        }
    }

    @Test fun changedSnapshotOnActualDesktopPageFailsBindingAndNeverImports() {
        DesktopRoundTripSession().use { s ->
            s.start(); s.acceptReady(); s.wire.take("page_request")
            val page = s.page(0); page.getJSONObject("bootstrap").put("snapshot_id", "different-synthetic-snapshot")
            s.receiver.onControl(s.token, 7, page); s.rejected()
            assertTrue(s.receiver.stateFlow.value.detail.contains("快照身份")); assertEquals(s.snapshot, s.store.job(s.id)!!.snapshot)
            assertEquals(0L, s.store.job(s.id)!!.nextPage)
            s.reopen(); s.rejectedPersisted()
        }
    }

    @Test fun changedVerifiedBlobIsRejectedByActualImportAdapterAfterStoreReopen() {
        DesktopRoundTripSession().use { s ->
            s.start(); s.remainingFiles(s.receiving()); s.complete()
            val entry = s.entries.first { it.size > 0 }; val blob = s.store.content(s.id, entry.id)
            val changed = blob.readBytes().also { it[0] = (it[0].toInt() xor 1).toByte() }; blob.writeBytes(changed)
            s.reopen()
            assertEquals("ready_for_import", s.store.job(s.id)!!.state)
            val failure = runCatching { BootstrapImportAdapter(s.context).prepare(s.id) }.exceptionOrNull()
            assertNotNull("Metadata permit must not bypass byte verification", failure)
            assertTrue(failure!!.message.orEmpty().contains("已收文件发生变化"))
            val imports = File(s.context.filesDir, "embedded/bootstrap-imports")
            assertTrue(imports.walkTopDown().none { it.name == "prepared.json" })
            assertArrayEquals(changed, blob.readBytes()); s.oldUnchanged(); s.sourceUnchanged()
        }
    }

    private fun DesktopRoundTripSession.rejectedPersisted() {
        assertEquals("failed", store.job(id)!!.state)
        assertNotNull(runCatching { BootstrapImportAdapter(context).prepare(id) }.exceptionOrNull())
        assertFalse(File(context.filesDir, "embedded/bootstrap-imports").exists())
        oldUnchanged(); sourceUnchanged()
    }
}
