package stsync.android

import android.content.ContextWrapper
import java.io.File
import java.nio.file.Files
import java.security.MessageDigest
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import org.json.JSONArray
import org.json.JSONObject
import stsync.bridge.StsyncBridge

// Production NativePush + NativeInbox, real JNI path checks and real host files.
// The peer is a deterministic protocol transport, not a TLS/device simulation.
private const val CHUNK = 64 * 1024
private const val LARGE_SIZE = 16 * 1024 * 1024
private const val PATH = "资料/恢复样本.bin"
private fun payload(size: Int = LARGE_SIZE, variant: Int = 0) =
    ByteArray(size) { ((it * 31 + it / 251 + variant) % 256).toByte() }
private fun sha(bytes: ByteArray) = "sha256:" + MessageDigest.getInstance("SHA-256")
    .digest(bytes).joinToString("") { "%02x".format(it) }
private fun entry(bytes: ByteArray, path: String = PATH) = NativeInbox.Entry(path, bytes.size.toLong(), sha(bytes), 0)
private fun await(label: String, condition: () -> Boolean) {
    val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(12)
    while (!condition() && System.nanoTime() < deadline) Thread.sleep(2)
    check(condition()) { "Timed out: $label" }
}
private data class Sent(val type: Int, val task: String, val body: JSONObject)
private class Peer(override val peerId: String = "beta-fixture-peer") : NativePush.Transport {
    val messages = LinkedBlockingQueue<Sent>()
    @Volatile var dropResult = false
    override fun sendControl(type: Int, taskId: String, extra: JSONObject) {
        if (dropResult && type == 13) throw java.io.IOException("injected terminal receipt loss")
        messages.put(Sent(type, taskId, JSONObject(extra.toString())))
    }
    fun take(type: Int): Sent {
        val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(12)
        while (System.nanoTime() < deadline) {
            val message = messages.poll(100, TimeUnit.MILLISECONDS) ?: continue
            if (message.type == type) return message
        }
        error("Missing outgoing message $type")
    }
}
private class Session(val root: File, val grant: String = "beta-fixture-root") : AutoCloseable {
    val inbox = NativeInbox(object : ContextWrapper(null) { override fun getFilesDir() = root })
    val push = NativePush(inbox) { it }
    val peer = Peer()
    fun connect(entries: List<NativeInbox.Entry>, expectFailure: Boolean = false) {
        push.attach(peer, "Fixture computer", setOf(NativePush.CAPABILITY_READ_MANIFEST,
            NativePush.CAPABILITY_READ_CONTENT, NativePush.CAPABILITY_TASK_QUERY))
        peer.take(6)
        sendManifest(entries)
        if (expectFailure) {
            // The receiver retries a failed manifest once. Both responses must
            // fail before scopeReady may be observed.
            peer.take(6)
            sendManifest(entries)
            await("manifest failure") { push.stateFlow.value.lastError == "共享清单获取失败" }
            check(!push.stateFlow.value.scopeReady && push.stateFlow.value.entries.isEmpty())
            return
        }
        await("manifest reconciliation") { push.stateFlow.value.scopeReady &&
            push.stateFlow.value.entries.size == entries.size }
    }
    private fun sendManifest(entries: List<NativeInbox.Entry>) {
        push.onManifestResponse(JSONObject().put("mapping_id", "beta-fixture-mapping").put("root_id", grant)
            .put("sequence", "0").put("more", false).put("entries", JSONArray().apply {
                entries.forEach { put(JSONObject().put("path", it.path).put("size_bytes", it.sizeBytes.toString())
                    .put("digest", it.digest).put("mtime_ns", "0").put("present", true)) }
            }))
    }
    fun request(path: String = PATH, resume: Boolean = false): Sent {
        if (resume) push.resume() else push.receive(listOf(path))
        return peer.take(8)
    }
    fun chunks(request: Sent, bytes: ByteArray, limit: Int = bytes.size) {
        var offset = 0
        var sequence = 0
        while (offset < limit) {
            val end = minOf(offset + CHUNK, limit)
            push.onChunk(request.body.getInt("stream_id"), sequence++, bytes.copyOfRange(offset, end))
            val ack = peer.take(12)
            check(ack.task == request.task && ack.body.getString("transferred_bytes").toLong() == end.toLong())
            check(ack.body.getString("total_bytes").toLong() == bytes.size.toLong())
            offset = end
        }
        await("all chunks consumed") { push.stateFlow.value.currentTransferred == limit.toLong() }
    }
    fun finish(request: Sent, expected: NativeInbox.Entry, sendDigest: String = expected.digest) {
        push.onFileEnd(JSONObject(request.body.toString()).put("task_id", request.task).put("digest", sendDigest))
        await("terminal receive state") { !push.stateFlow.value.receiving &&
            inbox.record(request.task)?.state in setOf("verified", "failed") }
    }
    fun receive(bytes: ByteArray, path: String = PATH): NativeInbox.Record {
        val request = request(path)
        chunks(request, bytes)
        finish(request, entry(bytes, path))
        return requireNotNull(inbox.record(request.task)).also { check(it.received) }
    }
    fun view(path: String = PATH) = push.stateFlow.value.entries.single { it.path == path }
    override fun close() {
        push.detach()
        await("session detached") { !push.stateFlow.value.attached }
        push.shutdown()
        val worker = NativePush::class.java.getDeclaredField("worker").apply { isAccessible = true }.get(push) as Thread
        worker.join(5000)
        check(!worker.isAlive) { "Receiver worker leaked" }
    }
}
private fun content(root: File, task: String): File = root.walkTopDown().first {
    it.name == "task.json" && JSONObject(it.readText()).getString("task_id") == task
}.let { File(it.parentFile, "content.bin") }
private fun taskFile(root: File, task: String) = File(content(root, task).parentFile, "task.json")
private fun crash(root: File, full: Boolean): Pair<String, ByteArray> {
    root.mkdirs()
    val command = listOf(File(System.getProperty("java.home"), "bin/java").path, "-Xmx128m",
        "-Djava.library.path=" + System.getProperty("java.library.path"), "-cp", System.getProperty("java.class.path"),
        "stsync.android.NativeReceiveRecoveryTestKt", "--crash", root.absolutePath, if (full) "full" else "partial")
    val process = ProcessBuilder(command).redirectErrorStream(true).redirectOutput(File(root, "crash-child.log")).start()
    check(process.waitFor(30, TimeUnit.SECONDS)) { "Crash child did not exit" }
    check(process.exitValue() == 73) { "Crash child failed: ${File(root, "crash-child.log").readText()}" }
    return File(root, "task-id.txt").readText() to payload()
}
private fun crashedChild(root: File, full: Boolean): Nothing {
    val bytes = payload()
    val session = Session(root)
    session.connect(listOf(entry(bytes)))
    val request = session.request()
    session.chunks(request, bytes, if (full) bytes.size else 6 * CHUNK)
    File(root, "task-id.txt").writeText(request.task)
    check(!session.inbox.record(request.task)!!.received)
    Runtime.getRuntime().halt(73)
    error("unreachable")
}

