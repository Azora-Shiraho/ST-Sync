package stsync.android

import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.nio.file.Files
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

// This is a deterministic receiver test, not an Android SQLite implementation.
// Fake metadata survives receiver recreation; real blob I/O and hashing are used.
private class ReceiverMemoryStore(private val root: File) : BootstrapReceiveStore {
    private val jobs = mutableMapOf<String, InstanceBootstrapStore.Job>()
    private val entries = mutableMapOf<Pair<String, Long>, BootstrapProtocol.Entry>()
    private val verified = mutableSetOf<Pair<String, Long>>()
    private val pages = mutableMapOf<Pair<String, Long>, String>()
    private val permits = mutableMapOf<String, String>()
    var closed = CountDownLatch(1)
    var failMark = false
    var failFinish = false
    var duringFinish: (() -> Unit)? = null
    val jobLookups = AtomicInteger()
    @Volatile var rejectJobLookup = false
    @Synchronized override fun create(scope: BootstrapProtocol.Scope) {
        check(scope.job !in jobs)
        jobs[scope.job] = InstanceBootstrapStore.Job(scope, "", "preparing", 0, 0, "", 0, 0, 0, false)
    }
    @Synchronized override fun job(id: String): InstanceBootstrapStore.Job? {
        jobLookups.incrementAndGet()
        check(!rejectJobLookup) { "lookup spy: receiver must reject the gate before querying storage" }
        return jobs[id]
    }
    @Synchronized override fun state(id: String, state: String) { jobs[id] = requireNotNull(jobs[id]).copy(state = state) }
    @Synchronized override fun ready(id: String, snapshot: String, files: Long, bytes: Long, index: String) {
        val job = requireNotNull(jobs[id])
        if (job.snapshot.isNotEmpty()) {
            require(job.snapshot == snapshot && job.files == files && job.bytes == bytes && job.indexDigest == index)
        } else {
            require(files > 0 && bytes <= job.scope.maxBytes)
            jobs[id] = job.copy(snapshot = snapshot, files = files, bytes = bytes, indexDigest = index, state = "indexing")
        }
    }
    @Synchronized override fun page(id: String, sequence: Long, entries: List<BootstrapProtocol.Entry>, more: Boolean) {
        val job = requireNotNull(jobs[id])
        val identity = entries.joinToString("\n") { it.canonical() } + "\n$more"
        if (sequence < job.nextPage) { require(pages[id to sequence] == identity); return }
        require(sequence == job.nextPage && !job.sealed)
        entries.forEachIndexed { offset, entry -> require(entry.id == job.receivedFiles + offset) }
        entries.forEach { this.entries[id to it.id] = it }
        pages[id to sequence] = identity
        jobs[id] = job.copy(nextPage = sequence + 1, receivedFiles = job.receivedFiles + entries.size,
            receivedBytes = job.receivedBytes + entries.sumOf { it.size }, sealed = !more)
    }
    @Synchronized override fun entry(id: String, ordinal: Long) = entries[id to ordinal]
    @Synchronized override fun verified(id: String, ordinal: Long) = id to ordinal in verified
    @Synchronized override fun markVerified(id: String, ordinal: Long) {
        check(!failMark) { "injected verified persistence failure" }; verified += id to ordinal
    }
    override fun content(id: String, ordinal: Long, partial: Boolean): File {
        val directory = File(root, "blobs/$id").apply { mkdirs() }
        return File(directory, "$ordinal.${if (partial) "partial" else "blob"}")
    }
    @Synchronized override fun finish(id: String, attempt: String, checkCancelled: () -> Unit) {
        val original = requireNotNull(jobs[id])
        try {
            checkCancelled()
            check(!failFinish) { "injected finish persistence failure" }
            require(original.sealed && (0 until original.files).all { id to it in verified })
            jobs[id] = original.copy(state = "completion_pending", completionAttempt = attempt)
            duringFinish?.invoke()
            checkCancelled()
        } catch (error: Exception) {
            jobs[id] = original
            throw error
        }
    }
    @Synchronized override fun completion(id: String, expected: InstanceBootstrapStore.Job, attempt: String): BootstrapCompletionState {
        val job = jobs[id] ?: return BootstrapCompletionState.UNKNOWN
        if (job.copy(state = expected.state, completionAttempt = expected.completionAttempt) != expected) return BootstrapCompletionState.UNKNOWN
        return if (job.completionAttempt == attempt && job.state in setOf("completion_pending", "ready_for_import")) BootstrapCompletionState.READY else BootstrapCompletionState.NOT_READY
    }
    @Synchronized override fun authorize(id: String, expected: InstanceBootstrapStore.Job, attempt: String) {
        check(completion(id, expected, attempt) == BootstrapCompletionState.READY)
        permits[id] = attempt; jobs[id] = requireNotNull(jobs[id]).copy(state = "ready_for_import")
    }
    @Synchronized override fun authorized(id: String, attempt: String) = permits[id] == attempt
    override fun close() { closed.countDown() }
}