fun main(args: Array<String>) {
    StsyncBridge.load()
    if (args.firstOrNull() == "--crash") crashedChild(File(args[1]), args[2] == "full")
    val root = File(args.single()).apply { check(!exists()); mkdirs() }
    var failures = 0
    var count = 0
    fun case(name: String, block: (File) -> Unit) {
        count++
        val directory = File(root, name).apply { mkdirs() }
        try { block(directory); println("PASS $name") }
        catch (error: Throwable) { failures++; System.err.println("FAIL $name: $error"); error.printStackTrace() }
    }
    case("partial-process-death-retry") { directory ->
        val (task, bytes) = crash(directory, false)
        val partial = content(directory, task)
        check(partial.length() == 393216L)
        check(!JSONObject(taskFile(directory, task).readText()).getBoolean("received"))
        val preserved = File(directory, "unrelated-user-data.txt").apply { writeText("untouched") }
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            check(session.view().state == "interrupted") { "Abandoned pending task was not reconciled" }
            check(session.view().transferredBytes == 393216L)
            check(!session.inbox.record(task)!!.received && session.inbox.summary().first == 0)
            check(runCatching { session.inbox.verifiedContent(task) }.isFailure)
            val retry = session.request(resume = true)
            check(retry.task == task && !retry.body.has("offset"))
            check(partial.length() == 0L && session.inbox.record(task)!!.transferredBytes == 0L)
            session.chunks(retry, bytes)
            session.finish(retry, entry(bytes))
            check(session.inbox.verifiedContent(task).second.readBytes().contentEquals(bytes))
            check(session.inbox.completeManifestRecords(session.peer.peerId, "beta-fixture-mapping", session.grant)?.size == 1)
            check(session.peer.take(13).body.getString("outcome") == "verified")
        }
        Session(directory).use { check(it.inbox.verifiedContent(task).second.length() == LARGE_SIZE.toLong()) }
        check(preserved.readText() == "untouched")
        check(directory.walkTopDown().none { it.name.contains("baseline") || it.name.contains("deploy") })
    }
    case("complete-pending-process-death") { directory ->
        val (task, bytes) = crash(directory, true)
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            check(session.view().state == "verified" && session.view().taskId == task) { "Complete pending record was not repaired" }
            check(session.inbox.verifiedContent(task).second.readBytes().contentEquals(bytes))
            session.push.resume()
            // A query queued after resume is a FIFO barrier. It can only be
            // sent if resume did not start another transfer.
            session.push.queryRemoteTasks()
            check(session.peer.take(12).body.getString("request") == "query")
            check(!session.push.stateFlow.value.receiving)
        }
    }
    case("lost-completion-record") { directory ->
        val bytes = payload(CHUNK + 17)
        val old = Session(directory).use { it.connect(listOf(entry(bytes))); it.receive(bytes) }
        val staged = content(directory, old.taskId)
        check(taskFile(directory, old.taskId).delete())
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            check(session.view().state == "verified") { "Missing receipt was not repaired from content" }
            check(session.inbox.verifiedContent(session.view().taskId).second == staged)
        }
    }
    case("verified-equal-size-tamper") { directory ->
        val bytes = payload(CHUNK + 9)
        val record = Session(directory).use { it.connect(listOf(entry(bytes))); it.receive(bytes) }
        val staged = content(directory, record.taskId)
        val bad = payload(bytes.size, 1)
        staged.writeBytes(bad)
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            check(session.view().state != "verified") { "A stale received flag bypassed the hash check" }
            check(staged.readBytes().contentEquals(bad)) { "Manifest refresh deleted diagnostic bytes" }
            check(runCatching { session.inbox.verifiedContent(record.taskId) }.isFailure)
            check(session.inbox.summary().first == 0)
            val retry = session.request(resume = true)
            check(retry.task == record.taskId)
            session.chunks(retry, bytes); session.finish(retry, entry(bytes))
            check(session.inbox.verifiedContent(record.taskId).second.readBytes().contentEquals(bytes))
        }
    }
    case("source-changed-preserves-old-receive") { directory ->
        val oldBytes = payload(CHUNK + 23)
        val changed = payload(oldBytes.size, 3)
        val record = Session(directory).use { it.connect(listOf(entry(oldBytes))); it.receive(oldBytes) }
        val staged = content(directory, record.taskId)
        Session(directory).use { session ->
            session.connect(listOf(entry(changed)))
            check(session.view().state == "none") { "Old verified content was reused for a changed manifest" }
            check(staged.readBytes().contentEquals(oldBytes))
            check(session.inbox.verifiedContent(record.taskId).second.readBytes().contentEquals(oldBytes))
            check(session.inbox.completeManifestRecords(session.peer.peerId, "beta-fixture-mapping", session.grant) == null)
            val retry = session.request()
            check(retry.task != record.taskId) { "Changed content reused an old task identity" }
            session.chunks(retry, changed); session.finish(retry, entry(changed))
            check(session.inbox.verifiedContent(retry.task).first.digest == sha(changed))
        }
    }
    case("source-change-with-stale-record") { directory ->
        val oldBytes = payload(CHUNK + 5)
        val changed = payload(oldBytes.size, 5)
        val record = Session(directory).use { it.connect(listOf(entry(oldBytes))); it.receive(oldBytes) }
        val staged = content(directory, record.taskId)
        staged.writeBytes(changed)
        Session(directory).use { session ->
            session.connect(listOf(entry(changed)))
            check(session.view().state == "none")
            check(staged.readBytes().contentEquals(changed))
            check(!session.inbox.record(record.taskId)!!.received)
            check(runCatching { session.inbox.verifiedContent(record.taskId) }.isFailure)
            check(session.inbox.completeManifestRecords(session.peer.peerId, "beta-fixture-mapping", session.grant) == null)
            val current = session.receive(changed)
            check(current.taskId != record.taskId && current.digest == sha(changed))
        }
    }
    case("truncated-verified-content") { directory ->
        val bytes = payload(CHUNK * 2)
        val record = Session(directory).use { it.connect(listOf(entry(bytes))); it.receive(bytes) }
        val staged = content(directory, record.taskId)
        staged.writeBytes(bytes.copyOfRange(0, CHUNK))
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            check(session.view().state == "failed" && session.inbox.summary().first == 0)
            check(staged.length() == CHUNK.toLong())
            check(runCatching { session.inbox.verifiedContent(record.taskId) }.isFailure)
        }
    }
    case("uncommitted-record-is-not-adopted") { directory ->
        val bytes = payload(CHUNK * 2)
        val task = Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            session.request().also { session.chunks(it, bytes, CHUNK) }.task
        }
        val committed = taskFile(directory, task)
        val forged = JSONObject(committed.readText()).put("received", true).put("state", "verified")
            .put("transferred_bytes", bytes.size.toString())
        File(committed.path + ".tmp").writeText(forged.toString())
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            check(session.view().state == "interrupted" && !session.inbox.record(task)!!.received)
            check(content(directory, task).length() == CHUNK.toLong())
            val retry = session.request(resume = true)
            check(retry.task == task)
            session.chunks(retry, bytes); session.finish(retry, entry(bytes))
            check(session.inbox.verifiedContent(task).second.readBytes().contentEquals(bytes))
            check(!File(committed.path + ".tmp").exists())
        }
    }
    case("reconciliation-write-failure-blocks-manifest") { directory ->
        val bytes = payload(CHUNK)
        val record = Session(directory).use { it.connect(listOf(entry(bytes))); it.receive(bytes) }
        val staged = content(directory, record.taskId)
        val changed = payload(bytes.size, 8)
        staged.writeBytes(changed)
        val committed = taskFile(directory, record.taskId).readBytes()
        val blocked = File(staged.parentFile, "task.json.tmp").apply { check(mkdir()) }
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)), expectFailure = true)
            check(!session.push.stateFlow.value.receiving)
            check(staged.readBytes().contentEquals(changed))
            check(taskFile(directory, record.taskId).readBytes().contentEquals(committed))
        }
        check(blocked.delete())
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            check(session.view().state == "failed")
            check(staged.readBytes().contentEquals(changed))
        }
    }
    case("reconciliation-read-failure-blocks-manifest") { directory ->
        val bytes = payload(CHUNK)
        val record = Session(directory).use { it.connect(listOf(entry(bytes))); it.receive(bytes) }
        val staged = content(directory, record.taskId)
        val permissions = Files.getPosixFilePermissions(staged.toPath())
        try {
            Files.setPosixFilePermissions(staged.toPath(), emptySet())
            check(!staged.canRead()) { "Read failure scenario requires an unprivileged POSIX host" }
            Session(directory).use { session ->
                session.connect(listOf(entry(bytes)), expectFailure = true)
                check(!session.push.stateFlow.value.receiving)
            }
        } finally {
            Files.setPosixFilePermissions(staged.toPath(), permissions)
        }
        check(staged.readBytes().contentEquals(bytes))
        Session(directory).use { session -> session.connect(listOf(entry(bytes))); check(session.view().state == "verified") }
    }
    case("different-grant-does-not-reuse") { directory ->
        val bytes = payload(CHUNK)
        val record = Session(directory).use { it.connect(listOf(entry(bytes))); it.receive(bytes) }
        val old = content(directory, record.taskId)
        Session(directory, "new-grant").use { session ->
            session.connect(listOf(entry(bytes)))
            check(session.view().state == "none")
            val received = session.receive(bytes)
            check(received.taskId != record.taskId && old.readBytes().contentEquals(bytes))
        }
    }
    case("detach-reconnect-safe-retry") { directory ->
        val bytes = payload(CHUNK * 3 + 7)
        val task = Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            session.request().also { session.chunks(it, bytes, CHUNK) }.task
        }
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            check(session.view().state == "interrupted")
            val retry = session.request(resume = true)
            check(retry.task == task)
            session.chunks(retry, bytes); session.finish(retry, entry(bytes))
            check(session.inbox.verifiedContent(task).second.readBytes().contentEquals(bytes))
        }
    }
    case("wrong-full-digest-never-completes") { directory ->
        val bytes = payload(CHUNK * 2)
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            val request = session.request()
            session.chunks(request, payload(bytes.size, 2))
            session.finish(request, entry(bytes))
            check(session.inbox.record(request.task)!!.state == "failed" && session.inbox.summary().first == 0)
            check(session.peer.take(15).body.getString("category_name") == "content_mismatch")
            check(runCatching { session.inbox.verifiedContent(request.task) }.isFailure)
        }
    }
    case("early-file-end-never-completes") { directory ->
        val bytes = payload(CHUNK * 2)
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            val request = session.request(); session.chunks(request, bytes, CHUNK)
            session.finish(request, entry(bytes))
            check(!session.inbox.record(request.task)!!.received && session.inbox.summary().first == 0)
        }
    }
    case("wrong-end-identity-never-completes") { directory ->
        val bytes = payload(CHUNK)
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            val request = session.request(); session.chunks(request, bytes)
            session.finish(request, entry(bytes), sha(payload(bytes.size, 4)))
            check(!session.inbox.record(request.task)!!.received)
        }
    }
    case("lost-terminal-ack-reuses-verified") { directory ->
        val bytes = payload(CHUNK + 1)
        val record = Session(directory).use { session ->
            session.connect(listOf(entry(bytes))); session.peer.dropResult = true; session.receive(bytes)
        }
        Session(directory).use { session ->
            session.connect(listOf(entry(bytes)))
            check(session.view().state == "verified" && session.view().taskId == record.taskId)
            check(session.inbox.verifiedContent(record.taskId).second.readBytes().contentEquals(bytes))
        }
    }
    case("retry-preserves-other-completed-file") { directory ->
        val good = payload(CHUNK, 7)
        val unfinished = payload(CHUNK * 3)
        val received = Session(directory).use { session ->
            session.connect(listOf(entry(good, "已完成.bin"), entry(unfinished)))
            val done = session.receive(good, "已完成.bin")
            val request = session.request(); session.chunks(request, unfinished, CHUNK)
            done
        }
        val old = content(directory, received.taskId).readBytes()
        Session(directory).use { session ->
            session.connect(listOf(entry(good, "已完成.bin"), entry(unfinished)))
            check(session.view("已完成.bin").state == "verified")
            val retry = session.request(resume = true)
            check(retry.body.getString("path") == PATH)
            session.chunks(retry, unfinished); session.finish(retry, entry(unfinished))
            check(session.inbox.summary().first == 2)
            check(content(directory, received.taskId).readBytes().contentEquals(old))
        }
    }
    println("Native receive recovery: ${count - failures}/$count passed")
    check(failures == 0) { "$failures native receive recovery cases failed" }
}