private data class Sent(val type: Int, val job: String, val body: JSONObject) {
    val bootstrap: JSONObject get() = body.getJSONObject("bootstrap")
    val op: String get() = bootstrap.getString("op")
}
private class ReceiverTransport(override val peerId: String = "peer") : InstanceBootstrapReceiver.Transport {
    val messages = LinkedBlockingQueue<Sent>()
    var failOp = ""
    var beforeSend: ((String) -> Unit)? = null
    override fun sendControl(type: Int, taskId: String, extra: JSONObject) {
        val copied = JSONObject(extra.toString())
        val op = copied.getJSONObject("bootstrap").getString("op")
        beforeSend?.invoke(op)
        check(op != failOp) { "injected transport failure for $op" }
        messages.put(Sent(type, taskId, copied))
    }
    fun take(op: String): Sent {
        val sent = messages.poll(5, TimeUnit.SECONDS) ?: error("timed out waiting for $op")
        check(sent.op == op) { "expected $op, got ${sent.op}: ${sent.body}" }
        return sent
    }
    fun clear() { messages.clear() }
}

private class ReceiverCase(val payloads: List<ByteArray> = listOf("new content".toByteArray()), enabled: Boolean = true) : AutoCloseable {
    val root = Files.createTempDirectory("stsync-bootstrap-receiver-").toFile()
    private val originals = mapOf("embedded/tavern/server.js" to "old source", "old-data/card.json" to "old user data",
        "active-instance.json" to "old target identity")
    val store = ReceiverMemoryStore(root)
    var receiver = InstanceBootstrapReceiver(root, store) { enabled }
    var transport = ReceiverTransport()
    lateinit var token: BootstrapAuthority.Connection
    var id = ""
    val entries = payloads.mapIndexed { index, bytes -> BootstrapProtocol.Entry(index.toLong(), "file$index.txt", "source",
        "object-$index", bytes.size.toLong(), BootstrapFiles.digest(bytes)) }
    val indexDigest = BootstrapFiles.digest(entries.joinToString("") { it.canonical() + "\n" }.toByteArray())
    init {
        originals.forEach { (path, text) -> File(root, path).apply { parentFile.mkdirs(); writeText(text) } }
        token = receiver.attach(transport, setOf(BootstrapProtocol.CAPABILITY))
    }
    fun start(): Sent {
        id = receiver.start("mapping", "root", "", setOf("source"), 1, true)
        return transport.take("prepare")
    }
    fun body(op: String, snapshot: String = "snapshot", extra: JSONObject = JSONObject()): JSONObject {
        val b = JSONObject().put("version", 1).put("op", op).put("job_id", id).put("mapping_id", "mapping")
            .put("root_id", "root").put("snapshot_id", snapshot)
        extra.keys().forEach { b.put(it, extra.get(it)) }
        return JSONObject().put("task_id", id).put("bootstrap", b)
    }
    fun summary() = JSONObject().put("scope_digest", requireNotNull(store.job(id)).scope.digest())
        .put("index_digest", indexDigest).put("total_files", entries.size.toString())
        .put("total_bytes", payloads.sumOf { it.size }.toString())
    fun ready() { receiver.onControl(token, 13, body("ready", extra = summary())) }
    fun page(sequence: Long = 0, selected: List<BootstrapProtocol.Entry> = entries, more: Boolean = false) {
        receiver.onControl(token, 7, body("page", extra = JSONObject().put("sequence", sequence.toString())
            .put("entries", JSONArray(selected.map { it.json() })).put("more", more)))
    }
    fun receiving(): Sent {
        start(); ready(); transport.take("page_request"); page(); return transport.take("file_request")
    }
    fun sendFile(request: Sent, content: ByteArray = payloads[request.bootstrap.getJSONObject("entry").getString("entry_id").toInt()]): Sent {
        val stream = request.bootstrap.getInt("stream_id")
        if (content.isNotEmpty()) {
            receiver.onChunk(token, stream, 0, content)
            val ack = transport.take("file_ack")
            check(ack.bootstrap.getString("transferred_bytes") == content.size.toString())
        }
        receiver.onControl(token, 10, body("file_end", extra = JSONObject().put("entry", request.bootstrap.getJSONObject("entry"))
            .put("stream_id", stream)))
        return transport.take("file_verified")
    }
    fun complete() { receiver.onControl(token, 13, body("complete", extra = summary())) }
    fun phase(expected: String) {
        val end = System.nanoTime() + TimeUnit.SECONDS.toNanos(5)
        while (receiver.stateFlow.value.phase != expected && System.nanoTime() < end) Thread.sleep(1)
        check(receiver.stateFlow.value.phase == expected) { "expected $expected, got ${receiver.stateFlow.value}" }
    }
    fun failed(expected: String = "failed") {
        phase(expected)
        val end = System.nanoTime() + TimeUnit.SECONDS.toNanos(5)
        while (receiver.isActive() && System.nanoTime() < end) Thread.sleep(1)
        check(!receiver.isActive())
        check(store.job(id)?.state != "ready_for_import")
        oldUnchanged()
    }
    fun reopen(peer: String = "peer") {
        receiver.shutdown(); check(store.closed.await(5, TimeUnit.SECONDS)); check(receiver.awaitStopped())
        store.closed = CountDownLatch(1)
        receiver = InstanceBootstrapReceiver(root, store) { true }
        transport = ReceiverTransport(peer)
        token = receiver.attach(transport, setOf(BootstrapProtocol.CAPABILITY))
    }
    fun oldUnchanged() { originals.forEach { (path, text) -> check(File(root, path).readText() == text) } }
    override fun close() {
        receiver.shutdown(); check(store.closed.await(5, TimeUnit.SECONDS)); check(receiver.awaitStopped())
        oldUnchanged(); root.deleteRecursively()
    }
}

private fun receiverTest(name: String, test: () -> Unit) { test(); println("PASS receiver: $name") }
fun main() {
    check(!BootstrapProtocol.RELEASE_ENABLED) { "Receiver tests must never enable the production capability" }
    receiverTest("closed release gate blocks start without creating a job") {
        ReceiverCase(enabled = false).use { c ->
            c.id = c.receiver.start("mapping", "root", "", setOf("source"), 1, true)
            c.phase("failed"); check(c.store.job(c.id) == null && c.transport.messages.isEmpty())
            check(!c.receiver.stateFlow.value.available)
        }
    }
    receiverTest("closed release gate separately rejects resume before any store lookup") {
        ReceiverCase(enabled = false).use { c ->
            c.id = "existing-resume-gate-job"
            c.store.create(BootstrapProtocol.Scope("peer", c.id, "mapping", "root", "", setOf("source"), 64, 64, 1))
            c.store.ready(c.id, "snapshot", c.entries.size.toLong(), c.payloads.sumOf { it.size.toLong() }, c.indexDigest)
            c.store.state(c.id, "interrupted")
            val existing = requireNotNull(c.store.job(c.id))
            val before = c.store.jobLookups.get()
            // A lookup must fail even though the record exists. Otherwise deleting
            // the gate could produce the same "failed" phase and a false positive.
            c.store.rejectJobLookup = true
            c.receiver.resume(c.id); c.phase("failed")
            check(c.store.jobLookups.get() == before) { "closed resume gate queried the store" }
            check(c.transport.messages.isEmpty() && !c.receiver.isActive())
            c.store.rejectJobLookup = false
            check(c.store.job(c.id) == existing)
        }
    }
    receiverTest("complete handshake, zero-byte file, verified bytes, old-instance isolation") {
        ReceiverCase(listOf("abc".toByteArray(), byteArrayOf())).use { c ->
            c.sendFile(c.receiving()); c.sendFile(c.transport.take("file_request")); c.transport.take("finish")
            c.phase("verifying"); check(c.store.job(c.id)?.state != "ready_for_import")
            c.complete(); c.phase("ready_for_import")
            check(c.store.job(c.id)?.state == "ready_for_import")
            check(c.receiver.stateFlow.value.verifiedFiles == 2L && c.receiver.stateFlow.value.verifiedBytes == 3L)
            c.entries.forEach { check(c.store.content(c.id, it.id).readBytes().contentEquals(c.payloads[it.id.toInt()])) }
        }
    }
    receiverTest("out-of-order chunk cannot verify or activate") {
        ReceiverCase().use { c ->
            val r = c.receiving(); c.receiver.onChunk(c.token, r.bootstrap.getInt("stream_id"), 1, c.payloads[0]); c.failed()
            check(!c.store.verified(c.id, 0) && c.store.content(c.id, 0, true).length() == 0L)
        }
    }
    receiverTest("duplicate chunk fails without appending duplicate bytes") {
        ReceiverCase().use { c ->
            val r = c.receiving(); val stream = r.bootstrap.getInt("stream_id")
            c.receiver.onChunk(c.token, stream, 0, byteArrayOf(110)); c.transport.take("file_ack")
            c.receiver.onChunk(c.token, stream, 0, byteArrayOf(110)); c.failed()
            check(c.store.content(c.id, 0, true).readBytes().contentEquals(byteArrayOf(110)))
        }
    }
    receiverTest("bad digest, wrong stream, excess length, missing bytes and premature complete fail closed") {
        for (fault in 0..4) ReceiverCase().use { c ->
            val r = c.receiving(); val stream = r.bootstrap.getInt("stream_id")
            when (fault) {
                0 -> { c.receiver.onChunk(c.token, stream, 0, ByteArray(c.payloads[0].size)); c.transport.take("file_ack")
                    c.receiver.onControl(c.token, 10, c.body("file_end", extra = JSONObject().put("entry", c.entries[0].json()).put("stream_id", stream))) }
                1 -> c.receiver.onChunk(c.token, stream + 1, 0, c.payloads[0])
                2 -> c.receiver.onChunk(c.token, stream, 0, ByteArray(c.payloads[0].size + 1))
                3 -> c.receiver.onControl(c.token, 10, c.body("file_end", extra = JSONObject().put("entry", c.entries[0].json()).put("stream_id", stream)))
                4 -> c.complete()
            }
            c.failed(); check(!c.store.verified(c.id, 0))
        }
    }
    receiverTest("task, job, root, mapping, scope and snapshot identity are checked") {
        for (field in listOf("task_id", "job_id", "root_id", "mapping_id", "scope_digest", "snapshot_id")) ReceiverCase().use { c ->
            c.start(); val response = c.body("ready", extra = c.summary())
            if (field == "snapshot_id") {
                c.ready(); c.transport.take("page_request")
                c.receiver.onControl(c.token, 7, c.body("page", snapshot = "wrong", extra = JSONObject().put("sequence", "0")
                    .put("entries", JSONArray(c.entries.map { it.json() })).put("more", false)))
            } else {
                if (field == "task_id") response.put(field, "wrong") else response.getJSONObject("bootstrap").put(field, "wrong")
                c.receiver.onControl(c.token, 13, response)
            }
            c.failed()
        }
    }
    receiverTest("page replay delegates identical replay and rejects altered or out-of-order fake-store pages") {
        for (fault in 0..2) ReceiverCase(listOf(byteArrayOf(1), byteArrayOf(2))).use { c ->
            c.start(); c.ready(); c.transport.take("page_request"); c.page(selected = c.entries.take(1), more = true)
            c.transport.take("page_request")
            when (fault) {
                0 -> { c.page(selected = c.entries.take(1), more = true); c.transport.take("page_request")
                    c.page(1, c.entries.drop(1)); c.sendFile(c.transport.take("file_request"))
                    c.sendFile(c.transport.take("file_request")); c.transport.take("finish"); c.complete(); c.phase("ready_for_import") }
                1 -> { c.page(selected = listOf(c.entries[0].copy(path = "altered.txt")), more = true); c.failed() }
                2 -> { c.page(2, c.entries.drop(1)); c.failed() }
            }
        }
    }
    receiverTest("cancel invalidates stream and queued late bytes never touch prior content") {
        ReceiverCase().use { c ->
            val r = c.receiving(); val stream = r.bootstrap.getInt("stream_id")
            c.receiver.onChunk(c.token, stream, 0, byteArrayOf(110)); c.transport.take("file_ack")
            c.receiver.cancel(); c.failed("cancelled"); check(!c.receiver.ownsStream(stream))
            check(c.receiver.stateFlow.value.available)
            c.receiver.onChunk(c.token, stream, 1, c.payloads[0].drop(1).toByteArray())
            // FIFO barrier: this availability change can only be published after
            // the worker has consumed the preceding late chunk. Do not shut down
            // early, which could discard that chunk without testing rejection.
            check(c.receiver.awaitIdle())
            c.token = c.receiver.attach(c.transport, emptySet())
            val end = System.nanoTime() + TimeUnit.SECONDS.toNanos(5)
            while (c.receiver.stateFlow.value.available && System.nanoTime() < end) Thread.sleep(1)
            check(!c.receiver.stateFlow.value.available) { "late-chunk queue barrier was not processed" }
            check(c.receiver.stateFlow.value.phase == "cancelled" && !c.receiver.isActive())
            check(c.store.content(c.id, 0, true).readBytes().contentEquals(byteArrayOf(110)))
        }
    }
    receiverTest("pause, recreate receiver, reauthenticate, rehash verified blob and restart partial at byte zero") {
        ReceiverCase(listOf("first".toByteArray(), "second".toByteArray())).use { c ->
            c.sendFile(c.receiving()); val next = c.transport.take("file_request")
            c.receiver.onChunk(c.token, next.bootstrap.getInt("stream_id"), 0, byteArrayOf(115)); c.transport.take("file_ack")
            c.receiver.pause(); c.failed("interrupted"); c.reopen(); c.receiver.resume(c.id)
            val resume = c.transport.take("resume"); check(resume.bootstrap.getString("snapshot_id") == "snapshot")
            c.ready(); val request = c.transport.take("file_request")
            check(request.bootstrap.getJSONObject("entry").getString("entry_id") == "1")
            check(c.store.content(c.id, 1, true).length() == 0L)
            c.sendFile(request); c.transport.take("finish"); c.complete(); c.phase("ready_for_import")
            check(c.receiver.stateFlow.value.verifiedBytes == 11L)
        }
    }
    receiverTest("tampered verified blob and wrong authenticated peer cannot resume") {
        for (wrongPeer in listOf(false, true)) ReceiverCase(listOf(byteArrayOf(1), byteArrayOf(2))).use { c ->
            c.sendFile(c.receiving()); c.transport.take("file_request"); c.receiver.pause(); c.failed("interrupted")
            if (!wrongPeer) c.store.content(c.id, 0).writeBytes(byteArrayOf(9))
            c.reopen(if (wrongPeer) "other-peer" else "peer"); c.receiver.resume(c.id)
            if (!wrongPeer) { c.transport.take("resume"); c.ready() }
            c.failed()
            if (wrongPeer) check(c.transport.messages.isEmpty())
        }
    }
    receiverTest("transport failure and failed verified persistence do not activate; verified retry reuses existing blob safely") {
        for (failMark in listOf(false, true)) ReceiverCase().use { c ->
            val request = c.receiving(); val stream = request.bootstrap.getInt("stream_id")
            if (failMark) c.store.failMark = true else c.transport.failOp = "file_ack"
            c.receiver.onChunk(c.token, stream, 0, c.payloads[0])
            if (failMark) {
                c.transport.take("file_ack")
                c.receiver.onControl(c.token, 10, c.body("file_end", extra = JSONObject().put("entry", c.entries[0].json()).put("stream_id", stream)))
            }
            c.failed(); check(!c.store.verified(c.id, 0))
            c.store.failMark = false; c.reopen(); c.receiver.resume(c.id); c.transport.take("resume"); c.ready()
            c.sendFile(c.transport.take("file_request")); c.transport.take("finish"); c.complete(); c.phase("ready_for_import")
        }
    }
    receiverTest("finish failure and cancellation during completion never publish import readiness") {
        for (cancel in listOf(false, true)) ReceiverCase().use { c ->
            c.sendFile(c.receiving()); c.transport.take("finish")
            if (cancel) c.store.duringFinish = { c.receiver.cancel() } else c.store.failFinish = true
            c.complete(); c.failed(if (cancel) "cancelled" else "failed")
        }
    }
    receiverTest("capability revocation invalidates an active file") {
        ReceiverCase().use { c ->
            val request = c.receiving(); c.receiver.updateCapabilities(c.token, emptySet()); c.failed("interrupted")
            check(!c.receiver.ownsStream(request.bootstrap.getInt("stream_id")))
        }
    }
    receiverTest("cancel wins even when the bounded command queue is full") {
        ReceiverCase().use { c ->
            val request = c.receiving(); val entered = CountDownLatch(1); val release = CountDownLatch(1)
            c.transport.beforeSend = { op -> if (op == "file_ack") {
                entered.countDown(); check(release.await(5, TimeUnit.SECONDS))
            } }
            try {
                c.receiver.onChunk(c.token, request.bootstrap.getInt("stream_id"), 0, byteArrayOf(110))
                check(entered.await(5, TimeUnit.SECONDS))
                repeat(8) { c.receiver.onControl(c.token, 13, c.body("complete", extra = c.summary())) }
                c.receiver.cancel()
            } finally { release.countDown() }
            c.failed("cancelled")
            check(!c.store.verified(c.id, 0) && c.store.content(c.id, 0, true).length() == 1L)
        }
    }
    receiverTest("revocation after cancelled-job resume does not inherit the old cancellation reason") {
        ReceiverCase().use { c ->
            c.receiving(); c.receiver.cancel(); c.failed("cancelled"); c.transport.clear()
            c.token = c.receiver.attach(c.transport, setOf(BootstrapProtocol.CAPABILITY))
            c.receiver.resume(c.id); c.transport.take("resume"); c.ready()
            val request = c.transport.take("file_request"); val stream = request.bootstrap.getInt("stream_id")
            val entered = CountDownLatch(1); val release = CountDownLatch(1)
            c.transport.beforeSend = { op -> if (op == "file_ack") {
                entered.countDown(); check(release.await(5, TimeUnit.SECONDS))
            } }
            try {
                c.receiver.onChunk(c.token, stream, 0, byteArrayOf(110)); check(entered.await(5, TimeUnit.SECONDS))
                c.receiver.onChunk(c.token, stream, 1, byteArrayOf(101))
                c.receiver.updateCapabilities(c.token, emptySet())
            } finally { release.countDown() }
            c.failed("interrupted")
            check(c.store.content(c.id, 0, true).length() == 1L)
        }
    }
    println("Bootstrap receiver JVM fault matrix passed; SQLite, process durability, Provider, TLS and installation are NOT exercised")
}
